# ESP32Craft Overnight Engineering Session

Persistent documentation for the autonomous ESP32Craft optimisation session.

## Structure

```
overnight/
├── README.md              # This file
├── current-state.md       # Current implementation, Git state, working config, progress
├── objectives.md          # Overall engineering objectives and outstanding milestones
├── architecture.md        # Verified architecture, execution model, framebuffer ownership, memory layout
├── decisions.md           # Important technical decisions and their reasoning
├── experiments.md         # Chronological record of experiments and outcomes
├── failures.md            # Failed approaches, regressions and known issues
├── next-steps.md          # Concrete next actions, prioritised by evidence
├── benchmarks/
│   └── results.csv        # Aggregated benchmark results
└── logs/
    └── [individual experiment sessions]  # Raw serial logs per session
```

## Purpose

This directory serves as the **single source of truth** for the engineering session. If the conversational context is compacted, the agent must reconstruct state by reading these files in order:

1. `README.md`
2. `current-state.md`
3. `objectives.md`
4. `next-steps.md`
5. Relevant sections of `architecture.md`
6. Recent experiment reports in `experiments.md`
7. Git status and recent commits
8. Latest hardware logs in `logs/`

## Master Agent Brief

The engineering work follows the Master Agent Brief v4 (see conversation checkpoint). Key principles:

- Investigate before modifying
- Measure before and after every optimisation
- Implement one logical change at a time
- Build after every change
- Test on actual hardware
- Maintain working, buildable repository state
- Keep scalar/reference implementations for validation
- Never silently make architectural decisions involving memory, concurrency, or rendering correctness

## Hardware

- ESP32-S3 N16R8 (dual-core Xtensa LX7 @ 240 MHz, 512 KiB SRAM, 8 MB PSRAM, 16 MB Flash)
- ILI9341 display (320×240 RGB565, SPI2 @ 40 MHz)
- Theoretical SPI ceiling: 32.55 FPS at 40 MHz

## Current Baseline (from previous session)

| Metric | LEGACY | GREEDY |
|---|---:|---:|
| FPS | ~16.7 | ~16.5 |
| Raster time | ~32 ms | ~22 ms |
| Quads | N/A | 377 (capped at RENDER_DIST=10) |
| Mesh build | N/A | ~36 ms |

Compiler: `-O2` + LTO (fixed in sdkconfig.defaults)
Frame delay: 16 ms artificial delay (FRAME_DELAY_MS)