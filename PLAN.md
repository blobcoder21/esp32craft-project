# ESPcraft — ESP32-S3 N16R8 + ILI9341 port (ESP-IDF)

> Status: **Port complete, builds clean.** `espcraft.ino` has been stripped of Arduino dependencies
> and transformed into ESP-IDF C code under `main/`. The Arduino `.ino` is preserved
> as reference outside `main/`. No destructive cleanup was performed.

---

## 1. What was done

| Item | File(s) | Status |
|------|---------|--------|
| ESP-IDF project scaffolding | `CMakeLists.txt`, `Kconfig.projbuild`, `sdkconfig.defaults`, `.gitignore` | Already existed, kept as-is |
| Display driver (ILI9341, SPI2) | `main/display.c`, `main/display.h` | Existed; added PSRAM framebuffer + z-buffer support |
| Touch driver (XPT2046, SPI3) | `main/touch.c`, `main/touch.h` | Existed, kept as-is |
| Config header | `main/config.h` | Existed, kept as-is |
| Camera (yaw/pitch, view transform) | `main/camera.c`, `main/camera.h` | **New** — ported from `espcraft.ino` `projectPoint()` + loop movement |
| Voxel world (chunk data, block defs, terrain gen) | `main/world.c`, `main/world.h` | **New** — ported from `espcraft.ino` |
| Renderer (pipeline: transform, clip, divide, cull, rasterize) | `main/renderer.c`, `main/renderer.h` | **New** — ported from `espcraft.ino` |
| Input (UART0 serial + GPIO stub) | `main/input.c`, `main/input.h` | **New** — ported from `espcraft.ino` `handleSerialInput()` + `handleGPIOInputStub()` |
| App entry point (game loop) | `main/app_main.c` | **Replaced** — was touch test, now voxel engine main loop |
| Build config | `main/CMakeLists.txt` | **Updated** — added all new SRCS + `esp_driver_uart` |

### Hardware configuration (from `Kconfig.projbuild` / `sdkconfig.defaults`)

| Signal | GPIO | Notes |
|--------|------|-------|
| MOSI / T_DIN | GPIO11 | Shared display + touch (display=SPI2, touch=SPI3) |
| SCLK / T_CLK | GPIO12 | Shared display + touch (display=SPI2, touch=SPI3) |
| MISO / T_DO | GPIO13 | Shared display + touch |
| Display CS | GPIO10 | SPI2 |
| Display DC | GPIO9 | SPI2 |
| Display RESET | GPIO8 | SPI2 |
| Backlight | — | Wired to 3.3V permanently. **No GPIO in code.** Verify 3.3V compatibility before powering. |
| Touch T_CS | GPIO17 | SPI3 |
| Touch T_CLK | GPIO18 | SPI3 |
| Touch T_DIN | GPIO16 | SPI3 |
| Touch T_DO | GPIO15 | SPI3 |
| Touch T_IRQ | GPIO14 | SPI3 |

- Display: ILI9341 on **SPI2_HOST**, 320×240 landscape, RGB565
- Touch: XPT2046 on **SPI3_HOST** (independent controller)
- Backlight: hardwired to 3.3V, no software control
- Framebuffer + z-buffer: PSRAM (`MALLOC_CAP_SPIRAM`), `uint16_t` z-buffer

---

## 2. Renderer pipeline (implemented in `main/renderer.c`)

| Stage | Implementation | Reference |
|-------|---------------|-----------|
| 1. World → view transform | `camera_view_transform()` | `espcraft.ino` `projectPoint()` lines 392-410 |
| 2. Near-plane clip | `project_to_screen()` rejects `vz < NEAR_CLIP` | line 413 |
| 3. Perspective divide | `scale = FOV / vz`, map to screen | lines 419-421 |
| 4. Culling | Backface (normal·view), frustum (off-screen), neighbor-occlusion (solid neighbor skip), z-buffer (`uint16_t`) | Neighbor cull: lines 610-623 |
| 5. Rasterisation | Barycentric triangle fill into PSRAM FB + black outline | `fillTriangleFB()` lines 437-455, outline lines 533-551 |

**Not yet implemented:** greedy meshing, LOD, full texture atlas (flat colors used instead).

---

## 3. What stays outside `main/` (source libraries, preserved)

| Path | Status |
|------|--------|
| `espcraft.ino` | **Preserved** — Arduino reference, not compiled |
| `espcraft.ino.txt` | **Preserved** |
| `3d_render/` | **Preserved** — legacy wireframe renderer |
| `generation_lut/` | **Preserved** — host LUT generator |
| `spritesheet.h` | **Preserved** — embedded RGB565 atlas |
| `spritesheet.bmp` | **Preserved** |
| `PLAN.md` | This file |
| `.gitignore` | Excludes `build/`, `sdkconfig`, binaries |

---

## 4. Remaining work

1. **PSRAM enablement** — `sdkconfig.defaults` now has the correct ESP-IDF 6.3 names:
   `CONFIG_SPIRAM=y`, `CONFIG_SPIRAM_MODE_OCT=y` (Octal for ESP32-S3), `CONFIG_SPIRAM_SPEED_80M=y`,
   and critically `CONFIG_SPIRAM_USE_CAPS_ALLOC=y`. The last one is required for
   `heap_caps_malloc(..., MALLOC_CAP_SPIRAM)` to actually allocate from PSRAM (without it,
   the call returns NULL even if PSRAM is enabled). Verify 80 MHz in `idf.py menuconfig`.
   PSRAM uses MSPI (SPI1) on S3, which won't conflict with display (SPI2) or touch (SPI3).
   Note: stale `sdkconfig` must be deleted before defaults take effect — `rm sdkconfig && idf.py reconfigure`.

2. **Texture atlas** — `spritesheet.h` data not yet wired into the renderer. `getFaceColor()` equivalent needs to be added to `world.c`/`renderer.c` using `SPRITESHEET_DATA`.

3. **Collision detection** — `checkVoxelCollision()` / `resolveCollision()` not yet ported.

4. **Greedy meshing** — merge coplanar faces before rasterizing (performance win).

5. **LUT generation** — CMake build-time host tool generating `lut.h` into the build directory (not committed). 512-entry size kept.

6. **Ninja build** — set `IDF_CMAKE_GENERATOR=Ninja` when running `idf.py`.

7. **GPIO verification** — Confirm pin assignments against your ESP32-S3 N16R8 board schematic before flashing.

---

## 5. Build commands

```sh
idf.py set-target esp32s3
idf.py menuconfig        # enable PSRAM, verify GPIO pins
export IDF_CMAKE_GENERATOR=Ninja
idf.py build
idf.py -p /dev/ttyUSB0 flash monitor
```
