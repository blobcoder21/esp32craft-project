#ifndef _CAMERA_H_
#define _CAMERA_H_

#include <stdint.h>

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
    float halfHeight;       /* Half-height of collision box (0.5 = 1 block tall) */
    float halfDepth;        /* Half-depth of collision box (0.5 = 1 block deep) */
    bool onGround;          /* Whether camera is on ground (for jumping) */
};

extern struct Camera cam;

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
