#include "camera.h"
#include "world.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "math.h"

#include <string.h>

static const char *TAG = "camera";

/* Upper box bounds are shrunk by this so a box exactly flush with a block
 * face doesn't count as overlapping the next cell. */
#define COLLIDE_EPS 0.001f
/* How far below the feet a block top may be and still count as ground. */
#define GROUND_SNAP 0.05f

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
    .halfDepth = 0.25f,
    .onGround = false,
    .flying = false,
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
    float minX = x - cam.halfWidth + COLLIDE_EPS;
    float maxX = x + cam.halfWidth - COLLIDE_EPS;
    float minY = y - PLAYER_EYE_BELOW + COLLIDE_EPS;
    float maxY = y + PLAYER_HEAD_ABOVE - COLLIDE_EPS;
    float minZ = z - cam.halfDepth + COLLIDE_EPS;
    float maxZ = z + cam.halfDepth - COLLIDE_EPS;

    int ixMin = (int)floorf(minX + 0.5f);
    int ixMax = (int)floorf(maxX + 0.5f);
    int iyMin = (int)floorf(minY + 0.5f);
    int iyMax = (int)floorf(maxY + 0.5f);
    int izMin = (int)floorf(minZ + 0.5f);
    int izMax = (int)floorf(maxZ + 0.5f);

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

/* True if the block cell (ix,iy,iz) overlaps the camera's collision box.
 * Blocks are centred on integer coordinates and span +/-0.5. A tiny epsilon
 * shrinks the block so a block placed exactly flush with the box edge does
 * not count as overlapping. Used to refuse placing a block in the camera. */
bool camera_block_intersects_box(int ix, int iy, int iz)
{
    const float e = 0.001f;
    float bx0 = (float)ix - 0.5f + e, bx1 = (float)ix + 0.5f - e;
    float by0 = (float)iy - 0.5f + e, by1 = (float)iy + 0.5f - e;
    float bz0 = (float)iz - 0.5f + e, bz1 = (float)iz + 0.5f - e;

    return (cam.x + cam.halfWidth  > bx0) && (cam.x - cam.halfWidth  < bx1) &&
           (cam.y + PLAYER_HEAD_ABOVE > by0) && (cam.y - PLAYER_EYE_BELOW < by1) &&
           (cam.z + cam.halfDepth  > bz0) && (cam.z - cam.halfDepth  < bz1);
}

/* Find the highest solid block below the camera at (x,z) within the collision box width/depth.
 * Returns the Y coordinate of the top of that block, or -1 if none found. */
static float camera_find_ground(float x, float z, float feetY)
{
    float minX = x - cam.halfWidth + COLLIDE_EPS;
    float maxX = x + cam.halfWidth - COLLIDE_EPS;
    float minZ = z - cam.halfDepth + COLLIDE_EPS;
    float maxZ = z + cam.halfDepth - COLLIDE_EPS;

    int ixMin = (int)floorf(minX + 0.5f);
    int ixMax = (int)floorf(maxX + 0.5f);
    int izMin = (int)floorf(minZ + 0.5f);
    int izMax = (int)floorf(maxZ + 0.5f);

    float highestTop = -1.0f;

    for (int ix = ixMin; ix <= ixMax; ix++) {
        for (int iz = izMin; iz <= izMax; iz++) {
            for (int iy = 0; iy < WORLD_Y; iy++) {
                if (!is_voxel_solid(ix, iy, iz)) continue;
                float top = (float)iy + 0.5f;
                /* Ignore anything above the feet (ceilings, tree canopy). */
                if (top > feetY + GROUND_SNAP) continue;
                if (top > highestTop) highestTop = top;
            }
        }
    }
    return highestTop;
}

/* If the box is embedded in solid blocks (spawn inside a tree, a block placed
 * on the camera), push it out along whichever axis needs the least movement.
 * Without this every move is rejected and the camera is stuck for good. */
static void camera_depenetrate(void)
{
    if (!camera_check_collision(cam.x, cam.y, cam.z)) return;

    static const float dirs[6][3] = {
        {0, 1, 0}, {1, 0, 0}, {-1, 0, 0}, {0, 0, 1}, {0, 0, -1}, {0, -1, 0}
    };
    const float step = 0.05f;
    const int maxSteps = (int)(2.0f / step);

    for (int n = 1; n <= maxSteps; n++) {
        for (int d = 0; d < 6; d++) {
            float nx = cam.x + dirs[d][0] * step * n;
            float ny = cam.y + dirs[d][1] * step * n;
            float nz = cam.z + dirs[d][2] * step * n;
            if (!camera_check_collision(nx, ny, nz)) {
                cam.x = nx; cam.y = ny; cam.z = nz;
                return;
            }
        }
    }
}

/* Seconds since the previous camera_update(), clamped so a hitch (or the first
 * frame) can't produce a huge physics step. */
static float camera_frame_dt(void)
{
    static int64_t last_us = 0;
    int64_t now = esp_timer_get_time();
    float dt = (last_us == 0) ? (1.0f / 60.0f) : (float)(now - last_us) * 1e-6f;
    last_us = now;
    if (dt < 0.001f) dt = 0.001f;
    if (dt > 0.05f)  dt = 0.05f;
    return dt;
}

void camera_jump(void)
{
    if (!cam.flying && cam.onGround) {
        cam.velocityY = JUMP_SPEED;
        cam.onGround = false;
    }
}

void camera_toggle_fly(void)
{
    cam.flying = !cam.flying;
    cam.velocityY = 0.0f;
    ESP_LOGI(TAG, "Fly mode %s", cam.flying ? "on" : "off");
}

void camera_update(void)
{
    camera_depenetrate();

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

    if (cam.flying) {
        /* Free-fly: velocityY is a per-frame displacement set by q/e. */
        float newY = cam.y + cam.velocityY;
        if (!camera_check_collision(cam.x, newY, cam.z)) {
            cam.y = newY;
        } else {
            float lo = cam.y, hi = newY;
            for (int i = 0; i < 8; i++) {
                float mid = 0.5f * (lo + hi);
                if (camera_check_collision(cam.x, mid, cam.z)) hi = mid; else lo = mid;
            }
            cam.y = lo;
            cam.velocityY = 0.0f;
        }
        if (cam.velocityY <= 0.0f) {
            camera_resolve_ground();
        } else {
            cam.onGround = false;
        }
        cam.velocityY *= 0.9f;
    } else {
        /* Walking: velocityY is in blocks/second, integrated with real frame time
         * so the jump feels the same at any frame rate. */
        float dt = camera_frame_dt();
        cam.velocityY -= GRAVITY * dt;
        if (cam.velocityY < -TERMINAL_VELOCITY) cam.velocityY = -TERMINAL_VELOCITY;

        /* Move in steps of at most 0.4 blocks so a fast fall can't tunnel through a floor. */
        float dy = cam.velocityY * dt;
        int steps = (int)ceilf(fabsf(dy) / 0.4f);
        if (steps < 1) steps = 1;
        float sy = dy / (float)steps;
        for (int i = 0; i < steps; i++) {
            float ny = cam.y + sy;
            if (!camera_check_collision(cam.x, ny, cam.z)) {
                cam.y = ny;
            } else {
                /* Hit floor or ceiling: bisect to the surface, stop vertical motion. */
                float lo = cam.y, hi = ny;
                for (int k = 0; k < 8; k++) {
                    float mid = 0.5f * (lo + hi);
                    if (camera_check_collision(cam.x, mid, cam.z)) hi = mid; else lo = mid;
                }
                cam.y = lo;
                cam.velocityY = 0.0f;
                break;
            }
        }
        cam.onGround = (cam.velocityY <= 0.0f) &&
                       camera_check_collision(cam.x, cam.y - GROUND_SNAP, cam.z);
    }

    /* Keep the camera inside the world (blocks span -0.5 .. SIZE-0.5). */
    {
        float lox = -0.5f + cam.halfWidth, hix = (float)WORLD_X - 0.5f - cam.halfWidth;
        float loz = -0.5f + cam.halfDepth, hiz = (float)WORLD_Z - 0.5f - cam.halfDepth;
        if (cam.x < lox) cam.x = lox;
        if (cam.x > hix) cam.x = hix;
        if (cam.z < loz) cam.z = loz;
        if (cam.z > hiz) cam.z = hiz;
        if (cam.y < -0.5f + PLAYER_EYE_BELOW) cam.y = -0.5f + PLAYER_EYE_BELOW;
        if (cam.y > (float)WORLD_Y + 8.0f)  cam.y = (float)WORLD_Y + 8.0f;
    }

    /* Apply velocity damping */
    cam.velocityX *= 0.9f;
    cam.velocityZ *= 0.9f;
}

/* Snap camera to sit on top of the highest solid block beneath it. */
void camera_resolve_ground(void)
{
    float cameraBottom = cam.y - PLAYER_EYE_BELOW;
    float groundY = camera_find_ground(cam.x, cam.z, cameraBottom);

    if (groundY >= 0.0f && cameraBottom <= groundY + GROUND_SNAP) {
        /* On or very close to ground - snap to it */
        cam.y = groundY + PLAYER_EYE_BELOW;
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