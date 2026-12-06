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

/* Focal length in pixels (bigger = narrower FOV = less edge stretch).
 * 128 gives ~103 deg horizontal / ~86 deg vertical on a 320x240 screen.
 * The old value of 64 gave a ~137 deg horizontal FOV, which is what made
 * turning look fisheye-y. */
#define FOV          128.0f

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

/* Draw a crosshair at the screen center (call after rendering the world). */
void renderer_draw_crosshair(void);

#endif /* _RENDERER_H_ */
