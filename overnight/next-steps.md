# Next Steps

*Concrete next actions, prioritised by evidence. Updated after each experiment.*

---

## Immediate (Blocking)

### 1. Adapt `automonitor.py` for Reliable Hardware Testing
**Priority**: CRITICAL — required for all subsequent measurements
**Status**: IN PROGRESS
**Details**: Current script is minimal. Must meet overnight goal requirements:
- Reliable serial connection with DTR/RTS handling
- Timestamped capture + persistent raw logs
- Structured machine-readable event logs
- Command logging (what was sent, when)
- Connection error / disconnection handling
- Bounded retries (no infinite loops)
- Meshing-state awareness (`m` is toggle, not setter)
- Benchmark session support (repeatable, comparable)
**Files**: `automonitor.py` (to be rewritten), `overnight/logs/` (output)

### 2. Flash Step 2 Build & Capture Baseline
**Priority**: CRITICAL — Step 2 validation gate
**Status**: PENDING (requires adapted automonitor.py)
**Procedure**:
1. Flash current build (`idf.py -p /dev/ttyACM0 flash`)
2. Start monitor capture
3. Ensure LEGACY mode (check firmware output for "Render mode: LEGACY")
4. Capture 60+ frames of timing logs
5. Send `m` to toggle GREEDY (verify "Render mode: GREEDY")
6. Capture 60+ frames of timing logs
6. Optional: Set `CONFIG_RENDER_RASTER_REFERENCE=1`, rebuild, flash, validate identical output
**Success Criteria**: Raster time reduced vs EXP-001 baseline (LEGACY ~32 ms, GREEDY ~22 ms)

### 3. Analyse Step 2 Results & Commit/Revert
**Priority**: CRITICAL
**Status**: PENDING (requires Step 2 data)
**Decision Matrix**:
| Outcome | Action |
|---|---|
| Raster ↓ significantly, correctness ✓ | Commit Step 2, proceed to Phase 3 |
| Raster ↓ marginally, correctness ✓ | Commit Step 2, proceed to Phase 3 |
| Raster ↔ or ↑, correctness ✓ | Revert Step 2, investigate alternative rasteriser |
| Correctness ✗ (gaps, fringes, crashes) | Revert Step 2, fix or abandon |

---

## Short-Term (After Step 2 Validated)

### 4. Profile Mesher Hotspots
**Priority**: HIGH
**Status**: PENDING
**Targets**:
- Mask clearing: nested loops → `memset` for contiguous spans
- Slice bounds: verify camera bounds passed to all slice loops
- PSRAM `qsort` overhead: consider compact sorting-key array (uint32_t key + index)
- Async build time: `meshBuildUs` currently ~36 ms on Core 1

### 5. Verify Framebuffer Ownership & Concurrency
**Priority**: HIGH
**Status**: PENDING
**Actions**:
- Add runtime assertion: flush task only reads buffer index `s_fb_index ^ 1`
- Measure internal SRAM free heap: `heap_caps_get_free_size(MALLOC_CAP_INTERNAL)`
- Evaluate moving 1 framebuffer to internal SRAM (if space permits)

### 6. Investigate Sort Optimisation
**Priority**: MEDIUM
**Status**: PENDING
**Approach**: Replace `qsort(GreedyQuad*)` with `qsort(uint32_t key + index)` where key = packed distance + face dir. Reduces PSRAM traffic during sort.

---

## Medium-Term

### 7. Chunk-Based Mesh Caching Evaluation
**Priority**: MEDIUM (evidence-dependent)
**Status**: PENDING
**Design**: 4×4 horizontal chunks × 16×32×16 voxels. Dirty flags on block edit. Frustum + distance cull per chunk.
**Gate**: Only implement if simpler mesher bounds + sort optimisation insufficient.

### 8. Internal SRAM Framebuffer (Single or Double)
**Priority**: MEDIUM
**Status**: PENDING
**Gate**: Requires measured internal SRAM budget. If `MALLOC_CAP_INTERNAL` largest block > 160 KB, test single internal FB.

### 9. SIMD Span Fill / Clear
**Priority**: LOW (conditional)
**Status**: PENDING
**Gate**: Only if raster/clear remains top bottleneck after scalar optimisations. Full validation protocol required.

---

## Long-Term / Conditional

### 10. 60 MHz SPI Experiment
**Priority**: LOW
**Status**: PENDING
**Gate**: Software pipeline > 28 FPS sustained (85% of 40 MHz ceiling). Signal integrity verification required.

### 11. TE Signal Sync (Tear-Free)
**Priority**: LOW
**Status**: PENDING
**Gate**: ILI9341 module exposes TE pin. Only if tearing visually objectionable at target FPS.

---

## Documentation Maintenance (Continuous)

- Update `current-state.md` after every experiment
- Append to `experiments.md` with full report
- Record failures in `failures.md`
- Update `benchmarks/results.csv` with new data
- Save raw logs to `logs/EXP-XXX_<timestamp>/`
- Commit coherent milestones (not every file edit)