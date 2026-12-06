/*
 * ESPcraft - New voxel engine for ESP32-S3 / ESP32-S31
 * ESP-IDF native entry point (no Arduino dependencies).
 *
 * Wires together the native modules under main/:
 *   display.c   - ILI9341 driver on SPI2 + PSRAM-backed framebuffer
 *   input.c     - UART0 serial commands (w/a/s/d, b/p, q/e, r/f) + GPIO stubs
 *   camera.c    - yaw/pitch camera + view-space transform + movement
 *   world.c     - voxel chunk data, block defs, terrain generation
 *   renderer.c  - filled voxel face renderer (barycentric, PSRAM FB + z-buffer)
 */

#include "config.h"
#include "display.h"
#include "input.h"
#include "camera.h"
#include "world.h"
#include "renderer.h"
#include "timing.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "app_main";

/* Nominal frame delay (~60 FPS target, not guaranteed; actual FPS depends on
 * render cost and ESP-IDF scheduling). Yields to FreeRTOS so the task
 * watchdog is fed. */
#define FRAME_DELAY_MS 16

void app_main(void)
{
    ESP_LOGI(TAG, "ESPcraft: Initializing voxel engine for ESP32-S3...");

    /* --- Display (ILI9341 on SPI2) --- */
    display_init();

    /* Allocate the PSRAM-backed framebuffer + z-buffer. */
    if (!display_fb_alloc()) {
        ESP_LOGE(TAG, "FATAL: PSRAM framebuffer allocation failed!");
        while (1) {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }

    /* --- Input (UART0 serial commands + GPIO stubs) --- */
    input_init();

    /* --- Camera --- */
    camera_init();

    /* --- Voxel world (pre-baked terrain generation) --- */
    if (!world_generate()) {
        ESP_LOGE(TAG, "FATAL: world allocation failed!");
        while (1) {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }
    world_get_spawn(&cam.x, &cam.y, &cam.z);

    /* --- Renderer --- */
    renderer_init();

    ESP_LOGI(TAG, "Engine ready. Display: %ux%u landscape, PSRAM framebuffer allocated.",
             g_lcd_width, g_lcd_height);

    /* --- Main loop --- */
    while (1) {
        TIMING_FRAME_BEGIN();

        /* Poll input (serial + GPIO stubs). */
        input_poll();

        /* Apply look deltas (yaw/pitch) from input. */
        input_look(&cam.yaw, &cam.pitch);

        /* Handle block interaction. */
        if (input_break_triggered()) {
            renderer_break_block();
            input_println("Block broken.");
        }
        if (input_place_triggered()) {
            renderer_place_block();
            input_println("Block placed.");
        }

        TIMING_MARK(T_INPUT);

        /* Apply velocity-based movement (X/Y/Z) with collision. */
        float vx, vy, vz;
        input_apply_velocity(&vx, &vy, &vz);
        renderer_set_velocity(vx, vz);  /* Renderer only needs horizontal for raycasting */
        cam.velocityY = vy;             /* Apply vertical velocity to camera */
        camera_update();
        TIMING_MARK(T_PHYSICS);

        /* Render a frame into the PSRAM framebuffer and flush to the display. */
        renderer_clear();
        renderer_render_world();
        renderer_draw_crosshair();
        TIMING_MARK(T_RENDER);
        display_fb_flush();
        TIMING_MARK(T_FLUSH);

        /* Frame delay. */
        vTaskDelay(pdMS_TO_TICKS(FRAME_DELAY_MS));
        TIMING_FRAME_END();
    }
}
