# Verified Architecture

*Last updated: After Phase 0 audit*

## Execution Model

### Task / Core Ownership Table

| Task | Core | Responsibilities | Shared Resources |
|---|---|---|---|
| **Main / App** | Core 0 (pinned) | Game loop, input polling, render orchestration, LCD flush task creation | Framebuffers, render stats, world grid |
| **LCD Flush** | Core 0 (dedicated task) | Async SPI transfer of framebuffer in 16-row chunks using 2 DMA bounce buffers | Framebuffer (read), DMA buffers, SPI bus |
| **Render Core 0** | Core 0 (main loop) | Clear FB, build/sort legacy faces OR render top half of greedy mesh, wait for Core 1 | Framebuffer (write), greedy mesh read buffer, render stats |
| **Render Core 1** | Core 1 (pinned worker) | Render bottom half of greedy mesh, async build next greedy mesh into write buffer | Framebuffer (write), greedy mesh write buffer, `s_greedy_mesh_dirty` flag |
| **Input** | Core 0 (polled in main loop) | USB-CDC serial commands, GPIO stubs | Input state flags |

### Task Creation & Affinity (from app_main.c, renderer.c)

- **Main task**: `xTaskCreatePinnedToCore(app_main, ..., 0)` — Core 0
- **LCD flush task**: `xTaskCreatePinnedToCore(lcd_flush_task, ..., 0)` — Core 0
- **Worker task (Core 1)**: `xTaskCreatePinnedToCore(render_worker_task, ..., 1)` — Core 1

### Synchronisation Primitives

| Primitive | Used For | Location |
|---|---|---|
| `SemaphoreHandle_t s_render_sem` | Main → Worker: signal frame start | renderer.c |
| `SemaphoreHandle_t s_done_sem` | Worker → Main: signal half-frame done | renderer.c |
| `SemaphoreHandle_t s_flush_done_sem` | Flush task → Main: signal DMA complete | display.c / app_main.c |
| `volatile bool s_greedy_mesh_dirty` | Main ↔ Worker: mesh rebuild needed | renderer.c |
| `volatile bool s_worker_active` | Worker lifecycle | renderer.c |

**No mutexes** — all shared data is either read-only during render (geometry) or single-writer with semaphore signalling.

## Framebuffer Ownership & Lifecycle

### Allocation (display.c)

- **2 full framebuffers** in PSRAM: `g_framebuffer[2]` (each 320×240×2 = 153,600 bytes)
- **Z-buffer** in PSRAM: `g_zbuffer` (320×240×2 = 153,600 bytes) — *currently unused but allocated*
- **2 DMA bounce buffers** in internal SRAM (DMA_CAPABLE): 16 rows × 320 × 2 = 10,240 bytes each

### Double-Buffering Scheme

```
Frame N:
  Main (Core 0)          Worker (Core 1)           Flush Task (Core 0)
  ─────────────          ───────────────           ──────────────────
  Clear FB[A]            ───►                     
  Render top half        Render bottom half  ───►  (waits for s_done_sem)
  Wait for worker ───────►│                       │
  Signal flush start ────────────────────────────►│
                        (async)  Copy FB[A] rows → DMA buf → SPI
                                                    │
                         Frame N+1                  │
  Clear FB[B]           (idle)                  (completes)
  ...
```

**Ownership Guarantee**: The flush task only reads from the framebuffer *after* both render cores have signalled completion via `s_done_sem`. The main task only clears/writes the *other* framebuffer (ping-pong index `s_fb_index ^= 1`). **No concurrent read/write on same buffer.**

### DMA Transfer (display.c)

- `lcd_flush_task` waits on `s_flush_start_sem`
- Transfers 16 rows at a time (320×16×2 = 10,240 bytes = one DMA buffer)
- Uses `spi_device_queue_trans` + `spi_device_get_trans_result` for async DMA
- Double-buffered DMA: while SPI sends buffer 0, CPU fills buffer 1
- Signals `s_flush_done_sem` when complete

## Memory Layout

| Region | Size | Location | Purpose |
|---|---:|---|---|
| Framebuffer ×2 | 307,200 B | PSRAM (MALLOC_CAP_SPIRAM) | Double-buffered RGB565 |
| Z-buffer | 153,600 B | PSRAM | Allocated but unused |
| Greedy mesh read | ~200 KB | PSRAM | `g_greedy_mesh.quads` (MAX_GREEDY_QUADS) |
| Greedy mesh write | ~200 KB | PSRAM | `s_greedy_mesh_write.quads` (async double-buffer) |
| DMA bounce ×2 | 20,480 B | Internal SRAM (DMA_CAPABLE) | SPI transfer staging |
| World voxel grid | 64×32×64 = 131,072 B | Internal SRAM (likely) | Authoritative world data |
| FreeRTOS / IDF | ~200 KB | Internal SRAM | Tasks, stacks, heap overhead |

**Total PSRAM**: ~850 KB of 8 MB available
**Internal SRAM**: Need to measure `heap_caps_get_free_size(MALLOC_CAP_INTERNAL)` at runtime

## Rendering Pipeline

### Legacy Mode (RENDER_MODE_LEGACY)

1. **Clear** — `memset` framebuffer + z-buffer
2. **Build face list** — Iterate visible voxels, generate 6 faces each, frustum cull
3. **Sort** — `qsort` faces by distance (painter's algorithm)
4. **Rasterise** — Core 0: top half, Core 1: bottom half (split by Y)
5. **Flush** — Async SPI transfer

### Greedy Mode (RENDER_MODE_GREEDY)

1. **Clear** — `memset` framebuffer + z-buffer
2. **Check mesh dirty** — If `s_greedy_mesh_dirty`, Core 1 builds mesh async into write buffer
3. **Render** — Core 0: top half of *read* buffer, Core 1: bottom half of *read* buffer
4. **Swap buffers** — On next frame, read↔write buffers swapped atomically
5. **Flush** — Async SPI transfer

### Rasteriser (renderer.c: `fill_triangle_fb_range`)

- **Current (Step 2, default)**: Incremental integer edge functions
  - Edge function: `E(x,y) = A*x + B*y + C` with `A = ya-yb`, `B = xb-xa`, `C = xa*yb-xb*ya`
  - `int64_t` for overflow safety with off-screen coordinates
  - Per-pixel: 3 integer additions + 3 sign checks
  - Bounding box clamped to screen and y-range (split)
- **Reference (`CONFIG_RENDER_RASTER_REFERENCE=1`)**: Float barycentric
  - Per-pixel: 3 float multiply/subtract + sign checks
  - Same bounding-box visit semantics

### Greedy Meshing (greedy_meshing.c)

- **Algorithm**: Slice-based 2D greedy merge per face direction (6 directions)
- **World**: 64×32×64 voxels
- **Bounds**: Camera-centered cube, `RENDER_DIST=10` (Step 1 cap)
- **Output**: `GreedyQuad` array in PSRAM (max `MAX_GREEDY_QUADS = 8192`)
- **Sort**: `qsort` by squared distance from camera (center of quad)
- **Async**: Core 1 builds into write buffer while Core 0 renders from read buffer

## Display Pipeline

- **Controller**: ILI9341
- **Resolution**: 320×240 landscape (MADCTL = 0x28)
- **Format**: RGB565 (16 bits/pixel)
- **Interface**: SPI2 (VSPI), 40 MHz
- **DMA**: 2× 16-row bounce buffers in internal SRAM
- **Theoretical max FPS**: 32.55 @ 40 MHz (1,228,800 bits/frame ÷ 40 Mbps)
- **Frame delay**: 16 ms artificial (`vTaskDelay(pdMS_TO_TICKS(16))`)

## Timing Instrumentation (CONFIG_DEBUG_TIMING)

Enabled in `app_main.c` and `renderer.c` via `#define CONFIG_DEBUG_TIMING 1`.

Per-frame counters (microseconds):
- `clear_us` — Framebuffer + z-buffer clear
- `build_us` — Face/mesh generation (legacy: face list; greedy: 0, done async)
- `sort_us` — Face/quad sorting (legacy: qsort faces; greedy: 0, done async)
- `meshBuildUs` — Greedy mesh build time (async, Core 1)
- `rasterUs` — Rasterisation (Core 0 half + wait for Core 1)
- `waitGeomUs` — Core 0 wait for Core 1 (load imbalance)
- `dmaUs` — SPI flush call duration
- `frame_us` — Total frame time (clear + render + flush)
- `voxels` / `faces` / `dirtyChunks` — Counters

Logged every 60 frames via `ESP_LOGI("timing", ...)`.

## Known Correctness Risks

1. **Z-buffer allocated but unused** — If enabled, would need atomic updates or per-core z-buffers
2. **Greedy mesh double-buffer swap** — Atomic pointer swap in `renderer_build_greedy_mesh_async()`; verify no ABA
3. **Shared framebuffer rows** — Core 0 writes top half, Core 1 writes bottom half; boundary at `SCR_H/2` — verify no gap/overlap
4. **SPI DMA buffer reuse** — Double-buffered DMA ensures SPI finishes with buffer N before CPU reuses it
5. **Large projected coordinates** — Edge function uses `int64_t` to avoid overflow (Step 2 fix)
6. **Triangle winding** — Both CCW and CW handled by sign check `(>=0 all) || (<=0 all)`

## Open Questions for Investigation

- [ ] Measure actual internal SRAM free heap at runtime
- [ ] Verify Core 1 worker task stack size and PIE/FPU context
- [ ] Confirm SPI transaction queue depth and backpressure behaviour
- [ ] Profile `qsort` on PSRAM vs internal SRAM sorting key array
- [ ] Check if ILI9341 module exposes TE (tearing effect) signal