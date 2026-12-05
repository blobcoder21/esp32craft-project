#include "renderer.h"
#include "camera.h"
#include "world.h"
#include "display.h"

#include "esp_log.h"
#include "math.h"

#include <stdlib.h>
#include <string.h>

static const char *TAG = "renderer";

/* Screen dimensions (from display driver) */
#define SCR_W  ((int)g_lcd_width)
#define SCR_H  ((int)g_lcd_height)

/* Maximum view distance for z-buffer scaling */
#define ZBUF_MAX_DIST  100.0f

/* Framebuffer and z-buffer pointers (PSRAM) */
static uint16_t *s_fb = NULL;
static uint16_t *s_zbuf = NULL;

/* -------------------------------------------------------------------------- */
/* Framebuffer pixel access                                                   */
/* -------------------------------------------------------------------------- */

static inline void fb_put_pixel(int x, int y, uint16_t color)
{
    if (x < 0 || x >= SCR_W || y < 0 || y >= SCR_H) {
        return;
    }
    s_fb[(size_t)y * (size_t)SCR_W + (size_t)x] = color;
}

/* -------------------------------------------------------------------------- */
/* Triangle rasterisation (barycentric, writing directly to PSRAM FB)         */
/* -------------------------------------------------------------------------- */

static void fill_triangle_fb(int x0, int y0, int x1, int y1, int x2, int y2,
                             uint16_t color)
{
    int minX = x0 < x1 ? (x0 < x2 ? x0 : x2) : (x1 < x2 ? x1 : x2);
    int maxX = x0 > x1 ? (x0 > x2 ? x0 : x2) : (x1 > x2 ? x1 : x2);
    int minY = y0 < y1 ? (y0 < y2 ? y0 : y2) : (y1 < y2 ? y1 : y2);
    int maxY = y0 > y1 ? (y0 > y2 ? y0 : y2) : (y1 > y2 ? y1 : y2);

    /* Clamp to screen */
    if (minX < 0) minX = 0;
    if (maxX >= SCR_W) maxX = SCR_W - 1;
    if (minY < 0) minY = 0;
    if (maxY >= SCR_H) maxY = SCR_H - 1;

    for (int y = minY; y <= maxY; y++) {
        for (int x = minX; x <= maxX; x++) {
            float w0 = (float)((x1 - x0) * (y - y0) - (y1 - y0) * (x - x0));
            float w1 = (float)((x2 - x1) * (y - y1) - (y2 - y1) * (x - x1));
            float w2 = (float)((x0 - x2) * (y - y2) - (y0 - y2) * (x - x2));
            bool inside = (w0 >= 0 && w1 >= 0 && w2 >= 0) ||
                          (w0 <= 0 && w1 <= 0 && w2 <= 0);
            if (!inside) {
                continue;
            }

            /* Z-buffer test: use the average depth of the triangle (approximate).
             * For a proper per-pixel z-buffer we'd interpolate depth, but for
             * voxel faces at roughly constant depth this is close enough. */
            size_t idx = (size_t)y * (size_t)SCR_W + (size_t)x;
            uint16_t depth = (uint16_t)(NEAR_CLIP * 65535.0f / ZBUF_MAX_DIST);
            if (depth < s_zbuf[idx]) {
                s_zbuf[idx] = depth;
                s_fb[idx] = color;
            }
        }
    }
}

/* -------------------------------------------------------------------------- */
/* Edge outline (black)                                                       */
/* -------------------------------------------------------------------------- */

static void draw_outline(int x0, int y0, int x1, int y1)
{
    if (abs(x1 - x0) > abs(y1 - y0)) {
        if (x0 > x1) { int t = x0; x0 = x1; x1 = t; int ty = y0; y0 = y1; y1 = ty; }
        for (int x = x0; x <= x1; x++) {
            float t = (x1 == x0) ? 0.0f : (float)(x - x0) / (float)(x1 - x0);
            int y = (int)(y0 + t * (float)(y1 - y0));
            fb_put_pixel(x, y, 0x0000);
        }
    } else {
        if (y0 > y1) { int t = y0; y0 = y1; y1 = t; int tx = x0; x0 = x1; x1 = tx; }
        for (int y = y0; y <= y1; y++) {
            float t = (y1 == y0) ? 0.0f : (float)(y - y0) / (float)(y1 - y0);
            int x = (int)(x0 + t * (float)(x1 - x0));
            fb_put_pixel(x, y, 0x0000);
        }
    }
}

/* -------------------------------------------------------------------------- */
/* Project a view-space point to screen coords.                               */
/* Returns true if the point projects within the screen (after near clip).   */
/* -------------------------------------------------------------------------- */

static bool project_to_screen(float vx, float vy, float vz,
                              int *sx, int *sy)
{
    /* Near-plane clip */
    if (vz < NEAR_CLIP) {
        return false;
    }

    float scale = FOV / vz;
    *sx = (int)(SCR_W / 2 + vx * scale);
    *sy = (int)(SCR_H / 2 - vy * scale); /* Y up in world, screen down */
    return true;
}

/* -------------------------------------------------------------------------- */
/* Frustum culling (6 planes: near, far, left, right, bottom, top)           */
/* -------------------------------------------------------------------------- */

#define FAR_CLIP  100.0f

/* Returns true if the face is completely outside the viewing frustum.
 * A face is culled when ALL 4 vertices lie outside the same frustum plane. */
static bool frustum_cull(const float viewV[4][3])
{
    /* From projection: scale = FOV / z; sx = SCR_W/2 + x * scale.
     * On screen: 0 <= sx < SCR_W  =>  |x| < z * SCR_W / (2 * FOV).
     * Same for y with SCR_H. */
    float hx = (float)SCR_W / (2.0f * FOV);
    float hy = (float)SCR_H / (2.0f * FOV);

    /* Near plane: all vertices behind near clip */
    int n_out = 0;
    for (int i = 0; i < 4; i++) {
        if (viewV[i][2] < NEAR_CLIP) n_out++;
    }
    if (n_out == 4) return true;

    /* Far plane: all vertices beyond far clip */
    int f_out = 0;
    for (int i = 0; i < 4; i++) {
        if (viewV[i][2] > FAR_CLIP) f_out++;
    }
    if (f_out == 4) return true;

    /* Left plane: all vertices to the left of frustum */
    int l_out = 0;
    for (int i = 0; i < 4; i++) {
        if (viewV[i][0] < -viewV[i][2] * hx) l_out++;
    }
    if (l_out == 4) return true;

    /* Right plane: all vertices to the right of frustum */
    int r_out = 0;
    for (int i = 0; i < 4; i++) {
        if (viewV[i][0] > viewV[i][2] * hx) r_out++;
    }
    if (r_out == 4) return true;

    /* Bottom plane: all vertices below frustum */
    int b_out = 0;
    for (int i = 0; i < 4; i++) {
        if (viewV[i][1] < -viewV[i][2] * hy) b_out++;
    }
    if (b_out == 4) return true;

    /* Top plane: all vertices above frustum */
    int t_out = 0;
    for (int i = 0; i < 4; i++) {
        if (viewV[i][1] > viewV[i][2] * hy) t_out++;
    }
    if (t_out == 4) return true;

    return false;
}

/* -------------------------------------------------------------------------- */
/* Backface culling                                                           */
/* -------------------------------------------------------------------------- */

/* Compute the face normal from two edges in view space and test against the
 * view direction. Camera looks down +z; normal pointing +z faces away.
 * Returns true if the face should be culled (back-facing). */
static bool backface_cull(const float v0[3], const float v1[3], const float v2[3])
{
    /* Edge vectors */
    float e1x = v1[0] - v0[0];
    float e1y = v1[1] - v0[1];
    float e1z = v1[2] - v0[2];
    float e2x = v2[0] - v0[0];
    float e2y = v2[1] - v0[1];
    float e2z = v2[2] - v0[2];

    /* Normal = e1 x e2 (only z component needed for backface test) */
    float nz = e1x * e2y - e1y * e2x;

    /* Normal pointing +z faces away from camera (camera looks down +z). */
    return nz > 0.0f;
}

/* -------------------------------------------------------------------------- */
/* Draw a single voxel face                                                   */
/* -------------------------------------------------------------------------- */

static void draw_voxel_face(int cx, int cy, int cz, int faceIdx)
{
    const struct BlockDef *def = get_block_def(chunkData[cx][cy][cz]);
    uint16_t baseColor = def->flatColor;

    /* Face shading: top lighter, bottom darker, sides medium */
    float shadeFactor = 1.0f;
    if (faceIdx == 2) shadeFactor = 1.15f;   /* Top */
    else if (faceIdx == 3) shadeFactor = 0.65f; /* Bottom */
    else shadeFactor = 0.85f;                 /* Sides */

    int r = (uint8_t)((baseColor >> 11) & 0x1F);
    int g = (uint8_t)((baseColor >> 5) & 0x3F);
    int b = (uint8_t)(baseColor & 0x1F);
    r = (int)(r * shadeFactor); if (r > 31) r = 31;
    g = (int)(g * shadeFactor); if (g > 63) g = 63;
    b = (int)(b * shadeFactor); if (b > 31) b = 31;
    uint16_t shadedColor = (uint16_t)((r << 11) | (g << 5) | b);

    /* Transform all 4 vertices to view space */
    float viewV[4][3];
    int sx[4], sy[4];

    for (int i = 0; i < 4; i++) {
        float wx = cx + FACE_VERTS[faceIdx][i][0];
        float wy = cy + FACE_VERTS[faceIdx][i][1];
        float wz = cz + FACE_VERTS[faceIdx][i][2];
        camera_view_transform(wx, wy, wz,
                              &viewV[i][0], &viewV[i][1], &viewV[i][2]);
    }

    /* Frustum cull: skip if all 4 vertices are outside any frustum plane */
    if (frustum_cull(viewV)) {
        return;
    }

    /* Backface culling (in view space) */
    if (backface_cull(viewV[0], viewV[1], viewV[2])) {
        return;
    }

    /* Project view-space vertices to screen */
    for (int i = 0; i < 4; i++) {
        if (!project_to_screen(viewV[i][0], viewV[i][1], viewV[i][2],
                               &sx[i], &sy[i])) {
            sx[i] = -10000;
            sy[i] = -10000;
        }
    }

    /* Skip if all vertices are off-screen */
    int onScreen = 0;
    for (int i = 0; i < 4; i++) {
        if (sx[i] >= 0 && sx[i] < SCR_W && sy[i] >= 0 && sy[i] < SCR_H) {
            onScreen++;
        }
    }
    if (onScreen == 0) {
        return;
    }

    /* Draw as two triangles (quad split) */
    fill_triangle_fb(sx[0], sy[0], sx[1], sy[1], sx[2], sy[2], shadedColor);
    fill_triangle_fb(sx[0], sy[0], sx[2], sy[2], sx[3], sy[3], shadedColor);

    /* Edge outline */
    for (int i = 0; i < 4; i++) {
        draw_outline(sx[i], sy[i], sx[(i + 1) % 4], sy[(i + 1) % 4]);
    }
}

/* -------------------------------------------------------------------------- */
/* World rendering                                                            */
/* -------------------------------------------------------------------------- */

typedef struct {
    int x, y, z;
    float distSq;
} VoxelDraw;

#define MAX_DRAW_LIST (CHUNK_SIZE * CHUNK_SIZE * CHUNK_SIZE)

void renderer_render_world(void)
{
    if (s_fb == NULL || s_zbuf == NULL) {
        ESP_LOGE(TAG, "Framebuffer not allocated");
        return;
    }

    /* Build draw list of solid voxels, sorted far-to-near (painter's algo) */
    static VoxelDraw drawList[MAX_DRAW_LIST];
    int drawCount = 0;

    for (int z = 0; z < CHUNK_SIZE; z++) {
        for (int y = 0; y < CHUNK_SIZE; y++) {
            for (int x = 0; x < CHUNK_SIZE; x++) {
                if (chunkData[x][y][z] == BLOCK_AIR) continue;
                float cx = (float)x + 0.5f;
                float cy = (float)y + 0.5f;
                float cz = (float)z + 0.5f;
                float dx = cx - cam.x;
                float dy = cy - cam.y;
                float dz = cz - cam.z;
                drawList[drawCount].x = x;
                drawList[drawCount].y = y;
                drawList[drawCount].z = z;
                drawList[drawCount].distSq = dx*dx + dy*dy + dz*dz;
                drawCount++;
            }
        }
    }

    /* Insertion sort by descending distance (farthest first) */
    for (int i = 1; i < drawCount; i++) {
        VoxelDraw key = drawList[i];
        int j = i - 1;
        while (j >= 0 && drawList[j].distSq < key.distSq) {
            drawList[j + 1] = drawList[j];
            j--;
        }
        drawList[j + 1] = key;
    }

    /* Draw visible faces */
    for (int i = 0; i < drawCount; i++) {
        int vx = drawList[i].x;
        int vy = drawList[i].y;
        int vz = drawList[i].z;

        for (int f = 0; f < 6; f++) {
            int nx = vx + FACE_DIR[f][0];
            int ny = vy + FACE_DIR[f][1];
            int nz = vz + FACE_DIR[f][2];
            bool neighborSolid = false;
            if (in_chunk_bounds(nx, ny, nz)) {
                uint8_t nbt = chunkData[nx][ny][nz];
                if (nbt != BLOCK_AIR && get_block_def(nbt)->solid) {
                    neighborSolid = true;
                }
            }
            /* Draw face if neighbor is empty (air) or out of chunk */
            if (!neighborSolid) {
                draw_voxel_face(vx, vy, vz, f);
            }
        }
    }
}

/* -------------------------------------------------------------------------- */
/* Public API                                                                 */
/* -------------------------------------------------------------------------- */

void renderer_init(void)
{
    s_fb = display_fb_get();
    s_zbuf = display_zbuf_get();
    ESP_LOGI(TAG, "Renderer init: FB=%p ZBUF=%p", (void *)s_fb, (void *)s_zbuf);
}

void renderer_clear(void)
{
    display_fb_clear(0x0000);   /* Black */
    display_zbuf_clear();
}

void renderer_set_velocity(float vx, float vz)
{
    cam.velocityX = vx;
    cam.velocityZ = vz;
}

void renderer_break_block(void)
{
    float dirX, dirY, dirZ;
    camera_get_direction(&dirX, &dirY, &dirZ);
    for (float d = 0.5f; d < 5.0f; d += 0.5f) {
        float rx = cam.x + dirX * d;
        float ry = cam.y + dirY * d;
        float rz = cam.z + dirZ * d;
        int ix = (int)roundf(rx);
        int iy = (int)roundf(ry);
        int iz = (int)roundf(rz);
        if (in_chunk_bounds(ix, iy, iz) && chunkData[ix][iy][iz] != BLOCK_AIR) {
            chunkData[ix][iy][iz] = BLOCK_AIR;
            break;
        }
    }
}

void renderer_place_block(void)
{
    float dirX, dirY, dirZ;
    camera_get_direction(&dirX, &dirY, &dirZ);
    float placeDist = 1.5f;
    float px = cam.x + dirX * placeDist;
    float py = cam.y + dirY * placeDist;
    float pz = cam.z + dirZ * placeDist;
    int ix = (int)roundf(px);
    int iy = (int)roundf(py);
    int iz = (int)roundf(pz);
    if (in_chunk_bounds(ix, iy, iz) && chunkData[ix][iy][iz] == BLOCK_AIR) {
        chunkData[ix][iy][iz] = BLOCK_STONE;
    }
}
