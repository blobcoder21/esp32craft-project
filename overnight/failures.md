# Failures, Regressions & Known Issues

*Record of failed approaches, regressions, and known issues. Never silently discard failed experiments.*

---

## Known Issues (Pre-existing)

### ISSUE-001: Z-Buffer Allocated But Unused
- **Status**: Known, deferred
- **Impact**: 153,600 bytes PSRAM allocated but rasteriser doesn't perform depth test
- **Risk**: If enabled later, need atomic updates or per-core z-buffers
- **Resolution**: Documented in architecture.md; gate on explicit approval

### ISSUE-002: Frame Delay Artificial Limit
- **Status**: Known, by design
- **Impact**: `FRAME_DELAY_MS=16` adds 16 ms/frame; reported FPS excludes this delay
- **Note**: Real FPS = 1000 / (frame_us/1000 + 16). At 43 ms frame, real FPS ≈ 17 vs reported 23
- **Resolution**: Keep for now; remove only when approaching SPI ceiling

### ISSUE-003: Greedy Mesh Double-Buffer ABA Risk
- **Status**: Theoretical concern
- **Impact**: `renderer_build_greedy_mesh_async()` swaps read/write pointers; if interrupted, could swap stale pointer
- **Mitigation**: Single-writer (Core 1), single-reader (Core 0) with semaphore — low risk but unverified
- **Resolution**: Add assertion or sequence counter if evidence of corruption appears

---

## Failed Experiments (This Session)

*None yet — session just started.*

---

## Regressions to Watch For

| Risk | Detection Method | Threshold |
|---|---|---|
| Rasteriser produces gaps on shared edges | Visual inspection + reference comparison | Any gap = revert |
| Rasteriser double-draws shared edges | Visual inspection (color fringing) | Any fringe = revert |
| Integer overflow on large coordinates | Test with camera far from origin | Any crash/artifact = fix |
| Mesh build time increases | Timing log `meshBuildUs` | >50 ms = investigate |
| Sort time increases | Timing log `sortUs` | >5 ms = investigate |
| FPS drops vs previous step | Timing log `fps` | Any drop = investigate |

---

## Resolution Template

When a failure/regression occurs:

1. **Document** in this file with ID (e.g., REG-001)
2. **Reproduce** minimal case
3. **Bisect** to offending commit/change
4. **Analyze** root cause
5. **Fix** or **revert** with evidence
6. **Update** experiment log with conclusion
7. **Update** next-steps.md with corrected path