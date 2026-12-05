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
    float x, y, z;          /* World position */
    float yaw;              /* Horizontal rotation in degrees */
    float pitch;            /* Vertical rotation in degrees */
    float velocityX, velocityZ;
};

extern struct Camera cam;

/* Initialize camera to default position and angles. */
void camera_init(void);

/* Apply velocity-based movement (call once per frame). */
void camera_update(void);

/* Transform a world-space point into view space.
 * Returns true if the point is in front of the camera (z > 0). */
bool camera_view_transform(float px, float py, float pz,
                           float *vx, float *vy, float *vz);

/* Get the forward view direction vector (for raycasting / block interaction). */
void camera_get_direction(float *dx, float *dy, float *dz);

#endif /* _CAMERA_H_ */
