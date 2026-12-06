#ifndef _CAMERA_H_
#define _CAMERA_H_

#include <stdint.h>
#include <stdbool.h>

/*
 * Camera system for the voxel engine.
 *
 * Yaw/pitch rotation, view-space transform, and movement.
 * Ported from espcraft.ino (projectPoint + camera state + loop movement).
 */

struct Camera {
    float x, y, z;          /* World position (center of collision box) */
    float yaw;              /* Horizontal rotation in degrees */
    float pitch;            /* Vertical rotation in degrees */
    float velocityX, velocityY, velocityZ;
    float halfWidth;        /* Half-width of collision box (0.5 = 1 block wide) */
    float halfDepth;        /* Half-depth of collision box (0.5 = 1 block deep) */
    bool onGround;          /* Standing on a solid block (valid after camera_update) */
    bool flying;            /* Free-fly mode: no gravity, velocityY is per-frame (q/e) */
};

/* Player is 2 blocks tall. cam.y is the EYE position; the collision box runs
 * from PLAYER_EYE_BELOW under the eye (feet) to PLAYER_HEAD_ABOVE over it. */
#define PLAYER_EYE_BELOW   1.8f
#define PLAYER_HEAD_ABOVE  0.2f

/* Walking physics (blocks, seconds). Jump apex = v^2 / 2g = ~1.27 blocks,
 * enough to climb one block but not two. */
#define GRAVITY            32.0f
#define JUMP_SPEED         9.0f
#define TERMINAL_VELOCITY  30.0f

extern struct Camera cam;

/* Jump if standing on the ground (no-op in the air or while flying). */
void camera_jump(void);

/* Toggle free-fly mode. */
void camera_toggle_fly(void);

/* Initialize camera to default position and angles. */
void camera_init(void);

/* Apply velocity-based movement with collision detection (call once per frame). */
void camera_update(void);

/* Transform a world-space point into view space.
 * Returns true if the point is in front of the camera (z > 0). */
bool camera_view_transform(float px, float py, float pz,
                           float *vx, float *vy, float *vz);

/* Get the forward view direction vector (for raycasting / block interaction). */
void camera_get_direction(float *dx, float *dy, float *dz);

/* Check if camera's collision box at given position would intersect solid blocks. */
bool camera_check_collision(float x, float y, float z);

/* Check if the block cell (ix,iy,iz) overlaps the camera's collision box.
 * Used to refuse placing a block inside the camera. */
bool camera_block_intersects_box(int ix, int iy, int iz);

/* Resolve vertical position to sit on top of highest solid block below. */
void camera_resolve_ground(void);

#endif /* _CAMERA_H_ */
