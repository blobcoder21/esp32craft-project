#include "renderer.h"
#include "camera.h"
#include "world.h"
#include "display.h"
#include "config.h"
#include "timing.h"

#include "esp_log.h"
#include "math.h"

#include <stdlib.h>
#include <string.h>
#include <float.h>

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

/* ESP32-S3 is little-endian; ILI9341 expects RGB565 MSB-first (big-endian).
 * Swap bytes before writing to framebuffer so the flush can send raw data. */
static inline uint16_t SWAP16(uint16_t c)
{
    return (uint16_t)(((c) << 8) | ((c) >> 8));
}

static inline void fb_put_pixel(int x, int y, uint16_t color)
{
    if (x < 0 || x >= SCR_W || y < 0 || y >= SCR_H) {
        return;
    }
    s_fb[(size_t)y * (size_t)SCR_W + (size_t)x] = SWAP16(color);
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
            s_fb[(size_t)y * (size_t)SCR_W + (size_t)x] = SWAP16(color);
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
/* Faces are polygon-clipped against this view-space plane before projection,
 * so geometry that crosses the camera (walking into a block, turning with a
 * wall in view) no longer smears giant triangles across the screen. */
#define NEAR_CLIP 0.05f

/* Returns true if the face is completely outside the viewing frustum.
 * A face is culled when ALL 4 vertices lie outside the same frustum plane.
 * The near plane is not culled here; draw_voxel_face polygon-clips against it. */
static bool frustum_cull(const float viewV[4][3])
{
    float hx = (float)SCR_W / (2.0f * FOV);
    float hy = (float)SCR_H / (2.0f * FOV);

    int f_out = 0, l_out = 0, r_out = 0, b_out = 0, t_out = 0;
    for (int i = 0; i < 4; i++) {
        float x = viewV[i][0], y = viewV[i][1], z = viewV[i][2];
        if (z > FAR_CLIP)  f_out++;
        if (x < -z * hx)   l_out++;
        if (x >  z * hx)   r_out++;
        if (y < -z * hy)   b_out++;
        if (y >  z * hy)   t_out++;
    }
    return f_out == 4 || l_out == 4 || r_out == 4 ||
           b_out == 4 || t_out == 4;
}

/* -------------------------------------------------------------------------- */
/* Clip a convex polygon (view space) against the near plane z >= NEAR_CLIP.
 * Sutherland-Hodgman against a single plane; a quad yields at most 5 verts. */
static int clip_near(const float in[][3], int n, float out[][3])
{
    int m = 0;
    for (int i = 0; i < n; i++) {
        const float *a = in[i];
        const float *b = in[(i + 1) % n];
        bool aIn = a[2] >= NEAR_CLIP;
        bool bIn = b[2] >= NEAR_CLIP;
        if (aIn) {
            out[m][0] = a[0];
            out[m][1] = a[1];
            out[m][2] = a[2];
            m++;
        }
        if (aIn != bIn) {
            float t = (NEAR_CLIP - a[2]) / (b[2] - a[2]);
            out[m][0] = a[0] + t * (b[0] - a[0]);
            out[m][1] = a[1] + t * (b[1] - a[1]);
            out[m][2] = NEAR_CLIP;
            m++;
        }
    }
    return m;
}

/* Draw a single voxel face (caller has already done backface culling)        */
/* -------------------------------------------------------------------------- */

static void draw_voxel_face(int cx, int cy, int cz, int faceIdx)
{
    const struct BlockDef *def = get_block_def(get_voxel_type(cx, cy, cz));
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

    /* Clip against the near plane, then project the clipped polygon. */
    float clipped[5][3];
    int n = clip_near(viewV, 4, clipped);
    if (n < 3) {
        return;
    }

    int px[5], py[5];
    for (int i = 0; i < n; i++) {
        float s = FOV / clipped[i][2];
        px[i] = (int)(SCR_W / 2 + clipped[i][0] * s);
        py[i] = (int)(SCR_H / 2 - clipped[i][1] * s);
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

#define MAX_DRAW_LIST 2048
#define RENDER_DIST   10      /* blocks; painter's algorithm + per-pixel fill makes this the main cost knob */

/* A face is drawn unless something opaque hides it. Water hides only against water. */
static inline bool face_exposed(uint8_t self, uint8_t nbt)
{
    if (nbt == BLOCK_AIR) return true;
    if (get_block_def(nbt)->solid) return false;
    return nbt != self;
}

static bool voxel_has_exposed_face(int x, int y, int z, uint8_t bt)
{
    for (int f = 0; f < 6; f++) {
        int nx = x + FACE_DIR[f][0], ny = y + FACE_DIR[f][1], nz = z + FACE_DIR[f][2];
        if (!in_chunk_bounds(nx, ny, nz)) return true;
        if (face_exposed(bt, voxel_at_unchecked(nx, ny, nz))) return true;
    }
    return false;
}

static int cmp_far_first(const void *a, const void *b)
{
    float da = ((const VoxelDraw *)a)->distSq, db = ((const VoxelDraw *)b)->distSq;
    return (da < db) - (da > db);
}

#ifdef CONFIG_DEBUG_TIMING
struct RenderStats g_render_stats;
#endif

void renderer_render_world(void)
{
#ifdef CONFIG_DEBUG_TIMING
    int64_t tm0 = esp_timer_get_time();
    int facesDrawn = 0;
#endif
    if (s_fb == NULL || s_zbuf == NULL || g_voxels == NULL) {
        ESP_LOGE(TAG, "Framebuffer or world not allocated");
        return;
    }

    /* Build draw list of voxels near the camera that have at least one exposed
     * face, sorted far-to-near (painter's algo). Voxel centres are at integer
     * coords (faces are drawn at +/-0.5). */
    static VoxelDraw drawList[MAX_DRAW_LIST];
    int drawCount = 0;

    int cx = (int)roundf(cam.x), cy = (int)roundf(cam.y), cz = (int)roundf(cam.z);
    int x0 = cx - RENDER_DIST, x1 = cx + RENDER_DIST;
    int y0 = cy - RENDER_DIST, y1 = cy + RENDER_DIST;
    int z0 = cz - RENDER_DIST, z1 = cz + RENDER_DIST;
    if (x0 < 0) x0 = 0;
    if (x1 > WORLD_X - 1) x1 = WORLD_X - 1;
    if (y0 < 0) y0 = 0;
    if (y1 > WORLD_Y - 1) y1 = WORLD_Y - 1;
    if (z0 < 0) z0 = 0;
    if (z1 > WORLD_Z - 1) z1 = WORLD_Z - 1;
    const float maxDistSq = (float)(RENDER_DIST * RENDER_DIST);

    for (int z = z0; z <= z1; z++) {
        for (int y = y0; y <= y1; y++) {
            for (int x = x0; x <= x1; x++) {
                uint8_t bt = voxel_at_unchecked(x, y, z);
                if (bt == BLOCK_AIR) continue;
                float dx = (float)x - cam.x;
                float dy = (float)y - cam.y;
                float dz = (float)z - cam.z;
                float distSq = dx*dx + dy*dy + dz*dz;
                if (distSq > maxDistSq) continue;
                if (!voxel_has_exposed_face(x, y, z, bt)) continue;
                /* Drop voxels clearly behind the camera. */
                float vx, vy, vz;
                camera_view_transform((float)x, (float)y, (float)z, &vx, &vy, &vz);
                if (vz < -1.5f) continue;
                if (drawCount >= MAX_DRAW_LIST) goto list_full;
                drawList[drawCount].x = x;
                drawList[drawCount].y = y;
                drawList[drawCount].z = z;
                drawList[drawCount].distSq = distSq;
                drawCount++;
            }
        }
    }
list_full:
#ifdef CONFIG_DEBUG_TIMING
    int64_t tm1 = esp_timer_get_time();
#endif
    qsort(drawList, (size_t)drawCount, sizeof(VoxelDraw), cmp_far_first);

#ifdef CONFIG_DEBUG_TIMING
    int64_t tm2 = esp_timer_get_time();
#endif

    /* Draw visible faces */
    for (int i = 0; i < drawCount; i++) {
        int vx = drawList[i].x;
        int vy = drawList[i].y;
        int vz = drawList[i].z;
        uint8_t self = voxel_at_unchecked(vx, vy, vz);

        for (int f = 0; f < 6; f++) {
            /* Skip faces hidden by a neighbour */
            int nx = vx + FACE_DIR[f][0];
            int ny = vy + FACE_DIR[f][1];
            int nz = vz + FACE_DIR[f][2];
            if (in_chunk_bounds(nx, ny, nz) &&
                !face_exposed(self, voxel_at_unchecked(nx, ny, nz))) {
                continue;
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
#ifdef CONFIG_DEBUG_TIMING
            facesDrawn++;
#endif
        }
    }

#ifdef CONFIG_DEBUG_TIMING
    g_render_stats.buildUs  = tm1 - tm0;
    g_render_stats.sortUs   = tm2 - tm1;
    g_render_stats.rasterUs = esp_timer_get_time() - tm2;
    g_render_stats.voxels   = drawCount;
    g_render_stats.faces    = facesDrawn;
#endif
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

/* -------------------------------------------------------------------------- */
/* Block interaction (crosshair raycast)                                      */
/* -------------------------------------------------------------------------- */

#define BLOCK_REACH 5.0f

/* Amanatides & Woo voxel traversal from the camera along the view direction.
 * The ray passes through air and water; the first solid block is the hit.
 * Outputs: hit* = the solid block found, place* = the last non-solid cell
 * entered before the hit (i.e. the cell adjacent to the aimed-at face, where
 * a new block belongs). Returns false if nothing solid is within maxDist. */
static bool raycast_voxel(float maxDist,
                          int *hitX, int *hitY, int *hitZ,
                          int *placeX, int *placeY, int *placeZ)
{
    float dx, dy, dz;
    camera_get_direction(&dx, &dy, &dz);

    int x = (int)roundf(cam.x);
    int y = (int)roundf(cam.y);
    int z = (int)roundf(cam.z);

    /* Per-axis: step direction, distance between boundary crossings, and
     * distance along the ray to the next boundary. Cells span +/-0.5. */
    float tMaxX, tMaxY, tMaxZ;
    float tDeltaX, tDeltaY, tDeltaZ;
    int stepX, stepY, stepZ;

    if (dx > 1e-6f)       { stepX =  1; tDeltaX =  1.0f / dx; tMaxX = ((float)x + 0.5f - cam.x) / dx; }
    else if (dx < -1e-6f) { stepX = -1; tDeltaX = -1.0f / dx; tMaxX = (cam.x - ((float)x - 0.5f)) / -dx; }
    else                  { stepX =  0; tDeltaX = FLT_MAX;    tMaxX = FLT_MAX; }

    if (dy > 1e-6f)       { stepY =  1; tDeltaY =  1.0f / dy; tMaxY = ((float)y + 0.5f - cam.y) / dy; }
    else if (dy < -1e-6f) { stepY = -1; tDeltaY = -1.0f / dy; tMaxY = (cam.y - ((float)y - 0.5f)) / -dy; }
    else                  { stepY =  0; tDeltaY = FLT_MAX;    tMaxY = FLT_MAX; }

    if (dz > 1e-6f)       { stepZ =  1; tDeltaZ =  1.0f / dz; tMaxZ = ((float)z + 0.5f - cam.z) / dz; }
    else if (dz < -1e-6f) { stepZ = -1; tDeltaZ = -1.0f / dz; tMaxZ = (cam.z - ((float)z - 0.5f)) / -dz; }
    else                  { stepZ =  0; tDeltaZ = FLT_MAX;    tMaxZ = FLT_MAX; }

    /* Starting inside a solid block (spawned in a tree, block placed on us):
     * treat the camera's own cell as the hit. */
    if (in_chunk_bounds(x, y, z) && is_voxel_solid(x, y, z)) {
        *hitX = x;   *hitY = y;   *hitZ = z;
        *placeX = x; *placeY = y; *placeZ = z;
        return true;
    }

    int px = x, py = y, pz = z;   /* last non-solid cell entered */
    for (;;) {
        /* Step into the nearest next cell along the ray. */
        if (tMaxX <= tMaxY && tMaxX <= tMaxZ) {
            if (tMaxX > maxDist) return false;
            px = x; py = y; pz = z;
            x += stepX;
            tMaxX += tDeltaX;
        } else if (tMaxY <= tMaxZ) {
            if (tMaxY > maxDist) return false;
            px = x; py = y; pz = z;
            y += stepY;
            tMaxY += tDeltaY;
        } else {
            if (tMaxZ > maxDist) return false;
            px = x; py = y; pz = z;
            z += stepZ;
            tMaxZ += tDeltaZ;
        }

        /* Keep marching through out-of-world cells (e.g. camera above the top
         * layer) until the reach limit; they just can't be hit. */
        if (!in_chunk_bounds(x, y, z)) continue;
        if (is_voxel_solid(x, y, z)) {
            *hitX = x;   *hitY = y;   *hitZ = z;
            *placeX = px; *placeY = py; *placeZ = pz;
            return true;
        }
    }
}

void renderer_break_block(void)
{
    int hx, hy, hz, ax, ay, az;
    if (raycast_voxel(BLOCK_REACH, &hx, &hy, &hz, &ax, &ay, &az)) {
        if (hy == 0) return;   /* keep the bedrock layer */
        set_voxel_type(hx, hy, hz, BLOCK_AIR);
    }
}

void renderer_place_block(void)
{
    int hx, hy, hz, ax, ay, az;
    if (!raycast_voxel(BLOCK_REACH, &hx, &hy, &hz, &ax, &ay, &az)) {
        return;
    }

    if (!in_chunk_bounds(ax, ay, az)) {
        return;
    }

    /* Only fill cells that are air or water, never a solid block. */
    uint8_t cur = get_voxel_type(ax, ay, az);
    if (cur != BLOCK_AIR && get_block_def(cur)->solid) {
        return;
    }

    /* Never place a block that would overlap the camera's own hitbox. */
    if (camera_block_intersects_box(ax, ay, az)) {
        return;
    }

    set_voxel_type(ax, ay, az, BLOCK_STONE);
}

/* -------------------------------------------------------------------------- */
/* Crosshair                                                                  */
/* -------------------------------------------------------------------------- */

void renderer_draw_crosshair(void)
{
    int cx = SCR_W / 2;
    int cy = SCR_H / 2;
    uint16_t color = CONFIG_CROSSHAIR_COLOR;
    const int armLen = 5;   /* arm length in pixels */
    const int gap = 2;      /* empty gap around the center */

    for (int i = gap; i <= gap + armLen; i++) {
        fb_put_pixel(cx + i, cy, color);
        fb_put_pixel(cx - i, cy, color);
        fb_put_pixel(cx, cy + i, color);
        fb_put_pixel(cx, cy - i, color);
    }
}
