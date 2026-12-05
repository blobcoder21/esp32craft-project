#ifndef _RENDERER_H_
#define _RENDERER_H_

#include <stdint.h>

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

#define FOV          64.0f
#define NEAR_CLIP    0.25f

/* Initialize the renderer (clear framebuffer, etc.). */
void renderer_init(void);

/* Clear the PSRAM framebuffer and z-buffer. */
void renderer_clear(void);

/* Render the entire voxel world (all visible faces). */
void renderer_render_world(void);

/* Set camera movement velocity (called by input). */
void renderer_set_velocity(float vx, float vz);

/* Break the block under the crosshair / in front of camera. */
void renderer_break_block(void);

/* Place a block in front of the camera. */
void renderer_place_block(void);

#endif /* _RENDERER_H_ */
