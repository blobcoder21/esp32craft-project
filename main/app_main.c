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
#include "greedy_meshing.h"
#include "timing.h"
#include "simd_test.h"
#define CONFIG_DEBUG_TIMING 1


#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

/* Worker semaphores and y-range (defined in renderer.c) */
extern SemaphoreHandle_t s_worker_sem;
extern SemaphoreHandle_t s_worker_done_sem;
extern int s_worker_y_min;
extern int s_worker_y_max;

/* Enable timing instrumentation (for Step 0) */
#define INST_ENABLE_TIMING 1

static const char *TAG = "app_main";

/* Nominal frame delay (~60 FPS target, not guaranteed; actual FPS depends on
 * render cost and ESP-IDF scheduling). Yields to FreeRTOS so the task
 * watchdog is fed. Set to 0 to run as fast as possible (limited by SPI/render). */
#define FRAME_DELAY_MS 0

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

    /* Run SIMD instruction validation tests (once at startup) */
    simd_test_run_all();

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

        /* Toggle render mode (legacy <-> greedy) */
        if (input_mode_toggled()) {
            RenderMode cur = renderer_get_mode();
            RenderMode next = (cur == RENDER_MODE_LEGACY) ? RENDER_MODE_GREEDY : RENDER_MODE_LEGACY;
            renderer_set_mode(next);
            char msg[64];
            snprintf(msg, sizeof(msg), "Render mode: %s", next == RENDER_MODE_GREEDY ? "GREEDY" : "LEGACY");
            input_println(msg);
        }

        /* Toggle z-buffer depth testing */
        if (input_zbuffer_toggled()) {
            renderer_zbuffer_toggle();
            char msg[64];
            snprintf(msg, sizeof(msg), "Z-buffer: %s", renderer_zbuffer_enabled() ? "ON" : "OFF");
            input_println(msg);
        }

        TIMING_MARK(T_INPUT);

        /* Apply velocity-based movement (X/Y/Z) with collision. */
        float vx, vy, vz;
        input_apply_velocity(&vx, &vy, &vz);
        renderer_set_velocity(vx, vz);  /* Renderer only needs horizontal for raycasting */
        if (input_fly_toggled()) camera_toggle_fly();
        if (input_jump_triggered()) camera_jump();
        if (cam.flying) cam.velocityY = vy;   /* q/e only in free-fly; walking uses gravity */
        camera_update();
        TIMING_MARK(T_PHYSICS);

        /* Render a frame into the PSRAM framebuffer and flush to the display. */
        int64_t t_clear_start = esp_timer_get_time();
        renderer_clear();
        int64_t t_render_start = esp_timer_get_time();

        /* Step 3: Task queue work-stealing pipeline */
        renderer_build_draw_list();  /* Phase A: Build, sort & create tasks (core 0) */
        int64_t t_build_end = esp_timer_get_time();

        /* Split screen for load balancing: core 1 renders bottom half, core 0 renders top half */
        int half_h = g_lcd_height / 2;

        /* Core 0: recalculate painter order for the greedy read mesh using the
         * current camera position and sort far-to-near. Geometry is
         * camera-independent (rebuilt only when the world changes), but the
         * sort key depends on the camera, so it must be refreshed every frame.
         * This completes before Core 1 is signalled and before Core 0 renders,
         * so neither core ever reads a stale or unsorted mesh. Core 1 only
         * reads the read buffer and builds the write buffer concurrently. */
        if (renderer_get_mode() == RENDER_MODE_GREEDY) {
            greedy_mesh_resort_for_camera(&g_greedy_mesh, cam.x, cam.y, cam.z);
        }

        /* Signal worker (core 1) to process task queue for bottom half */
        s_worker_y_min = half_h;
        s_worker_y_max = g_lcd_height;

        xSemaphoreGive(s_worker_sem);

        /* Core 0 processes task queue for top half */
        render_task_process_queue(0, half_h);
        int64_t t_core0_end = esp_timer_get_time();

        /* Start async DMA flush - runs in parallel with Core 1's pipelined mesh build
         * (for next frame) and next frame's render. */
        int64_t t_flush_start = esp_timer_get_time();
        display_fb_flush();

        /* Wait for worker to complete bottom half (raster only - mesh build is pipelined). */
        xSemaphoreTake(s_worker_done_sem, portMAX_DELAY);
        int64_t t_wait_end = esp_timer_get_time();

        renderer_draw_crosshair();
        TIMING_MARK(T_RENDER);

        /* Core 0: swap mesh buffers - Core 1's async build (from previous frame) is done. */
        bool mesh_swapped = renderer_mesh_swap_if_ready();
        (void)mesh_swapped;

        /* DMA flush was started earlier; next frame's flush() will wait for completion. */
        int64_t t_flush_end = esp_timer_get_time();
        TIMING_MARK(T_FLUSH);

        /* Track DMA transfer duration (includes overlap with mesh build). */
        g_render_stats.dmaUs = t_flush_end - t_flush_start;

        /* Track Core 0 wait time for geometry (Core 1 raster only). */
        g_render_stats.waitGeomUs = t_wait_end - t_core0_end;

        /* Track dirty chunk count for stats. */
        g_render_stats.dirtyChunks = renderer_get_dirty_count();

        /* Track mesh build duration (Core 1 reports via build_time_us of the read mesh). */
        if (renderer_get_mode() == RENDER_MODE_GREEDY) {
            g_render_stats.meshBuildUs = g_greedy_mesh.build_time_us;
        } else {
            g_render_stats.meshBuildUs = 0;
        }

        (void)t_build_end;
        (void)t_core0_end;
        (void)t_wait_end;
#ifdef CONFIG_DEBUG_TIMING
        /* Two-core path doesn't go through renderer_render_draw_list_range(), so
         * fill the raster stat here (core 0 half + wait for core 1). */
        g_render_stats.rasterUs = t_wait_end - t_build_end;
#endif
        (void)t_clear_start;
        (void)t_render_start;
        (void)t_flush_start;
        (void)t_flush_end;

        /* Log timing every 60 frames (Step 0 instrumentation) */
#ifdef CONFIG_DEBUG_TIMING
        if ((s_tm.frames + 1) % 60 == 0) {
            int64_t clear_us = t_render_start - t_clear_start;
            int64_t render_us = t_flush_start - t_render_start;
            int64_t flush_us = t_flush_end - t_flush_start;
            int64_t total_us = t_flush_end - t_clear_start;
            int fps = (int)(1000000.0 / total_us);  /* approximate FPS */
            /* wait = how long core 0 sat idle after finishing its half (load imbalance) */
            ESP_LOGI("timing",
                     "[%d] clear %lldus, build+sort %lldus, core0 raster %lldus, wait-for-core1 %lldus, render total %lldus, flush call %lldus, frame %lldus (~%d FPS)",
                     s_tm.frames,
                     (long long)clear_us,
                     (long long)(t_build_end - t_render_start),
                     (long long)(t_core0_end - t_build_end),
                     (long long)(t_wait_end - t_core0_end),
                     (long long)render_us,
                     (long long)flush_us,
                     (long long)total_us,
                     fps);

            /* Greedy mesh stats */
            if (renderer_get_mode() == RENDER_MODE_GREEDY) {
                int quad_count = greedy_mesh_get_quad_count();
                ESP_LOGI("greedy_mesh",
                         "quads=%d, build_time=%lldus",
                         quad_count,
                         (long long)g_greedy_mesh.build_time_us);
            }
        }
#endif

        /* Frame delay. */
        vTaskDelay(pdMS_TO_TICKS(FRAME_DELAY_MS));
        TIMING_FRAME_END();
    }
}
