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

/* FreeRTOS includes for two-core rendering (Step 2) */
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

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

/* Thread-local y-range for clipping (Step 2: two-core) */
static __thread int s_y_min;
static __thread int s_y_max;
static __thread bool s_y_range_init = false;

/* Initialize thread-local y-range */
static inline void init_y_range(void)
{
    if (!s_y_range_init) {
        s_y_min = 0;
        s_y_max = (int)g_lcd_height;
        s_y_range_init = true;
    }
}

/* Set y-range for current thread (called by renderer_render_draw_list_range) */
static inline void set_y_range(int y_min, int y_max)
{
    init_y_range();
    s_y_min = y_min;
    s_y_max = y_max;
}

/* Get y-range for current thread */
static inline void get_y_range(int *y_min, int *y_max)
{
    init_y_range();
    *y_min = s_y_min;
    *y_max = s_y_max;
}

static inline void fb_put_pixel_range(int x, int y, uint16_t color, int y_min, int y_max)
{
    if (x < 0 || x >= SCR_W || y < y_min || y >= y_max) {
        return;
    }
    s_fb[(size_t)y * (size_t)SCR_W + (size_t)x] = SWAP16(color);
}

static inline void fb_put_pixel(int x, int y, uint16_t color)
{
    fb_put_pixel_range(x, y, color, s_y_min, s_y_max);
}

/* -------------------------------------------------------------------------- */
/* Triangle rasterisation (barycentric, painter's order, no z-test)           */
/* -------------------------------------------------------------------------- */

static void fill_triangle_fb_range(int x0, int y0, int x1, int y1, int x2, int y2,
                                   uint16_t color, int y_min, int y_max)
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

static void fill_triangle_fb(int x0, int y0, int x1, int y1, int x2, int y2,
                             uint16_t color)
{
    fill_triangle_fb_range(x0, y0, x1, y1, x2, y2, color, s_y_min, s_y_max);
}

/* -------------------------------------------------------------------------- */
/* Edge outline (black), only walks the on-screen part of the line            */
/* -------------------------------------------------------------------------- */

static void draw_outline_range(int x0, int y0, int x1, int y1, int y_min, int y_max)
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

static void draw_outline(int x0, int y0, int x1, int y1)
{
    draw_outline_range(x0, y0, x1, y1, s_y_min, s_y_max);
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
                               shadedColor, y_min, y_max);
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
/* Step 3: Task Queue for Work-Stealing Rendering                             */
/* -------------------------------------------------------------------------- */

/* Task queue size - power of 2 for fast modulo */
#define TASK_QUEUE_SIZE 1024
#define TASK_QUEUE_MASK (TASK_QUEUE_SIZE - 1)

/* PSRAM-allocated task queue (allocated in render_task_queue_init) */
static RenderTask *s_task_queue = NULL;
static volatile int s_task_head = 0;  /* Producer index (core 0) */
static volatile int s_task_tail = 0;  /* Consumer index (both cores) */
static volatile bool s_task_queue_done = false;  /* All tasks pushed */

void render_task_queue_init(void)
{
    if (s_task_queue == NULL) {
        s_task_queue = heap_caps_malloc(sizeof(RenderTask) * TASK_QUEUE_SIZE, MALLOC_CAP_SPIRAM);
        if (s_task_queue == NULL) {
            ESP_LOGE(TAG, "Failed to allocate task queue in PSRAM!");
        }
    }
    s_task_head = 0;
    s_task_tail = 0;
    s_task_queue_done = false;
}

/* Try to pop a task from the queue. Returns true if task was popped. */
static inline bool task_queue_pop(RenderTask *out_task)
{
    int tail = s_task_tail;
    int head = s_task_head;

    if (tail == head) {
        if (s_task_queue_done) {
            return false;  /* Queue empty and no more tasks coming */
        }
        /* Queue empty but producer may add more - caller should retry */
        return false;
    }

    *out_task = s_task_queue[tail & TASK_QUEUE_MASK];

    /* Memory barrier to ensure task is read before updating tail */
    __sync_synchronize();
    s_task_tail = tail + 1;
    return true;
}

/* Push a batch of tasks to the queue (core 0 only) */
void render_task_queue_push_batch(const RenderTask *tasks, int count)
{
    for (int i = 0; i < count; i++) {
        int head = s_task_head;
        int tail = s_task_tail;

        /* Wait if queue is full */
        while (head - tail >= TASK_QUEUE_SIZE) {
            /* Spin wait - in practice queue should be large enough */
            tail = s_task_tail;
        }

        s_task_queue[head & TASK_QUEUE_MASK] = tasks[i];

        /* Memory barrier to ensure task is written before updating head */
        __sync_synchronize();
        s_task_head = head + 1;
    }

    /* Signal that all tasks have been pushed */
    s_task_queue_done = true;
}

/* Worker task for core 1 - processes tasks from queue (Step 3) */
void renderer_worker_task(void *arg)
{
    while (1) {
        /* Wait for signal from core 0 */
        xSemaphoreTake(s_worker_sem, portMAX_DELAY);

        /* Set thread-local y-range for clipping */
        set_y_range(s_worker_y_min, s_worker_y_max);
        s_fb = display_fb_get();  /* Re-fetch framebuffer */

        /* Process tasks from queue until empty and done */
        while (1) {
            RenderTask task;
            if (task_queue_pop(&task)) {
                draw_voxel_face_range(task.vx, task.vy, task.vz, task.face,
                                      s_worker_y_min, s_worker_y_max);
            } else if (s_task_queue_done) {
                break;  /* Queue empty and no more tasks coming */
            } else {
                /* Queue temporarily empty, yield and retry */
                taskYIELD();
            }
        }

        /* Signal completion to core 0 */
        xSemaphoreGive(s_worker_done_sem);
    }
}

/* Phase A: Build and sort the draw list (core 0) */
void renderer_build_draw_list(void)
{
#ifdef CONFIG_DEBUG_TIMING
    int64_t tm0 = esp_timer_get_time();
#endif
    if (s_fb == NULL || s_zbuf == NULL || g_voxels == NULL) {
        ESP_LOGE(TAG, "Framebuffer or world not allocated");
        s_draw_count = 0;
        return;
    }

    /* Re-fetch framebuffer */
    s_fb = display_fb_get();

    s_draw_count = 0;

    /* Task queue for Step 3 work-stealing - allocate from PSRAM */
    RenderTask *task_batch = heap_caps_malloc(sizeof(RenderTask) * MAX_DRAW_LIST * 6, MALLOC_CAP_SPIRAM);
    if (task_batch == NULL) {
        ESP_LOGE(TAG, "Failed to allocate task_batch in PSRAM!");
        s_draw_count = 0;
        return;
    }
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

    /* Step 3: Sort tasks by distance (far to near for painter's algorithm) */
    if (task_count > 1) {
        /* Simple bubble sort for small arrays - could use qsort with custom comparator */
        for (int i = 0; i < task_count - 1; i++) {
            for (int j = 0; j < task_count - i - 1; j++) {
                if (task_batch[j].dist_sq < task_batch[j + 1].dist_sq) {
                    RenderTask tmp = task_batch[j];
                    task_batch[j] = task_batch[j + 1];
                    task_batch[j + 1] = tmp;
                }
            }
        }
    }

    /* Initialize and push tasks to queue */
    render_task_queue_init();
    render_task_queue_push_batch(task_batch, task_count);

    /* Free the temporary task batch */
    heap_caps_free(task_batch);

#ifdef CONFIG_DEBUG_TIMING
    int64_t tm2 = esp_timer_get_time();
    g_render_stats.buildUs  = tm1 - tm0;
    g_render_stats.sortUs   = tm2 - tm1;
    g_render_stats.voxels   = s_draw_count;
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

/* Process tasks from queue (used by both cores in Step 3) */
void render_task_process_queue(int y_min, int y_max)
{
    set_y_range(y_min, y_max);
    s_fb = display_fb_get();

    while (1) {
        RenderTask task;
        if (task_queue_pop(&task)) {
            draw_voxel_face_range(task.vx, task.vy, task.vz, task.face, y_min, y_max);
        } else if (s_task_queue_done) {
            break;
        } else {
            taskYIELD();
        }
    }
}

void renderer_init(void)
{
    s_fb = display_fb_get();
    s_zbuf = display_zbuf_get();
    ESP_LOGI(TAG, "Renderer init: FB=%p ZBUF=%p", (void *)s_fb, (void *)s_zbuf);

    /* Create semaphores for worker task */
    s_worker_sem = xSemaphoreCreateBinary();
    s_worker_done_sem = xSemaphoreCreateBinary();

    /* Create worker task pinned to core 1 */
    BaseType_t ret = xTaskCreatePinnedToCore(
        renderer_worker_task,      /* Task function */
        "renderer_worker",         /* Task name */
        4096,                      /* Stack size */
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
    s_fb = display_fb_get();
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
