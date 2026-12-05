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

/* Framebuffer and z-buffer pointers (PSRAM) */
static uint16_t *s_fb = NULL;
static uint16_t *s_zbuf = NULL;   /* kept for display driver; unused: painter's algorithm */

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
/* Triangle rasterisation (barycentric, painter's order, no z-test)           */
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
            s_fb[(size_t)y * (size_t)SCR_W + (size_t)x] = color;
        }
    }
}

/* -------------------------------------------------------------------------- */
/* Edge outline (black), only walks the on-screen part of the line            */
/* -------------------------------------------------------------------------- */

static void draw_outline(int x0, int y0, int x1, int y1)
{
    if (abs(x1 - x0) > abs(y1 - y0)) {
        if (x0 > x1) { int t = x0; x0 = x1; x1 = t; int ty = y0; y0 = y1; y1 = ty; }
        int xs = x0 < 0 ? 0 : x0;
        int xe = x1 >= SCR_W ? SCR_W - 1 : x1;
        for (int x = xs; x <= xe; x++) {
            float t = (float)(x - x0) / (float)(x1 - x0);
            int y = (int)(y0 + t * (float)(y1 - y0));
            fb_put_pixel(x, y, 0x0000);
        }
    } else {
        if (y0 > y1) { int t = y0; y0 = y1; y1 = t; int tx = x0; x0 = x1; x1 = tx; }
        int ys = y0 < 0 ? 0 : y0;
        int ye = y1 >= SCR_H ? SCR_H - 1 : y1;
        for (int y = ys; y <= ye; y++) {
            float t = (y1 == y0) ? 0.0f : (float)(y - y0) / (float)(y1 - y0);
            int x = (int)(x0 + t * (float)(x1 - x0));
            fb_put_pixel(x, y, 0x0000);
        }
    }
}

/* -------------------------------------------------------------------------- */
/* Frustum culling (6 planes: near, far, left, right, bottom, top)           */
/* -------------------------------------------------------------------------- */

#define FAR_CLIP  100.0f

/* Returns true if the face is completely outside the viewing frustum.
 * A face is culled when ALL 4 vertices lie outside the same frustum plane. */
static bool frustum_cull(const float viewV[4][3])
{
    float hx = (float)SCR_W / (2.0f * FOV);
    float hy = (float)SCR_H / (2.0f * FOV);

    int n_out = 0, f_out = 0, l_out = 0, r_out = 0, b_out = 0, t_out = 0;
    for (int i = 0; i < 4; i++) {
        float x = viewV[i][0], y = viewV[i][1], z = viewV[i][2];
        if (z < NEAR_CLIP) n_out++;
        if (z > FAR_CLIP)  f_out++;
        if (x < -z * hx)   l_out++;
        if (x >  z * hx)   r_out++;
        if (y < -z * hy)   b_out++;
        if (y >  z * hy)   t_out++;
    }
    return n_out == 4 || f_out == 4 || l_out == 4 ||
           r_out == 4 || b_out == 4 || t_out == 4;
}

/* -------------------------------------------------------------------------- */
/* Draw a single voxel face (caller has already done backface culling)        */
/* -------------------------------------------------------------------------- */

static void draw_voxel_face(int cx, int cy, int cz, int faceIdx)
{
    const struct BlockDef *def = get_block_def(chunkData[cx][cy][cz]);
    uint16_t baseColor = def->flatColor;

    /* Face shading: top lighter, bottom darker, sides medium */
    float shadeFactor;
    if (faceIdx == 2) shadeFactor = 1.15f;        /* Top */
    else if (faceIdx == 3) shadeFactor = 0.65f;   /* Bottom */
    else shadeFactor = 0.85f;                     /* Sides */

    int r = (int)((baseColor >> 11) & 0x1F);
    int g = (int)((baseColor >> 5) & 0x3F);
    int b = (int)(baseColor & 0x1F);
    r = (int)(r * shadeFactor); if (r > 31) r = 31;
    g = (int)(g * shadeFactor); if (g > 63) g = 63;
    b = (int)(b * shadeFactor); if (b > 31) b = 31;
    uint16_t shadedColor = (uint16_t)((r << 11) | (g << 5) | b);

    /* Transform all 4 vertices to view space */
    float viewV[4][3];
    for (int i = 0; i < 4; i++) {
        float wx = cx + FACE_VERTS[faceIdx][i][0];
        float wy = cy + FACE_VERTS[faceIdx][i][1];
        float wz = cz + FACE_VERTS[faceIdx][i][2];
        camera_view_transform(wx, wy, wz,
                              &viewV[i][0], &viewV[i][1], &viewV[i][2]);
    }

    if (frustum_cull(viewV)) {
        return;
    }

    /* Clip the quad against the near plane (Sutherland-Hodgman, 1 plane) */
    float poly[8][3];
    int n = 0;
    for (int i = 0; i < 4; i++) {
        const float *a = viewV[i];
        const float *bv = viewV[(i + 1) & 3];
        bool ain = a[2] >= NEAR_CLIP;
        bool bin = bv[2] >= NEAR_CLIP;
        if (ain) {
            memcpy(poly[n], a, sizeof(float) * 3);
            n++;
        }
        if (ain != bin) {
            float t = (NEAR_CLIP - a[2]) / (bv[2] - a[2]);
            poly[n][0] = a[0] + t * (bv[0] - a[0]);
            poly[n][1] = a[1] + t * (bv[1] - a[1]);
            poly[n][2] = NEAR_CLIP;
            n++;
        }
    }
    if (n < 3) {
        return;
    }

    /* Project */
    int px[8], py[8];
    for (int i = 0; i < n; i++) {
        float s = FOV / poly[i][2];
        px[i] = (int)(SCR_W / 2 + poly[i][0] * s);
        py[i] = (int)(SCR_H / 2 - poly[i][1] * s);
    }

    /* Fan-triangulate and outline */
    for (int i = 1; i < n - 1; i++) {
        fill_triangle_fb(px[0], py[0], px[i], py[i], px[i + 1], py[i + 1],
                         shadedColor);
    }
    for (int i = 0; i < n; i++) {
        draw_outline(px[i], py[i], px[(i + 1) % n], py[(i + 1) % n]);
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

    /* Build draw list of solid voxels, sorted far-to-near (painter's algo).
     * Voxel centres are at integer coords (faces are drawn at +/-0.5). */
    static VoxelDraw drawList[MAX_DRAW_LIST];
    int drawCount = 0;

    for (int z = 0; z < CHUNK_SIZE; z++) {
        for (int y = 0; y < CHUNK_SIZE; y++) {
            for (int x = 0; x < CHUNK_SIZE; x++) {
                if (chunkData[x][y][z] == BLOCK_AIR) continue;
                float dx = (float)x - cam.x;
                float dy = (float)y - cam.y;
                float dz = (float)z - cam.z;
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
            /* Skip faces hidden by a solid neighbour */
            int nx = vx + FACE_DIR[f][0];
            int ny = vy + FACE_DIR[f][1];
            int nz = vz + FACE_DIR[f][2];
            if (in_chunk_bounds(nx, ny, nz)) {
                uint8_t nbt = chunkData[nx][ny][nz];
                if (nbt != BLOCK_AIR && get_block_def(nbt)->solid) {
                    continue;
                }
            }

            /* Backface cull: camera must be on the outward side of the face
             * plane. Uses the known outward normal, independent of winding. */
            const int *n = FACE_DIR[f];
            float d = (cam.x - (vx + 0.5f * n[0])) * n[0]
                    + (cam.y - (vy + 0.5f * n[1])) * n[1]
                    + (cam.z - (vz + 0.5f * n[2])) * n[2];
            if (d <= 0.0f) {
                continue;
            }

            draw_voxel_face(vx, vy, vz, f);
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
    display_fb_clear(0x867D);   /* Black */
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
