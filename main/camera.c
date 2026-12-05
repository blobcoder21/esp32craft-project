#include "camera.h"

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
    .velocityZ = 0.0f,
};

void camera_init(void)
{
    ESP_LOGI(TAG, "Camera init: pos=(%.2f, %.2f, %.2f) yaw=%.2f pitch=%.2f",
             cam.x, cam.y, cam.z, cam.yaw, cam.pitch);
}

void camera_update(void)
{
    float yawRad = cam.yaw * M_PI / 180.0f;
    float dx = cosf(yawRad) * cam.velocityX;
    float dz = sinf(yawRad) * cam.velocityX;
    float sideX = -sinf(yawRad) * cam.velocityZ;
    float sideZ = cosf(yawRad) * cam.velocityZ;

    cam.x += dx + sideX;
    cam.z += dz + sideZ;

    cam.velocityX *= 0.9f;
    cam.velocityZ *= 0.9f;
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
