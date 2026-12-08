# Technical Decisions

*Chronological record of important technical decisions and their reasoning.*

---

## Decision 0: Baseline Compiler Optimisation — `-O2` + LTO

**Date**: Pre-session (established in sdkconfig.defaults)
**Context**: Default ESP-IDF build uses `-Og` for debuggability.
**Decision**: Set `CONFIG_COMPILER_OPTIMIZATION_PERF=y` (→ `-O2`) and enable LTO globally via `sdkconfig.defaults`.
**Reasoning**: 
- Previous experiment showed `-Og` → ~11 FPS, `-O2` → ~23 FPS (2× improvement)
- LTO enables cross-file inlining and dead-code elimination
- Debug symbols preserved; `CONFIG_DEBUG_TIMING` provides runtime visibility
**Evidence**: `compile_commands.json` confirms `-O2` and `-flto` applied to renderer.c
**Status**: **Locked in** — all subsequent measurements use this baseline.

---

## Decision 1: Greedy Mesh Render-Distance Cap (Step 1)

**Date**: Committed at HEAD `6eb7ce2`
**Context**: Full-world greedy meshing (64×32×64) generated 4116 quads, 313 ms build time.
**Decision**: Cap meshing to camera-centered cube with `RENDER_DIST=10` blocks (21×21×21 = 9261 voxels vs 131072 full world).
**Changes**:
- `greedy_mesh_build_into()` signature: added `dist` parameter
- `greedy_mesh_build()` calls `greedy_mesh_build_into(..., RENDER_DIST)`
- `RENDER_DIST` defined in `renderer.h` = 10
**Result**: 4116→377 quads, 313→36 ms build (8.8× faster)
**Trade-off**: Distant geometry not rendered. Acceptable for voxel game where far blocks are small.
**Status**: **Committed** — baseline for all subsequent measurements.

---

## Decision 2: Incremental Integer Edge-Function Rasteriser (Step 2)

**Date**: Current working tree (uncommitted)
**Context**: Reference rasteriser uses per-pixel float barycentric (3 multiplies, 3 subtracts, 3 compares per pixel).
**Decision**: Replace with incremental integer edge functions using `int64_t`.
**Algorithm**:
- Edge function `E(x,y) = A*x + B*y + C` where `A = ya-yb`, `B = xb-xa`, `C = xa*yb-xb*ya`
- Stepping right by 1 pixel: `E(x+1,y) = E(x,y) + A` (single addition)
- Per-pixel: 3 additions + 3 sign checks (vs 6 float ops + 3 compares)
- `int64_t` prevents overflow with large off-screen projected coordinates
- Same bounding-box visit semantics as reference
**Reference preservation**: `CONFIG_RENDER_RASTER_REFERENCE=1` enables scalar float version for validation
**Status**: **Implemented, build verified, hardware measurement pending**

---

## Decision 3: Double-Buffered Greedy Mesh (Async Build)

**Date**: Existing in renderer.c (Step 4 from prior work)
**Context**: Synchronous mesh build blocked render loop.
**Decision**: Core 1 builds next frame's mesh into write buffer while Core 0 renders from read buffer. Atomic pointer swap on completion.
**Status**: **Implemented** — already in codebase, not a new decision.

---

## Decision 4: Framebuffer in PSRAM (Double-Buffered)

**Date**: Existing in display.c
**Context**: 320×240×2 = 153,600 bytes per framebuffer. Internal SRAM too constrained.
**Decision**: Allocate both framebuffers in PSRAM (`MALLOC_CAP_SPIRAM`). DMA bounce buffers in internal SRAM.
**Status**: **Implemented** — verified working, no concurrent access races.

---

## Decision 5: Z-Buffer Allocated But Disabled

**Date**: Existing in display.c
**Context**: Z-buffer allocated (153,600 bytes in PSRAM) but rasteriser doesn't use it.
**Decision**: Keep allocated for future use; do not enable without explicit approval and memory analysis.
**Status**: **Deferred** — documented as known state.

---

## Decision 6: No Per-Function Optimisation Pragmas

**Date**: This session
**Context**: GCC supports `#pragma GCC optimize("O3")` per function.
**Decision**: Use global `-O2` + LTO only. No per-file or per-function overrides unless measurement proves necessity.
**Reasoning**: Global optimisation is predictable, debuggable, and LTO handles cross-file inlining. Pragmas create maintenance burden and inconsistent behaviour.
**Status**: **Policy** — applies to all future changes.

---

## Decision 7: SIMD / PIE Only After Scalar Exhaustion

**Date**: This session (per Master Brief §8)
**Context**: ESP32-S3 has 128-bit PIE vector extension. Previous specs included unverified assembly.
**Decision**: Do not write SIMD until:
1. Scalar optimisation leaves measured bottleneck in span fill/clear/mask ops
2. Scalar reference implementation exists and is validated
3. Hardware validation protocol passed (alignment, boundaries, canary bytes, etc.)
**Status**: **Policy** — gate for Phase 5.

---

## Decision 8: SPI Clock — Stay at 40 MHz Until Software Ceiling

**Date**: This session (per Master Brief §9, §11)
**Context**: User believes 60 MHz worked in earlier experiment; 80 MHz theoretical.
**Decision**: Keep 40 MHz production config. Only experiment with 60 MHz after:
- Software pipeline approaches 32.55 FPS ceiling
- Signal integrity verified on this board
- No pixel corruption / transfer failures over extended run
**Status**: **Policy** — gate for Phase 6.

---

## Decision 9: Measure Before Commit (All Steps)

**Date**: This session (per Master Brief §1, §12)
**Context**: Previous agents may have committed without hardware validation.
**Decision**: No optimisation committed without:
1. Clean build
2. Hardware flash + 60+ frame capture per mode
3. Before/after comparison on same scene/camera
4. Visual correctness check
5. Explicit "keep or revert" conclusion in experiment report
**Status**: **Policy** — Step 2 pending this gate.