#include "camera.h"
#include "world.h"

#include "esp_log.h"
#include "math.h"

#include <string.h>

static const char *TAG = "camera";

struct Camera cam = {
    .x = 4.0f,
    .y = 6.0f,
    .z = 4.0f,
    .yaw = 45.0f,
    .pitch = -20.0f,
    .velocityX = 0.0f,
    .velocityY = 0.0f,
    .velocityZ = 0.0f,
    .halfWidth = 0.25f,
    .halfHeight = 0.25f,
    .halfDepth = 0.25f,
    .onGround = false,
};

void camera_init(void)
{
    ESP_LOGI(TAG, "Camera init: pos=(%.2f, %.2f, %.2f) yaw=%.2f pitch=%.2f",
             cam.x, cam.y, cam.z, cam.yaw, cam.pitch);
}

/* Check if any part of the camera's collision box at (x,y,z) intersects a solid block.
 * Returns true if collision detected. */
bool camera_check_collision(float x, float y, float z)
{
    float minX = x - cam.halfWidth;
    float maxX = x + cam.halfWidth;
    float minY = y - cam.halfHeight;
    float maxY = y + cam.halfHeight;
    float minZ = z - cam.halfDepth;
    float maxZ = z + cam.halfDepth;

    int ixMin = (int)floorf(minX);
    int ixMax = (int)floorf(maxX);
    int iyMin = (int)floorf(minY);
    int iyMax = (int)floorf(maxY);
    int izMin = (int)floorf(minZ);
    int izMax = (int)floorf(maxZ);

    for (int ix = ixMin; ix <= ixMax; ix++) {
        for (int iy = iyMin; iy <= iyMax; iy++) {
            for (int iz = izMin; iz <= izMax; iz++) {
                if (is_voxel_solid(ix, iy, iz)) {
                    return true;
                }
            }
        }
    }
    return false;
}

/* Find the highest solid block below the camera at (x,z) within the collision box width/depth.
 * Returns the Y coordinate of the top of that block, or -1 if none found. */
static float camera_find_ground(float x, float z)
{
    float minX = x - cam.halfWidth;
    float maxX = x + cam.halfWidth;
    float minZ = z - cam.halfDepth;
    float maxZ = z + cam.halfDepth;

    int ixMin = (int)floorf(minX);
    int ixMax = (int)floorf(maxX);
    int izMin = (int)floorf(minZ);
    int izMax = (int)floorf(maxZ);

    float highestTop = -1.0f;

    for (int ix = ixMin; ix <= ixMax; ix++) {
        for (int iz = izMin; iz <= izMax; iz++) {
            for (int iy = 0; iy < CHUNK_SIZE; iy++) {
                if (is_voxel_solid(ix, iy, iz)) {
                    float top = (float)iy + 1.0f;  // Top face of block
                    if (top > highestTop) {
                        highestTop = top;
                    }
                }
            }
        }
    }
    return highestTop;
}

void camera_update(void)
{
    float yawRad = cam.yaw * M_PI / 180.0f;
    float dx = cosf(yawRad) * cam.velocityX;
    float dz = sinf(yawRad) * cam.velocityX;
    float sideX = sinf(yawRad) * cam.velocityZ;
    float sideZ = -cosf(yawRad) * cam.velocityZ;

    float newX = cam.x + dx + sideX;
    float newZ = cam.z + dz + sideZ;

    /* Horizontal collision: try X then Z separately so sliding works */
    if (!camera_check_collision(newX, cam.y, cam.z)) {
        cam.x = newX;
    } else {
        /* Try just X movement */
        if (!camera_check_collision(cam.x + dx, cam.y, cam.z)) {
            cam.x += dx;
        } else if (!camera_check_collision(cam.x + sideX, cam.y, cam.z)) {
            cam.x += sideX;
        }
    }

    if (!camera_check_collision(cam.x, cam.y, newZ)) {
        cam.z = newZ;
    } else {
        /* Try just Z movement */
        if (!camera_check_collision(cam.x, cam.y, cam.z + dz)) {
            cam.z += dz;
        } else if (!camera_check_collision(cam.x, cam.y, cam.z + sideZ)) {
            cam.z += sideZ;
        }
    }

    /* Vertical movement (Q/E) - direct Y velocity with collision */
    float newY = cam.y + cam.velocityY;
    if (!camera_check_collision(cam.x, newY, cam.z)) {
        cam.y = newY;
    }
    /* If collision, vertical velocity is stopped (no sliding up/down) */

    /* Vertical: resolve to ground (only if not moving up manually) */
    if (cam.velocityY <= 0.0f) {
        camera_resolve_ground();
    } else {
        cam.onGround = false;
    }

    /* Apply velocity damping */
    cam.velocityX *= 0.9f;
    cam.velocityY *= 0.9f;
    cam.velocityZ *= 0.9f;
}

/* Snap camera to sit on top of the highest solid block beneath it. */
void camera_resolve_ground(void)
{
    float groundY = camera_find_ground(cam.x, cam.z);
    float cameraBottom = cam.y - cam.halfHeight;

    if (groundY >= 0.0f && cameraBottom <= groundY + 0.05f) {
        /* On or very close to ground - snap to it */
        cam.y = groundY + cam.halfHeight;
        cam.onGround = true;
    } else {
        cam.onGround = false;
    }
}

bool camera_view_transform(float px, float py, float pz,
                           float *vx, float *vy, float *vz)
{
    /* Translate to camera space */
    float dx = px - cam.x;
    float dy = py - cam.y;
    float dz = pz - cam.z;

    /* Rotate around Y axis (yaw) */
    float yawRad = cam.yaw * M_PI / 180.0f;
    float cosYaw = cosf(yawRad);
    float sinYaw = sinf(yawRad);

    float xRot = -dx * sinYaw + dz * cosYaw;   /* right */
    float zRot =  dx * cosYaw + dz * sinYaw;   /* forward */
   
    /* Rotate around X axis (pitch) */
    float pitchRad = cam.pitch * M_PI / 180.0f;

    float cosPitch = cosf(pitchRad);
    float sinPitch = sinf(pitchRad);

    float yRot = dy * cosPitch - zRot * sinPitch;
    float zFinal = dy * sinPitch + zRot * cosPitch;

    *vx = xRot;
    *vy = yRot;
    *vz = zFinal;

    return zFinal > 0.0f;
}

void camera_get_direction(float *dx, float *dy, float *dz)
{
    float yawRad = cam.yaw * M_PI / 180.0f;
    float pitchRad = cam.pitch * M_PI / 180.0f;

    *dx = cosf(pitchRad) * cosf(yawRad);
    *dy = sinf(pitchRad);
    *dz = cosf(pitchRad) * sinf(yawRad);
}