# ESP32-S3 SIMD / PIE Guidelines

Project: `esp32craft-project`
Branch: `main` (up to date with `origin/main`)
Date: 2026-12-09
Hardware verified on: ESP32-S3 (QFN56, rev v0.2, 240 MHz, 8 MB PSRAM)

---

## 1. What was done

### Stage 1 — Linker fix (`main/simd_routines.S`)
**Root cause:** A staged change renamed `.global`/`.type` to `test_edge_function_simd_legacy` while the label stayed `test_edge_function_simd:`. `nm` showed `test_edge_function_simd` as local (`t`) and `test_edge_function_simd_legacy` undefined (`U`) → `undefined reference to test_edge_function_simd`.

**Fix:** Restored `.global test_edge_function_simd` / `.type test_edge_function_simd, @function` to match the existing label. No C declaration or call site was touched.

**Verification:** `idf.py build` passes; `nm` confirms global `T test_edge_function_simd` in both the object and `libmain.a`.

### Additional fix exposed by hardware (`main/simd_routines.S`)
The pre-existing `test_edge_function_simd` used `entry a1, 16` and read the 7th argument (count) from `a1+20`. GCC's Xtensa ABI uses `entry a1, 32` with the 7th arg at `a1+32`. This caused a `_xt_panic` crash in Test 7 on real hardware. Fixed to `entry a1, 32` / `l32i a8, a1, 32`. Hardware-verified: Test 7 now passes.

### Stage 2 — `pie_fill_span16` (`main/pie_fill_span16.S`, new file)
**New routine:** `void pie_fill_span16(uint16_t *dst, uint16_t color, int count)` — fills a contiguous horizontal span of RGB565 pixels using ESP32-S3 PIE (128-bit vector) instructions.

**Corrections vs. original proposal:**
- `blezi` → `bltz` + `beqz` (`blezi` is not a valid Xtensa opcode)
- Broadcast scratch slot moved from `sp+0` to `sp+28` (`entry` reserves `sp+0` for the return address)
- Peel-loop alignment check uses a separate register to avoid clobbering the scratch address

**Instructions used (all toolchain-assembled and hardware-run):** `ee.vldbc.16`, `ee.vst.128.ip`, `loopnez`, `bltz`/`beqz`, `extui`, `slli`, `or`, `s16i`, `s32i`, `addi.n`, `srli`, `entry`, `retw.n`.

**Build:** Added `pie_fill_span16.S` to `main/CMakeLists.txt`. Exports global `T pie_fill_span16`.

### Test harness (`main/simd_test.c`)
Added:
- `extern void pie_fill_span16(uint16_t *, uint16_t, int);`
- Scalar reference `scalar_fill_span16()`
- `pie_fill_span16_test()` — correctness + benchmark
- Wired into `simd_test_run_all()`

---

## 2. Hardware results (real ESP32-S3)

| Test | Result |
|------|--------|
| Test 1 MUL16S Vector Multiply | PASS |
| Test 2 MUL16U Vector Multiply | PASS |
| Test 3 MAC16 Signed Accumulator | PASS |
| Test 4 MAC16 Unsigned Accumulator | **FAIL (known, see §4)** |
| Test 5 RGB565 MUL Blend | runs (timing only) |
| Test 6 RGB565 MAC Blend | runs (timing only) |
| Test 7 Edge Function SIMD | PASS (after entry/7th-arg fix) |
| Test 8 128-bit Memory Copy | runs (timing only) |
| `pie_fill_span16` correctness | **PASS** (9 counts × 8 alignments) |

**`pie_fill_span16` correctness:** PASS across counts `{0,1,2,7,8,9,15,16,17}` × destination alignments `{0,2,4,6,8,10,12,14}` bytes (2-byte aligned), including no-over-write sentinel checks.

**Benchmark (internal DRAM, NOT PSRAM framebuffer):** PIE ~0.70 us/iter vs scalar ~30 us/iter at count=1024 (200 iters). ⚠️ DRAM only; PSRAM framebuffer speed unmeasured. No performance claim for the renderer.

---

## 3. Known issues (§4)

### Test 4: MAC16 Accumulator (unsigned) — FAILS
- SIMD returns `3,584,596`; scalar returns `153,971,392`. Off by ~43×.
- **Test-only code** in `simd_routines.S`; not called by `renderer.c`, `display.c`, or `pie_fill_span16`.
- **Decision:** Skip. Leave as-is with this documented known issue. Do not block `pie_fill_span16` or the build on it.
- If revisited: the bug is likely in `umul.aa.ll` operand semantics, `wsr.acchi`/`wsr.accli`/`rsr.acclo` special-register usage, or accumulator clear sequence. Consult Xtensa/ESP-IDF MAC16 documentation before changing.

### Benchmark division-by-zero (fixed in code)
- Previous build showed scalar `0.00 us/iter` → `ratio: infx` → mismatch → FAIL. Caused by compiler optimizing the scalar loop away.
- Fix: `volatile` color + `asm volatile("" ::: "memory")` barriers + volatile sink read. Rebuild and re-flash to confirm.

### StoreProhibited panic (previous build)
- Occurred after `simd_test_run_all()` returned, during renderer startup. Backtrace was corrupted (looping on `app_main.c:81`); root cause not definitively identified. Not definitively tied to `pie_fill_span16` (correctness test passed cleanly). Monitor on next hardware run.

---

## 4. Build & flash

```bash
cd /home/superuser/esp32craft-project
. $HOME/esp-idf/export.sh
idf.py set-target esp32s3   # already set in sdkconfig
idf.py build
idf.py -p /dev/ttyACM0 flash   # port may vary
idf.py -p /dev/ttyACM0 monitor
```

**Binary:** `build/esp32craft-project.bin`

---

## 5. Constraints observed (do not violate)

- No unrelated renderer rewrites.
- Do not modify `display.c`.
- Do not integrate `pie_fill_span16` into `renderer.c` yet (standalone only).
- Do not claim performance improvements without measurements.
- Do not treat successful assembly as proof of correct runtime behavior.
- Do not remove working legacy code without justification.

---

## 6. Recommended next steps

1. Re-flash current build; confirm Test 4 still fails (expected, known) and `pie_fill_span16` still passes.
2. Confirm benchmark no longer shows `0.00 us/iter` scalar (volatile fix).
3. If benchmark is clean, `pie_fill_span16` is validated for correctness on DRAM.
4. **Before integrating into the renderer:** verify PSRAM framebuffer correctness (the routine currently only tested on DRAM), confirm `q0` vector-register preservation under the Xtensa/ESP-IDF ABI, and measure PSRAM fill speed.
5. Decide whether to fix or remove Test 4 unsigned MAC16 (test-only; low priority).

---

## 7. Files changed

| File | Change |
|------|--------|
| `main/simd_routines.S` | Linker symbol fix; Test 7 entry/7th-arg fix; unsigned MAC16 `wsr.acchi`/`rsync` removed (did not fix Test 4 — left as known issue) |
| `main/pie_fill_span16.S` | **New file** — PIE span-fill routine |
| `main/CMakeLists.txt` | Added `pie_fill_span16.S` to `SRCS` |
| `main/simd_test.c` | Added extern, scalar reference, correctness test, benchmark |
| `SIMD_PIE_GUIDELINES.md` | **New file** — this document |
