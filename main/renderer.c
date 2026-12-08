#include "renderer.h"
#include "camera.h"
#include "world.h"
#include "display.h"
#include "config.h"
#include "timing.h"
#include "greedy_meshing.h"
#include "render_primitives.h"
#define CONFIG_DEBUG_TIMING 1


#include "esp_log.h"
#include "math.h"

#include <stdlib.h>
#include <string.h>
#include <float.h>

/* FreeRTOS includes for two-core rendering (Step 2) */
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

static const char *TAG = "renderer";

/* Current render mode */
static RenderMode s_render_mode = RENDER_MODE_LEGACY;

/* Greedy mesh dirty flag (set by block placement/destruction) */
static bool s_greedy_mesh_dirty = true;

/* Camera cell the current write/read mesh was built around, and how far (in
 * blocks) the camera may drift before a rebuild. The mesh is built with
 * GREEDY_MESH_MARGIN extra blocks so drift never exposes the box edge. */
#define GREEDY_REBUILD_MOVE 3
#define GREEDY_MESH_MARGIN  4
static int s_mesh_cx = -9999, s_mesh_cy = -9999, s_mesh_cz = -9999;

static bool mesh_needs_move_rebuild(void)
{
    int cx = (int)floorf(cam.x), cy = (int)floorf(cam.y), cz = (int)floorf(cam.z);
    return abs(cx - s_mesh_cx) >= GREEDY_REBUILD_MOVE ||
           abs(cy - s_mesh_cy) >= GREEDY_REBUILD_MOVE ||
           abs(cz - s_mesh_cz) >= GREEDY_REBUILD_MOVE;
}

/* Number of times the mesh has been marked dirty (for stats) */
static int s_mesh_dirty_count = 0;

/* Framebuffer and z-buffer pointers (PSRAM).
 * g_fb is thread-local (__thread) so Core 0 and Core 1 can each call
 * display_fb_get() without a data race on the shared global. */
__thread uint16_t *g_fb = NULL;
static uint16_t *s_zbuf = NULL;   /* kept for display driver; unused: painter's algorithm */

/* Z-buffer depth testing enabled flag (toggled via 'z' keybind).
 * When enabled, fill_triangle_fb_range() performs per-pixel z-test
 * against the PSRAM z-buffer instead of relying solely on painter's order. */
static bool s_zbuffer_enabled = false;

/* Thread-local y-range for clipping (Step 2: two-core) */
__thread int g_y_min;
__thread int g_y_max;
__thread bool g_y_range_init = false;

/* -------------------------------------------------------------------------- */
/* Async greedy meshing: double-buffered mesh state (Step 4)                  */
/* -------------------------------------------------------------------------- */
/*
 * g_greedy_mesh (defined in greedy_meshing.c) is the READ buffer.
 * s_greedy_mesh_write is the WRITE buffer built by Core 1.
 * After Core 1 finishes building, the two are swapped so Core 0 reads
 * the newly built mesh on the next frame. This lets Core 1 generate the
 * next frame's mesh while Core 0 renders the current frame and DMA
 * transfers the previous framebuffer.
 */
static GreedyMesh s_greedy_mesh_write = { .quads = NULL, .count = 0, .capacity = 0, .build_time_us = 0 };
static SemaphoreHandle_t s_mesh_ready = NULL;   /* Core 1 -> Core 0: new mesh built */
static volatile bool s_mesh_swapped = false;    /* Set when buffers swapped this frame */

/* -------------------------------------------------------------------------- */
/* Framebuffer pixel access                                                   */
/* -------------------------------------------------------------------------- */

/* Internal helper: write pixel with explicit y-range */
static inline void fb_put_pixel_range(int x, int y, uint16_t color, int y_min, int y_max)
{
    if (x < 0 || x >= SCR_W || y < y_min || y >= y_max) {
        return;
    }
    g_fb[(size_t)y * (size_t)SCR_W + (size_t)x] = SWAP16(color);
}

/* Initialize thread-local y-range */
void init_y_range(void)
{
    if (!g_y_range_init) {
        g_y_min = 0;
        g_y_max = (int)g_lcd_height;
        g_y_range_init = true;
    }
}

/* Set y-range for current thread (called by renderer_render_draw_list_range) */
void set_y_range(int y_min, int y_max)
{
    init_y_range();
    g_y_min = y_min;
    g_y_max = y_max;
}

/* Get y-range for current thread */
void get_y_range(int *y_min, int *y_max)
{
    init_y_range();
    *y_min = g_y_min;
    *y_max = g_y_max;
}

/* Check if y coordinate is in current thread's range */
bool in_y_range(int y)
{
    init_y_range();
    return (y >= g_y_min && y < g_y_max);
}

/* Write a single pixel to framebuffer with y-range clipping */
void fb_put_pixel(int x, int y, uint16_t color)
{
    fb_put_pixel_range(x, y, color, g_y_min, g_y_max);
}

/* Swap bytes for RGB565 */
uint16_t SWAP16(uint16_t c)
{
    return (uint16_t)(((c) << 8) | ((c) >> 8));
}

/* -------------------------------------------------------------------------- */
/* Triangle rasterisation (barycentric, painter's order, no z-test)           */
/* -------------------------------------------------------------------------- */

/* -------------------------------------------------------------------------- */
/* Triangle rasterisation                                                   */
/*                                                                           */
/* Scalar floating-point barycentric rasteriser (baseline).
 * Visits every pixel in the bounding box and evaluates three float edge
 * functions per pixel. ESP32-S3 hardware FPU makes this faster than
 * int64_t incremental edge functions (tested in EXP-002).
 * CONFIG_RENDER_RASTER_REFERENCE preserved for future 32-bit fixed-point.
 *
 * When z-buffer is enabled (s_zbuffer_enabled), per-pixel depth is
 * interpolated using perspective-correct 1/z and compared against the
 * PSRAM z-buffer. Pixels farther than the stored depth are discarded.
 * z0, z1, z2 are the view-space Z depths of the three vertices. */
void fill_triangle_fb_range(int x0, int y0, int x1, int y1, int x2, int y2,
                            uint16_t color, int y_min, int y_max,
                            float z0, float z1, float z2)
{
    int minX = x0 < x1 ? (x0 < x2 ? x0 : x2) : (x1 < x2 ? x1 : x2);
    int maxX = x0 > x1 ? (x0 > x2 ? x0 : x2) : (x1 > x2 ? x1 : x2);
    int minY = y0 < y1 ? (y0 < y2 ? y0 : y2) : (y1 < y2 ? y1 : y2);
    int maxY = y0 > y1 ? (y0 > y2 ? y0 : y2) : (y1 > y2 ? y1 : y2);

    /* Clamp to screen and y-range */
    if (minX < 0) minX = 0;
    if (maxX >= SCR_W) maxX = SCR_W - 1;
    if (minY < y_min) minY = y_min;
    if (maxY >= y_max) maxY = y_max - 1;
    if (minY > maxY) return;  /* Nothing to draw */

    uint16_t swapped = SWAP16(color);
    size_t row_stride = (size_t)SCR_W;

    /* Precompute edge deltas (constant for the whole triangle). */
    const float dx0 = (float)(x1 - x0);
    const float dy0 = (float)(y1 - y0);
    const float dx1 = (float)(x2 - x1);
    const float dy1 = (float)(y2 - y1);
    const float dx2 = (float)(x0 - x2);
    const float dy2 = (float)(y0 - y2);

    /* Edge values at the top-left corner (minX, minY). */
    const float w0_tl = dx0 * (float)(minY - y0) - dy0 * (float)(minX - x0);
    const float w1_tl = dx1 * (float)(minY - y1) - dy1 * (float)(minX - x1);
    const float w2_tl = dx2 * (float)(minY - y2) - dy2 * (float)(minX - x2);

    /* Precompute inverse depths for perspective-correct interpolation.
     * 1/z is linear in screen space; z is not. When z-buffer is enabled,
     * store (0xFFFF - inv_z * SCALE) so clear value 0xFFFF = farthest. */
    bool use_zbuf = s_zbuffer_enabled && s_zbuf != NULL;
    float inv_z0 = use_zbuf ? 1.0f / z0 : 0.0f;
    float inv_z1 = use_zbuf ? 1.0f / z1 : 0.0f;
    float inv_z2 = use_zbuf ? 1.0f / z2 : 0.0f;
    const float ZBUF_SCALE = 3276.0f;  /* inv_z ~0.01..20.0 -> 32..65520 */

    float w0_row = w0_tl;
    float w1_row = w1_tl;
    float w2_row = w2_tl;

    /* Pre-build 16-byte aligned color buffer for SIMD stores:
     * 8 x uint16_t of the same color, for ee.vst.128.ip. */
    static uint16_t __attribute__((aligned(16))) s_simd_color[8];
    for (int i = 0; i < 8; i++) {
        s_simd_color[i] = swapped;
    }

    for (int y = minY; y <= maxY; y++) {
        float w0 = w0_row;
        float w1 = w1_row;
        float w2 = w2_row;

        int x = minX;

        /* ---- Scalar path: advance to 8-pixel aligned boundary ----
         * SIMD stores require 16-byte alignment (x % 8 == 0 for uint16_t). */
        int align_x = (x + 7) & ~7;
        while (x < align_x && x <= maxX) {
            bool inside = (w0 >= 0.0f && w1 >= 0.0f && w2 >= 0.0f) ||
                          (w0 <= 0.0f && w1 <= 0.0f && w2 <= 0.0f);
            if (inside) {
                g_fb[(size_t)y * row_stride + (size_t)x] = swapped;
            }
            w0 -= dy0;
            w1 -= dy1;
            w2 -= dy2;
            x++;
        }

        /* ---- SIMD path: 8 pixels at a time via Xtensa PIE 128-bit store ----
         * PIE (Processor Instruction Extensions) on ESP32-S3 provides
         * ee.vst.128.ip q, addr, 16 — stores 16 bytes (8 uint16_t pixels)
         * in one instruction. PIE is integer-only, so edge tests stay
         * scalar float; SIMD only accelerates the pixel write. */
        if (!use_zbuf) {
            while (x + 7 <= maxX) {
                /* Check all 8 pixels are inside the triangle. */
                float tw0 = w0, tw1 = w1, tw2 = w2;
                bool all_inside = true;
                for (int k = 0; k < 8; k++) {
                    bool in = (tw0 >= 0.0f && tw1 >= 0.0f && tw2 >= 0.0f) ||
                              (tw0 <= 0.0f && tw1 <= 0.0f && tw2 <= 0.0f);
                    if (!in) { all_inside = false; break; }
                    tw0 -= dy0;
                    tw1 -= dy1;
                    tw2 -= dy2;
                }

                uintptr_t fb_addr = (uintptr_t)&g_fb[(size_t)y * row_stride + (size_t)x];
                if (all_inside && (fb_addr & 15) == 0) {
                    /* All 8 inside + 16-byte aligned: single 128-bit store. */
                    __asm__ volatile (
                        "ee.vld.128.ip q0, %0, 16\n"
                        "ee.vst.128.ip q0, %1, 16\n"
                        : /* no outputs */
                        : "r"(s_simd_color), "r"(fb_addr)
                        : "memory"
                    );
                    w0 = tw0;
                    w1 = tw1;
                    w2 = tw2;
                    x += 8;
                    continue;
                }

                /* Scalar fallback for this pixel. */
                bool inside = (w0 >= 0.0f && w1 >= 0.0f && w2 >= 0.0f) ||
                              (w0 <= 0.0f && w1 <= 0.0f && w2 <= 0.0f);
                if (inside) {
                    g_fb[(size_t)y * row_stride + (size_t)x] = swapped;
                }
                w0 -= dy0;
                w1 -= dy1;
                w2 -= dy2;
                x++;
            }
        }

        /* ---- Remaining scalar pixels ----
         * Also used when z-buffer is enabled (per-pixel depth test). */
        while (x <= maxX) {
            bool inside = (w0 >= 0.0f && w1 >= 0.0f && w2 >= 0.0f) ||
                          (w0 <= 0.0f && w1 <= 0.0f && w2 <= 0.0f);
            if (inside) {
                size_t idx = (size_t)y * row_stride + (size_t)x;
                if (use_zbuf) {
                    float w_sum = w0 + w1 + w2;
                    float inv_z = (w0 * inv_z0 + w1 * inv_z1 + w2 * inv_z2) / w_sum;
                    uint16_t zbuf_val = (uint16_t)(0xFFFF - inv_z * ZBUF_SCALE);
                    if (zbuf_val < s_zbuf[idx]) {
                        s_zbuf[idx] = zbuf_val;
                        g_fb[idx] = swapped;
                    }
                } else {
                    g_fb[idx] = swapped;
                }
            }
            w0 -= dy0;
            w1 -= dy1;
            w2 -= dy2;
            x++;
        }

        /* Moving down by 1 row adds dx. */
        w0_row += dx0;
        w1_row += dx1;
        w2_row += dx2;
    }
}

void fill_triangle_fb(int x0, int y0, int x1, int y1, int x2, int y2,
                      uint16_t color, float z0, float z1, float z2)
{
    fill_triangle_fb_range(x0, y0, x1, y1, x2, y2, color, g_y_min, g_y_max,
                           z0, z1, z2);
}

/* -------------------------------------------------------------------------- */
/* Edge outline (black), only walks the on-screen part of the line            */
/* -------------------------------------------------------------------------- */

void draw_outline_range(int x0, int y0, int x1, int y1, int y_min, int y_max)
{
    if (abs(x1 - x0) > abs(y1 - y0)) {
        if (x0 > x1) { int t = x0; x0 = x1; x1 = t; int ty = y0; y0 = y1; y1 = ty; }
        int xs = x0 < 0 ? 0 : x0;
        int xe = x1 >= SCR_W ? SCR_W - 1 : x1;
        for (int x = xs; x <= xe; x++) {
            float t = (float)(x - x0) / (float)(x1 - x0);
            int y = (int)(y0 + t * (float)(y1 - y0));
            fb_put_pixel_range(x, y, 0x0000, y_min, y_max);
        }
    } else {
        if (y0 > y1) { int t = y0; y0 = y1; y1 = t; int tx = x0; x0 = x1; x1 = tx; }
        int ys = y0 < y_min ? y_min : y0;
        int ye = y1 >= y_max ? y_max - 1 : y1;
        for (int y = ys; y <= ye; y++) {
            float t = (y1 == y0) ? 0.0f : (float)(y - y0) / (float)(y1 - y0);
            int x = (int)(x0 + t * (float)(x1 - x0));
            fb_put_pixel_range(x, y, 0x0000, y_min, y_max);
        }
    }
}

void draw_outline(int x0, int y0, int x1, int y1)
{
    draw_outline_range(x0, y0, x1, y1, g_y_min, g_y_max);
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
bool frustum_cull(const float viewV[4][3])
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
int clip_near(const float in[][3], int n, float out[][3])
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
                         shadedColor, clipped[0][2], clipped[i][2], clipped[i + 1][2]);
    }
    for (int i = 0; i < n; i++) {
        draw_outline(px[i], py[i], px[(i + 1) % n], py[(i + 1) % n]);
    }
}

/* Draw a single voxel face with y-range clipping (Step 2: two-core) */
static void draw_voxel_face_range(int cx, int cy, int cz, int faceIdx,
                                  int y_min, int y_max)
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

    /* Fan-triangulate and outline with y-range clipping */
    for (int i = 1; i < n - 1; i++) {
        fill_triangle_fb_range(px[0], py[0], px[i], py[i], px[i + 1], py[i + 1],
                               shadedColor, y_min, y_max,
                               clipped[0][2], clipped[i][2], clipped[i + 1][2]);
    }
    for (int i = 0; i < n; i++) {
        draw_outline_range(px[i], py[i], px[(i + 1) % n], py[(i + 1) % n],
                           y_min, y_max);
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

/* -------------------------------------------------------------------------- */
/* Two-core rendering state (Step 2)                                         */
/* -------------------------------------------------------------------------- */

static VoxelDraw s_draw_list[MAX_DRAW_LIST];
static int s_draw_count = 0;
/* Worker state (non-static for app_main access) */
SemaphoreHandle_t s_worker_sem = NULL;     /* Signal worker to start */
SemaphoreHandle_t s_worker_done_sem = NULL; /* Worker signals completion */
int s_worker_y_min = 0;
int s_worker_y_max = 0;
static volatile bool s_worker_running = false;

/* -------------------------------------------------------------------------- */
/* Face task list, shared READ-ONLY by both cores                             */
/* -------------------------------------------------------------------------- */
/* Core 0 builds and sorts the list far-to-near, then BOTH cores walk the whole
 * list in the same order, each clipped to its own screen rows. (A pop-from-queue
 * scheme can't work here: every face has to be drawn by both cores, because a
 * face can span the split line, so popping gives each face to only one half.) */

static RenderTask *s_tasks = NULL;
static int s_task_count = 0;

/* Kept for header compatibility; no queue any more. */
void render_task_queue_init(void) {}
void render_task_queue_push_batch(const RenderTask *tasks, int count) { (void)tasks; (void)count; }

static void draw_task_range(int y_min, int y_max)
{
    for (int i = 0; i < s_task_count; i++) {
        const RenderTask *t = &s_tasks[i];
        draw_voxel_face_range(t->vx, t->vy, t->vz, t->face, y_min, y_max);
    }
}

/* Worker task for core 1: draws the bottom half, then builds greedy mesh
 * asynchronously into the write buffer for the NEXT frame (pipelined).
 * Signals done immediately after raster so Core 0 doesn't wait for mesh build.
 * Mesh build overlaps with next frame's render + flush. */
void renderer_worker_task(void *arg)
{
    (void)arg;
    while (1) {
        xSemaphoreTake(s_worker_sem, portMAX_DELAY);
        set_y_range(s_worker_y_min, s_worker_y_max);
        g_fb = display_fb_get();

        if (s_render_mode == RENDER_MODE_GREEDY) {
            greedy_mesh_render_mesh(&g_greedy_mesh, s_worker_y_min, s_worker_y_max);
        } else {
            draw_task_range(s_worker_y_min, s_worker_y_max);
        }

        /* Signal raster done immediately - mesh build happens after (pipelined). */
        xSemaphoreGive(s_worker_done_sem);

        /* -------- Async mesh build on Core 1 (pipelined for next frame) -------- */
        /* After rendering, if the mesh is dirty, build into the write buffer.
         * This overlaps with Core 0's next frame render and DMA flush. */
        if (s_render_mode == RENDER_MODE_GREEDY &&
            (s_greedy_mesh_dirty || mesh_needs_move_rebuild())) {
            renderer_mesh_build_async();
        }
    }
}

/* Far-to-near, with a deterministic tie-break so equal distances don't swap
 * order between frames (that shows up as flicker). */
static int cmp_task_far_first(const void *pa, const void *pb)
{
    const RenderTask *a = (const RenderTask *)pa, *b = (const RenderTask *)pb;
    if (a->dist_sq != b->dist_sq) return (a->dist_sq < b->dist_sq) ? 1 : -1;
    if (a->vz != b->vz) return a->vz - b->vz;
    if (a->vy != b->vy) return a->vy - b->vy;
    if (a->vx != b->vx) return a->vx - b->vx;
    return (int)a->face - (int)b->face;
}

/* Phase A: Build and sort the draw list (core 0) */
void renderer_build_draw_list(void)
{
#ifdef CONFIG_DEBUG_TIMING
    int64_t tm0 = esp_timer_get_time();
#endif
    if (g_fb == NULL || s_zbuf == NULL || g_voxels == NULL) {
        ESP_LOGE(TAG, "Framebuffer or world not allocated");
        s_draw_count = 0;
        return;
    }

    /* Re-fetch framebuffer */
    g_fb = display_fb_get();

    s_draw_count = 0;

    /* Task list lives in PSRAM, allocated once. */
    if (s_tasks == NULL) {
        s_tasks = heap_caps_malloc(sizeof(RenderTask) * MAX_DRAW_LIST * 6, MALLOC_CAP_SPIRAM);
        if (s_tasks == NULL) {
            ESP_LOGE(TAG, "Failed to allocate task list in PSRAM!");
            s_draw_count = 0;
            s_task_count = 0;
            return;
        }
    }
    RenderTask *task_batch = s_tasks;
    int task_count = 0;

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
                if (s_draw_count >= MAX_DRAW_LIST) goto list_full;
                s_draw_list[s_draw_count].x = x;
                s_draw_list[s_draw_count].y = y;
                s_draw_list[s_draw_count].z = z;
                s_draw_list[s_draw_count].distSq = distSq;
                s_draw_count++;

                /* Step 3: Create tasks for each visible face (after culling) */
                for (int f = 0; f < 6; f++) {
                    /* Skip faces hidden by a neighbour */
                    int nx = x + FACE_DIR[f][0];
                    int ny = y + FACE_DIR[f][1];
                    int nz = z + FACE_DIR[f][2];
                    if (in_chunk_bounds(nx, ny, nz) &&
                        !face_exposed(bt, voxel_at_unchecked(nx, ny, nz))) {
                        continue;
                    }

                    /* Backface cull: camera must be on the outward side */
                    const int *n = FACE_DIR[f];
                    float d = (cam.x - (x + 0.5f * n[0])) * n[0]
                            + (cam.y - (y + 0.5f * n[1])) * n[1]
                            + (cam.z - (z + 0.5f * n[2])) * n[2];
                    if (d <= 0.0f) {
                        continue;
                    }

                    /* Create task for this face */
                    if (task_count < MAX_DRAW_LIST * 6) {
                        task_batch[task_count].vx = x;
                        task_batch[task_count].vy = y;
                        task_batch[task_count].vz = z;
                        task_batch[task_count].block_type = bt;
                        task_batch[task_count].face = f;
                        task_batch[task_count].dist_sq = distSq;
                        task_count++;
                    }
                }
            }
        }
    }
list_full:
#ifdef CONFIG_DEBUG_TIMING
    int64_t tm1 = esp_timer_get_time();
#endif
    qsort(s_draw_list, (size_t)s_draw_count, sizeof(VoxelDraw), cmp_far_first);

    qsort(task_batch, (size_t)task_count, sizeof(RenderTask), cmp_task_far_first);
    s_task_count = task_count;

    /* NOTE: Greedy mesh is no longer built here on Core 0.
     * Core 1 builds it asynchronously via renderer_mesh_build_async()
     * after rendering its screen half. This overlaps mesh generation
     * with DMA framebuffer transfers and Core 0 idle time. */

#ifdef CONFIG_DEBUG_TIMING
    int64_t tm2 = esp_timer_get_time();
    g_render_stats.buildUs  = tm1 - tm0;
    g_render_stats.sortUs   = tm2 - tm1;
    g_render_stats.voxels   = s_draw_count;
    if (s_render_mode == RENDER_MODE_GREEDY) {
        /* Report quads from the current read mesh (built by Core 1). */
        g_render_stats.faces = g_greedy_mesh.count;
    } else {
        g_render_stats.faces = s_task_count;
    }
#endif
}

/* Phase B: Render a specific y-range of the draw list (used by both cores) */
void renderer_render_draw_list_range(int y_min, int y_max)
{
#ifdef CONFIG_DEBUG_TIMING
    int64_t tm2 = esp_timer_get_time();
#endif

    /* Set thread-local y-range for clipping */
    set_y_range(y_min, y_max);

    for (int i = 0; i < s_draw_count; i++) {
        int vx = s_draw_list[i].x;
        int vy = s_draw_list[i].y;
        int vz = s_draw_list[i].z;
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

            /* Backface cull: camera must be on the outward side */
            const int *n = FACE_DIR[f];
            float d = (cam.x - (vx + 0.5f * n[0])) * n[0]
                    + (cam.y - (vy + 0.5f * n[1])) * n[1]
                    + (cam.z - (vz + 0.5f * n[2])) * n[2];
            if (d <= 0.0f) {
                continue;
            }

            draw_voxel_face_range(vx, vy, vz, f, y_min, y_max);
        }
    }

#ifdef CONFIG_DEBUG_TIMING
    g_render_stats.rasterUs = esp_timer_get_time() - tm2;
#endif
}

/* Legacy single-core path */
void renderer_render_world(void)
{
    renderer_build_draw_list();
    renderer_render_draw_list_range(0, SCR_H);
}

/* Core 0's share of the frame (top rows). */
void render_task_process_queue(int y_min, int y_max)
{
    set_y_range(y_min, y_max);
    g_fb = display_fb_get();

    if (s_render_mode == RENDER_MODE_GREEDY) {
        greedy_mesh_render_range(y_min, y_max);
    } else {
        draw_task_range(y_min, y_max);
    }
}

void renderer_init(void)
{
    g_fb = display_fb_get();
    s_zbuf = display_zbuf_get();
    ESP_LOGI(TAG, "Renderer init: FB=%p ZBUF=%p", (void *)g_fb, (void *)s_zbuf);

    /* Initialize greedy mesh read buffer (allocates PSRAM quads). */
    greedy_mesh_init();

    /* Allocate the write buffer for async double-buffered meshing. */
    s_greedy_mesh_write.quads = heap_caps_malloc(sizeof(GreedyQuad) * MAX_GREEDY_QUADS, MALLOC_CAP_SPIRAM);
    if (s_greedy_mesh_write.quads == NULL) {
        ESP_LOGE(TAG, "Failed to allocate greedy mesh write buffer in PSRAM!");
    } else {
        s_greedy_mesh_write.capacity = MAX_GREEDY_QUADS;
        s_greedy_mesh_write.count = 0;
        s_greedy_mesh_write.build_time_us = 0;
        ESP_LOGI(TAG, "Greedy mesh write buffer allocated: %d quads capacity", MAX_GREEDY_QUADS);
    }

    /* Create semaphores for worker task */
    s_worker_sem = xSemaphoreCreateBinary();
    s_worker_done_sem = xSemaphoreCreateBinary();

    /* Semaphore for mesh-ready notification (Core 1 -> Core 0) */
    s_mesh_ready = xSemaphoreCreateBinary();
    if (!s_mesh_ready) {
        ESP_LOGE(TAG, "Failed to create mesh_ready semaphore");
    }

    /* Create worker task pinned to core 1 */
    BaseType_t ret = xTaskCreatePinnedToCore(
        renderer_worker_task,      /* Task function */
        "renderer_worker",         /* Task name */
        12288,                     /* Stack size (12KB: 4KB for mesh mask + headroom) */
        NULL,                      /* Parameters */
        tskIDLE_PRIORITY + 2,      /* Priority (above idle) */
        NULL,                      /* Task handle */
        1                          /* Core 1 */
    );
    if (ret != pdPASS) {
        ESP_LOGE(TAG, "Failed to create worker task on core 1");
    } else {
        ESP_LOGI(TAG, "Worker task created on core 1");
    }
}

void renderer_clear(void)
{
    /* Step 1: Re-fetch back buffer pointer in case buffers were swapped during flush */
    g_fb = display_fb_get();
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
        renderer_invalidate_greedy_mesh();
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
    renderer_invalidate_greedy_mesh();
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

/* -------------------------------------------------------------------------- */
/* Render mode and greedy mesh management                                     */
/* -------------------------------------------------------------------------- */

RenderMode renderer_get_mode(void)
{
    return s_render_mode;
}

void renderer_set_mode(RenderMode mode)
{
    if (mode != s_render_mode) {
        s_render_mode = mode;
        s_greedy_mesh_dirty = true;
        ESP_LOGI(TAG, "Render mode changed to %s", mode == RENDER_MODE_GREEDY ? "GREEDY" : "LEGACY");
    }
}

/* Toggle z-buffer depth testing on/off. */
void renderer_zbuffer_toggle(void)
{
    s_zbuffer_enabled = !s_zbuffer_enabled;
    ESP_LOGI(TAG, "Z-buffer depth testing %s", s_zbuffer_enabled ? "enabled" : "disabled");
}

/* Return true if z-buffer depth testing is currently enabled. */
bool renderer_zbuffer_enabled(void)
{
    return s_zbuffer_enabled;
}

void renderer_invalidate_greedy_mesh(void)
{
    s_greedy_mesh_dirty = true;
}

bool renderer_greedy_mesh_valid(void)
{
    return !s_greedy_mesh_dirty && g_greedy_mesh.count > 0;
}

/* -------------------------------------------------------------------------- */
/* Async greedy meshing API (Step 4)                                         */
/* -------------------------------------------------------------------------- */

/* Build the complete greedy mesh asynchronously on Core 1 (pipelined for next frame).
 * Called by renderer_worker_task after rendering its screen half.
 * Overlaps mesh generation with DMA transfer and next frame's render. */
void renderer_mesh_build_async(void)
{
    if (s_greedy_mesh_write.quads == NULL) {
        ESP_LOGW(TAG, "Mesh write buffer not allocated, skipping async build");
        return;
    }

    int64_t build_start = esp_timer_get_time();

    /* Build all 6 faces into the write buffer for the next frame.
     * Cap meshing to the camera render-distance neighbourhood. */
    int cx = (int)floorf(cam.x);
    int cy = (int)floorf(cam.y);
    int cz = (int)floorf(cam.z);

    /* Clear dirty BEFORE building: an edit made during the build re-sets it
     * and triggers another build instead of being lost. */
    s_greedy_mesh_dirty = false;
    s_mesh_cx = cx; s_mesh_cy = cy; s_mesh_cz = cz;

    greedy_mesh_build_into(&s_greedy_mesh_write, cx, cy, cz,
                           RENDER_DIST + GREEDY_MESH_MARGIN);

    s_mesh_dirty_count++;

    int64_t build_end = esp_timer_get_time();

    ESP_LOGD(TAG, "Core 1 async mesh build (all faces): %d quads in %lld us",
             s_greedy_mesh_write.count, (long long)(build_end - build_start));

    /* Signal Core 0 that the new mesh is ready for next frame. */
    xSemaphoreGive(s_mesh_ready);
}

/* Swap read/write mesh buffers if Core 1 has finished building.
 * Called by Core 0 after DMA flush (non-blocking).
 * Returns true if a swap occurred. */
bool renderer_mesh_swap_if_ready(void)
{
    if (s_mesh_ready == NULL) {
        return false;
    }

    /* Non-blocking check: has Core 1 signaled a new mesh? */
    if (xSemaphoreTake(s_mesh_ready, 0) != pdTRUE) {
        return false;
    }

    /* Ping-pong swap: read buffer <-> write buffer */
    GreedyMesh tmp = g_greedy_mesh;
    g_greedy_mesh = s_greedy_mesh_write;
    s_greedy_mesh_write = tmp;

    s_mesh_swapped = true;
    ESP_LOGD(TAG, "Mesh buffers swapped: read=%d quads, build=%lld us",
             g_greedy_mesh.count, (long long)g_greedy_mesh.build_time_us);
    return true;
}

/* Get the mesh buffer currently being read for rendering (Core 0 + Core 1). */
GreedyMesh *renderer_get_read_mesh(void)
{
    return &g_greedy_mesh;
}

/* Get the mesh buffer currently being written by Core 1. */
GreedyMesh *renderer_get_write_mesh(void)
{
    return &s_greedy_mesh_write;
}

/* Get number of times the mesh has been marked dirty (for stats). */
int renderer_get_dirty_count(void)
{
    return s_mesh_dirty_count;
}

/* Check if buffers were swapped on the last frame (consumes the flag). */
bool renderer_mesh_was_swapped(void)
{
    bool swapped = s_mesh_swapped;
    s_mesh_swapped = false;
    return swapped;
}

/* Check if greedy mesh needs rebuild (dirty flag). */
bool renderer_greedy_mesh_is_dirty(void)
{
    return s_greedy_mesh_dirty;
}
