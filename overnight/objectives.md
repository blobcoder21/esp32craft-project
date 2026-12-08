# Engineering Objectives

## Overall Goal

Develop ESP32Craft into a substantially better-performing, reliable voxel renderer through disciplined embedded systems engineering.

Success measured by:
1. Verified architectural understanding
2. Reliable hardware instrumentation
3. Reproducible performance measurements
4. Actual performance improvements
5. Preserved rendering correctness
6. Maintainable and buildable codebase
7. Complete persistent engineering documentation

## Milestone Status

| Phase | Description | Status | Notes |
|---|---|---|---|
| Phase 0 | Repository & architecture audit | **Complete** | Verified: task/core model, framebuffer ownership, memory layout, build config |
| Phase 1 | Establish baseline | **Complete** | Baseline: LEGACY ~16.7 FPS, GREEDY ~16.5 FPS (Step 1 capped) |
| Phase 2 | First software optimisation (rasteriser) | **In Progress** | Step 2 implemented, build verified, **hardware measurement pending** |
| Phase 3 | Mesher architecture | Pending | |
| Phase 4 | Memory architecture | Pending | |
| Phase 5 | SIMD / PIE | Pending | Only if scalar leaves significant bottleneck |
| Phase 6 | Display link (SPI clock) | Pending | Only if software approaches 40 MHz ceiling |

## Outstanding Work (Prioritised by Evidence)

### Immediate (must complete before proceeding)

1. **Measure Step 2 on hardware** — Flash current build, capture LEGACY and GREEDY timing logs (60+ frames each), compare raster time vs Step 1 baseline
2. **Validate correctness** — Visual inspection: no missing triangles, no flickering on shared edges, correct colors
3. **Test reference rasteriser** — Toggle `CONFIG_RENDER_RASTER_REFERENCE=1`, rebuild, verify identical output
4. **Commit or revert Step 2** — Based on measurement evidence

### Short-term (after Step 2 validated)

5. **Profile mesher** — Current greedy mesh build ~36 ms (async on Core 1). Investigate if bounds can be tightened further or mask clearing optimised
6. **Profile sort** — qsort on PSRAM quads. Consider compact sorting-key array
7. **Investigate framebuffer ownership** — Verify double-buffering is correct, no concurrent access races

### Medium-term

8. **Chunk-based mesh caching** — Evaluate 4×4 chunk layout (16×32×16 per chunk) with dirty flags
9. **Internal SRAM framebuffer** — Measure `MALLOC_CAP_INTERNAL` free heap; evaluate 1 or 2 internal framebuffers
10. **SIMD span fill / clear** — Only if raster/clear remains bottleneck after scalar optimisations

### Long-term / Conditional

11. **60 MHz SPI** — Only if software pipeline approaches 32.55 FPS ceiling
12. **TE signal sync** — If ILI9341 module exposes TE, investigate tear-free updates

## Non-Goals (Explicit)

- Rewrite renderer from scratch
- Change world generation, break/place logic, camera controls
- Introduce z-buffer without approval
- Add speculative SIMD / assembly
- Chase 100 FPS over 40 MHz full-frame SPI link
- Sacrifice correctness for benchmark numbers

## Decision Gates

Before each major architectural decision (framebuffer ownership, z-buffer, chunk caching, SIMD):
- Document alternatives and consequences
- Present trade-offs with evidence
- Receive explicit approval before implementing