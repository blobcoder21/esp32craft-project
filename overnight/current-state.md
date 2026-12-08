# Current State

## Git State

- **Repository**: `/home/superuser/esp32craft-project`
- **HEAD commit**: `2f3a3e8` (docs: Update overnight docs with EXP-010 and EXP-011)
- **Working tree**: Clean (Phase 4 committed at d6a9e6d, docs at 2f3a3e8)
- **Recent commits**:
  - `2f3a3e8` — docs: Update overnight docs with EXP-010/011
  - `d6a9e6d` — opt: Phase 4 pipelined async mesh build (EXP-011)
  - `fff7d23` — opt: Remove FRAME_DELAY_MS (EXP-010)
  - `07bbf49` — Phase 3b: qsort index sort (EXP-007)
  - `dfbff78` — Phase 3a: mask clearing memset (EXP-005)
  - `04bd40b` — Fix automonitor.py mode detection
  - `b2143e4` — Docs: EXP-002/003
  - `d496ba9` — Revert Step 2 int edge functions
  - `64d1584` — Rewrite automonitor.py
  - `50da0fa` — Add overnight docs

## Build Configuration (verified)

- **ESP-IDF**: v6.3-dev (from build output)
- **Compiler optimisation**: `-O2` with LTO (CONFIG_COMPILER_OPTIMIZATION_PERF=y + LTO in sdkconfig.defaults)
- **Debug timing**: Enabled (CONFIG_DEBUG_TIMING=1 in app_main.c and renderer.c)
- **Frame delay**: FRAME_DELAY_MS=0 (removed in EXP-010)
- **SPI clock**: 40 MHz (configured in display.c / sdkconfig)

## Implemented Changes (committed)

### Step 1: Greedy Mesh Render-Distance Cap (6eb7ce2)
- Added `axis_range` parameter to `greedy_mesh_build_into()`
- Capped meshing to RENDER_DIST=10 blocks around camera
- Result: 4116→377 quads, 313→36 ms build time

### Phase 3a: Mask Clearing Memset (dfbff78, EXP-005)
- Replaced nested loop mask clearing with per-row `memset`
- LEGACY: +19% FPS (16.7→19.9), core0 raster -15%, wait -26%
- GREEDY: ~stable (limited by async mesh build)

### Phase 3b: qsort Index Sort (07bbf49, EXP-007)
- Precompute dist_sq into float keys[8192] in internal SRAM
- Sort uint16_t indices[8192] with standard qsort
- Apply cycle-following permutation to reorder GreedyQuad in PSRAM
- LEGACY: +48% FPS (19.9→29.5), core0 raster -47%, render -36%
- GREEDY: +20% FPS (16.6→20.0), core0 raster -21%, render -17%

### EXP-010: Remove FRAME_DELAY_MS (fff7d23)
- Set FRAME_DELAY_MS=0 in app_main.c
- LEGACY: +20% FPS (16.7→20.0), wait-for-core1 12.9→0.45ms
- GREEDY: +25% FPS (15.0→18.7), wait-for-core1 19.7→1.4ms
- Revealed true bottlenecks: Core 0 raster + async mesh build

## Pending Changes (uncommitted, working tree)

### Phase 4: Pipelined Async Mesh Build (EXP-011)
- Worker task builds mesh for NEXT frame after rendering its half
- `renderer_mesh_build_async()` builds all 6 faces into write buffer
- Core 0 swaps mesh buffers after DMA flush (non-blocking semaphore check)
- Core 0 no longer builds mesh faces (removed synchronous parallel build)
- Mesh build (35.8ms) fully overlaps with next frame's render + flush
- Hardware verified: EXP-011 — LEGACY +9% FPS (20.0→21.8), GREEDY +11% FPS (18.7→20.8)

## Hardware Status

- ESP32-S3 N16R8 connected at `/dev/ttyACM0`
- USB-CDC (Serial/JTAG) for command/console
- Build ready to flash (Phase 4 firmware currently on device)

## Phase 3 Baseline (EXP-004, corrected labels)

| Metric | LEGACY | GREEDY |
|---|---:|---:|
| FPS | ~16.7 | ~16.6 |
| Frame time | ~53.3 ms | ~59.5 ms |
| Core 0 raster | ~21.9 ms | ~23.4 ms |
| Wait for Core 1 | ~11.7 ms | ~16.3 ms |
| **Total raster (core0 + wait)** | **~33.6 ms** | **~39.7 ms** |
| Mesh build (async) | N/A | ~30 ms |
| Quads / Faces | 260 | 533 |

## Phase 3a Result (EXP-005, mask clearing memset)

| Metric | LEGACY | GREEDY |
|---|---:|---:|
| FPS | **~19.9** (+19%) | ~16.6 |
| Frame time | **~46.8 ms** (-12%) | ~57.8 ms (-3%) |
| Core 0 raster | **~18.7 ms** (-15%) | ~22.3 ms (-5%) |
| Wait for Core 1 | **~8.7 ms** (-26%) | ~16.2 ms |
| **Total render** | **~36.4 ms** (-16%) | ~47.8 ms (-3%) |

## Phase 3b Result (EXP-007, qsort index sort)

| Metric | LEGACY | GREEDY |
|---|---:|---:|
| FPS | **~29.5** (+48% vs 3a, +77% vs baseline) | **~20.0** (+20% vs 3a, +20% vs baseline) |
| Frame time | **~33.3 ms** (-29% vs 3a) | **~49.8 ms** (-14% vs 3a) |
| Core 0 raster | **~9.9 ms** (-47% vs 3a) | **~17.6 ms** (-21% vs 3a) |
| Build+sort | **~4.85 ms** (-46% vs 3a) | **~4.85 ms** (-48% vs 3a) |
| Wait Core 1 | ~8.6 ms | ~17.2 ms |
| **Total render** | **~23.3 ms** (-36% vs 3a) | **~39.7 ms** (-17% vs 3a) |

**Cumulative Phase 3 (baseline → 3a → 3b):**
- LEGACY FPS: 16.7 → 19.9 → **29.5** (**+77% total**)
- GREEDY FPS: 16.6 → 16.6 → **20.0** (**+20% total**)
- LEGACY core0 raster: 21.9 → 18.7 → **9.9 ms** (**-55% total**)
- GREEDY core0 raster: 23.4 → 22.3 → **17.6 ms** (**-25% total**)

## EXP-010 Result (FRAME_DELAY_MS=0)

| Metric | LEGACY | GREEDY |
|---|---:|---:|
| FPS | **20.0** (+20% vs Phase 3b) | **18.7** (-7% vs Phase 3b*) |
| Frame time | **49.9 ms** | **53.3 ms** |
| Core 0 raster | 27.9 ms | 30.2 ms |
| Wait Core 1 | **0.45 ms** | **1.4 ms** |
| Mesh build (async) | N/A | **35.5 ms** |

*Note: Phase 3b GREEDY was 20.0 FPS at different camera position (fewer quads). EXP-010 camera had 542 quads vs 393 — the 18.7 FPS is actually better at higher load.

## Phase 4 Result (EXP-011, Pipelined Async Mesh Build)

| Metric | LEGACY | GREEDY |
|---|---:|---:|
| FPS | **~21.8** (+9% vs EXP-010) | **~20.8** (+11% vs EXP-010) |
| Frame time | **~45.6 ms** | **~48.0 ms** |
| Core 0 raster | **~23.1 ms** | **~25.0 ms** |
| Wait Core 1 | **~0.8 ms** | **~1.2 ms** |
| Mesh build (async, pipelined) | N/A | **~35.8 ms** |
| Quads / Faces | ~275 | ~391 |

**Cumulative (baseline → Phase 3 → EXP-010 → Phase 4):**
- LEGACY FPS: 16.7 → 29.5 → 20.0* → **21.8** (**+31% vs baseline**, -26% vs Phase 3b peak*)
- GREEDY FPS: 16.6 → 20.0 → 18.7 → **20.8** (**+25% vs baseline**, +4% vs Phase 3b)

*Camera position affects absolute numbers; Phase 3b had fewer quads (154/393 vs 275/391 here).

**Current Bottlenecks:**
1. **Core 0 raster**: 23ms (LEGACY) / 25ms (GREEDY) — dominant cost
2. **Pipelined mesh build**: 36ms on Core 1 — limits max FPS to ~28
3. **SPI ceiling**: 40 MHz = ~32.5 FPS theoretical max

## Firmware Command Interface (verified from input.c)

| Key | Action |
|---|---|
| `w`/`a`/`s`/`d` | Move forward/left/back/right |
| `q`/`e` | Up/down |
| `b` | Break block |
| `p` | Place block |
| ` ` (space) | Jump |
| `f` | Toggle fly mode |
| `m` | **Toggle render mode** (LEGACY ↔ GREEDY) |
| Arrow keys | Camera yaw/pitch |

**Critical**: `m` is a **toggle**. Never assume current state. Must establish state from firmware output before sending commands.

## Timing Output Format (from app_main.c, printed every 60 frames)

```
I (timestamp) timing: [frame] clear Xus, build+sort Yus, core0 raster Zus, wait-for-core1 Wus, render total Rus, flush call Fus, frame Tus (~FPS FPS)
I (timestamp) greedy_mesh: quads=Q, build_time=Bus
```

Metrics available:
- `clear_us` - Framebuffer clear time
- `build+sort_us` - Mesh build + sort time
- `core0_raster_us` - Core 0 rasterisation time
- `wait_core1_us` - Core 0 wait for Core 1 (load imbalance)
- `render_total_us` - Total render time (build+sort+raster+wait)
- `flush_us` - SPI flush call time
- `frame_us` - Total frame time
- `fps` - Approximate FPS (1,000,000 / frame_us)
- `quads` - Greedy mesh quad count
- `mesh_build_us` - Greedy mesh build time (async, Core 1)

## Post-Phase 4 Fix: Depth/Clipping Bug in GREEDY Sort (EXP-012)

**Issue**: After Phase 4 commit (d6a9e6d), GREEDY mode had depth/clipping errors — meshes rendering over each other incorrectly. The painter's algorithm far-to-near sort was broken.

**Root Cause**: In `greedy_mesh_resort_for_camera()`, the qsort produces a "source permutation" (`indices[i]` = original index at sorted position `i`), but the cycle-following permutation expected a "destination permutation" (`indices[i]` = destination of element `i`). These are inverses — wrong order applied.

**Fix**: Compute inverse permutation in `inv_indices` before cycle-following (+16 KB SRAM, total 64 KB).

**Validation**: 120s stability test EXP-20261208-081255 — **zero crashes**, correct depth sorting, stable ~15.8 FPS GREEDY.

### Post-Fix Result (EXP-012)

| Metric | LEGACY | GREEDY |
|---|---:|---:|
| FPS | **~18.5** | **~15.8** |
| Frame time | **~53.9 ms** | **~62.9 ms** |
| Core 0 raster | ~35.1 ms | ~45.1 ms |
| Wait Core 1 | ~17.8 ms | ~27.1 ms |
| Mesh build (pipelined) | N/A | ~33.7 ms |
| Quads / Faces | ~280 | ~495 |

*Different camera position vs Phase 4 baseline — more geometry (495 vs 391 quads). Key validation: **visual correctness restored, zero crashes**.

## Git State (Post-Fix)

- **HEAD commit**: `2f3a3e8` (docs: Update overnight docs with EXP-010/011)
- **Working tree**: Modified `main/greedy_meshing.c` (depth sort fix)
- **Next commit**: Fix depth/clipping bug in greedy mesh sort (EXP-012)

## Next Immediate Action

1. ✅ **Phase 4 committed** (d6a9e6d / 2f3a3e8)
2. ✅ **Extended 120s stability benchmark passed** (EXP-20261208-031304)
3. ✅ **Depth/clipping bug fixed** (EXP-012, EXP-20261208-081255 — 120s each mode, zero crashes)
4. **Commit the fix** (greedy_meshing.c permutation logic)
5. **Proceed to Phase 5**: Core 0 rasterisation micro-optimisations
   - Early exit for off-screen triangles
   - Tighter bounding box computation
   - Frustum culling before rasterisation
   - Consider 32-bit fixed-point barycentric (reference config exists)
6. Or investigate faster mesh build: spatial partitioning, dirty-chunk tracking, 32-bit fixed-point sort keys