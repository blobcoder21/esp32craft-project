# Current State

## Git State

- **Repository**: `/home/superuser/esp32craft-project`
- **HEAD commit**: `6eb7ce217908a2a367c85c090e8fbe6f5132f66c` (Step 1: greedy render-distance cap)
- **Working tree**: Uncommitted changes to `main/config.h` and `main/renderer.c` (Step 2: incremental integer edge-function rasteriser)
- **Staged**: `automonitor.py` (pre-existing, not yet adapted)

## Build Configuration (verified)

- **ESP-IDF**: v6.3-dev (from build output)
- **Compiler optimisation**: `-O2` with LTO (CONFIG_COMPILER_OPTIMIZATION_PERF=y + LTO in sdkconfig.defaults)
- **Debug timing**: Enabled (CONFIG_DEBUG_TIMING=1 in app_main.c and renderer.c)
- **Frame delay**: FRAME_DELAY_MS=16 (artificial delay, excluded from reported FPS)
- **SPI clock**: 40 MHz (configured in display.c / sdkconfig)

## Implemented Changes (committed)

### Step 1: Greedy Mesh Render-Distance Cap (HEAD: 6eb7ce2)
- Added `axis_range` parameter to `greedy_mesh_build_into()`
- Capped meshing to RENDER_DIST=10 blocks around camera
- Result: 4116→377 quads, 313→36 ms build time

## Pending Changes (uncommitted, working tree)

### Phase 3b: qsort index sort optimisation (main/greedy_meshing.c: greedy_mesh_resort_for_camera)
- Precompute dist_sq into float keys[8192] in internal SRAM
- Sort uint16_t indices[8192] with standard qsort (comparator reads keys from SRAM)
- Apply cycle-following permutation to reorder GreedyQuad structs in PSRAM
- **Hardware verified**: EXP-007 — LEGACY +48% FPS (19.9→29.5), core0 raster -47%, render -36%
- GREEDY +20% FPS (16.6→20.0), core0 raster -21%, render -17%
- **Git**: To be committed

## Hardware Status

- ESP32-S3 N16R8 connected at `/dev/ttyACM0`
- USB-CDC (Serial/JTAG) for command/console
- Build ready to flash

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

## Next Immediate Action

1. Adapt `automonitor.py` to meet overnight goal requirements
2. Flash Step 2 build to hardware
3. Run baseline measurements for LEGACY and GREEDY modes
4. Compare Step 2 vs Step 1 raster times
5. Commit Step 2 if improved, otherwise revert and investigate