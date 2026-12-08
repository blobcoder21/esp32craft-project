#ifndef _RENDERER_H_
#define _RENDERER_H_

#include <stdint.h>

#include "greedy_meshing.h"

/*
 * Voxel renderer.
 *
 * Pipeline (per frame):
 *   1. World -> view transform   (camera.c)
 *   2. Near-plane clip           (reject z < NEAR_CLIP)
 *   3. Perspective divide        (scale = FOV / z, project to screen)
 *   4. Culling                   (backface, frustum, greedy meshing, z-buffer)
 *   5. Rasterisation             (fill triangles into PSRAM framebuffer)
 *
 * Ported from espcraft.ino (projectPoint, fillTriangleFB, drawVoxelFaceFilled,
 * renderVoxelWorld).
 */

/* Focal length in pixels (bigger = narrower FOV = less edge stretch).
 * 128 gives ~103 deg horizontal / ~86 deg vertical on a 320x240 screen.
 * The old value of 64 gave a ~137 deg horizontal FOV, which is what made
 * turning look fisheye-y. */
#define FOV          128.0f

/* Rendering mode selection */
typedef enum {
    RENDER_MODE_LEGACY = 0,      /* Per-voxel face generation (original) */
    RENDER_MODE_GREEDY = 1,      /* Greedy meshing (merged quads) */
} RenderMode;

/* Get/set current render mode */
RenderMode renderer_get_mode(void);
void renderer_set_mode(RenderMode mode);

/* Z-buffer depth testing control (toggled via 'z' keybind). */
void renderer_zbuffer_toggle(void);
bool renderer_zbuffer_enabled(void);

/* Initialize the renderer (clear framebuffer, etc.). */
void renderer_init(void);

/* Clear the PSRAM framebuffer and z-buffer. */
void renderer_clear(void);

/* Phase A: Build and sort the draw list (done on core 0). */
void renderer_build_draw_list(void);

/* Phase B: Render a specific y-range of the screen (painter's algorithm).
 * y_min inclusive, y_max exclusive. Used for two-core rasterisation. */
void renderer_render_draw_list_range(int y_min, int y_max);

/* Render the entire voxel world (all visible faces) - legacy single-core path. */
void renderer_render_world(void);

/* Set camera movement velocity (called by input). */
void renderer_set_velocity(float vx, float vz);

/* Break the block under the crosshair / in front of camera. */
void renderer_break_block(void);

/* Place a block in front of the camera. */
void renderer_place_block(void);

/* Draw a crosshair at the screen center (call after rendering the world). */
void renderer_draw_crosshair(void);

/* Worker task for core 1 (Step 2). */
void renderer_worker_task(void *arg);

/* Step 3: Task queue API for work-stealing rendering */
typedef struct {
    int vx, vy, vz;      /* Voxel position */
    uint8_t block_type;  /* Block type for color lookup */
    int face;            /* Face index 0-5 */
    float dist_sq;       /* Distance squared for painter's order */
} RenderTask;

/* Initialize the task queue (call from renderer_init) */
void render_task_queue_init(void);

/* Push a batch of tasks to the queue (core 0 only, after build_draw_list) */
void render_task_queue_push_batch(const RenderTask *tasks, int count);

/* Process tasks from queue (used by both cores in Step 3) */
void render_task_process_queue(int y_min, int y_max);

/* Invalidate greedy mesh (call after block placement/destruction) */
void renderer_invalidate_greedy_mesh(void);

/* Check if greedy mesh is valid */
bool renderer_greedy_mesh_valid(void);

/* -------------------------------------------------------------------------- */
/* Async greedy meshing (Step 4: Core 1 mesh generation)                      */
/* -------------------------------------------------------------------------- */

/* Build greedy mesh asynchronously on Core 1.
 * Called by renderer_worker_task after rendering its screen half.
 * Builds into the back buffer while Core 0 renders from the front buffer. */
void renderer_mesh_build_async(void);

/* Swap mesh buffers if Core 1 has finished building.
 * Called by Core 0 after DMA flush (non-blocking). */
bool renderer_mesh_swap_if_ready(void);

/* Get the mesh buffer currently being read for rendering. */
GreedyMesh *renderer_get_read_mesh(void);

/* Get the mesh buffer currently being written by Core 1. */
GreedyMesh *renderer_get_write_mesh(void);

/* Get number of mesh rebuilds (dirty frames). */
int renderer_get_dirty_count(void);

/* Check if greedy mesh needs rebuild (dirty flag). */
bool renderer_greedy_mesh_is_dirty(void);

#endif /* _RENDERER_H_ */
