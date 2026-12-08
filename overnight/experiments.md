# Experiment Log

*Chronological record of experiments and outcomes.*

---

## Experiment 0: Compiler Optimisation Baseline

**ID**: EXP-000
**Date**: Pre-session (prior agent)
**Hypothesis**: Global `-O2` + LTO improves performance over default `-Og`.
**Baseline**: `-Og` build, ~11 FPS observed.
**Changes**: `CONFIG_COMPILER_OPTIMIZATION_PERF=y` + LTO in `sdkconfig.defaults`.
**Files**: `sdkconfig.defaults`
**Git**: Pre-session (in HEAD history)
**Build**: Success
**Hardware Test**: Yes (prior agent)
**Measured Performance**:
| Config | FPS | Frame Time |
|---|---:|---:|
| `-Og` | ~11 | ~90 ms |
| `-O2` + LTO | ~23 | ~43 ms |

**Correctness**: No regressions reported.
**Conclusion**: **Keep**. Established as fixed baseline for all subsequent work.
**Next Action**: Proceed to Phase 0 audit.

---

## Experiment 1: Greedy Mesh Render-Distance Cap (Step 1)

**ID**: EXP-001
**Date**: Committed at HEAD `6eb7ce2`
**Hypothesis**: Capping greedy meshing to camera neighbourhood reduces quad count and build time without visual loss.
**Baseline**: Full-world greedy mesh: 4116 quads, 313 ms build.
**Changes**:
- `greedy_mesh_build_into(GreedyMesh*, cx, cy, cz, dist)` — added `dist` parameter
- `greedy_mesh_build()` → calls with `RENDER_DIST=10`
- `RENDER_DIST` defined in `renderer.h`
**Files**: `main/greedy_meshing.c`, `main/greedy_meshing.h`, `main/renderer.h`
**Git**: `6eb7ce217908a2a367c85c090e8fbe6f5132f66c`
**Build**: Success
**Hardware Test**: Yes (prior agent)
**Measured Performance**:
| Metric | Before | After | Change |
|---|---:|---:|---:|
| Quads | 4116 | 377 | -91% |
| Mesh build | 313 ms | 36 ms | -88% |
| LEGACY FPS | — | ~16.7 | — |
| GREEDY FPS | — | ~16.5 | — |
| GREEDY raster | — | ~22 ms | — |

**Correctness**: Visual inspection — distant blocks not rendered, near field intact.
**Conclusion**: **Keep**. Committed at HEAD. Establishes baseline for Step 2.
**Next Action**: Step 2 rasteriser optimisation.

---

## Experiment 2: Incremental Integer Edge-Function Rasteriser (Step 2)

**ID**: EXP-002
**Date**: Current session (uncommitted)
**Hypothesis**: Replacing per-pixel float barycentric with incremental integer edge functions reduces raster time significantly.
**Baseline** (Step 1 capped, from EXP-001):
| Mode | FPS | Raster Time |
|---|---:|---:|
| LEGACY | ~16.7 | ~32 ms |
| GREEDY | ~16.5 | ~22 ms |

**Changes**:
- Added `CONFIG_RENDER_RASTER_REFERENCE` to `main/config.h` (default 0)
- `fill_triangle_fb_range()`: incremental integer edge functions using `int64_t`
- Reference implementation preserved under `#if CONFIG_RENDER_RASTER_REFERENCE`
- Identical bounding-box visit semantics
**Files**: `main/config.h`, `main/renderer.c`
**Git**: Uncommitted (working tree)
**Build**: Success (`-O2` + LTO verified)
**Hardware Test**: **PENDING** — requires flash and measurement
**Measured Performance**: TBD
**Correctness**: TBD — must validate:
- Both triangle windings (CCW/CW)
- Degenerate/thin triangles
- Screen-edge clipping
- Shared edges (no gaps/double-draw)
- Core scanline boundaries
- Large off-screen coordinates (int64_t overflow protection)
- Exact RGB565 output match vs reference

**Next Action**: 
1. Flash current build to hardware
2. Capture LEGACY timing (60+ frames)
3. Send `m` to toggle GREEDY, capture GREEDY timing (60+ frames)
4. Toggle `CONFIG_RENDER_RASTER_REFERENCE=1`, rebuild, flash, validate identical output
5. Compare raster times vs EXP-001 baseline
6. Commit or revert based on evidence