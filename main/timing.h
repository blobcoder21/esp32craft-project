/*
 * timing.h - optional per-stage frame timing (enable CONFIG_DEBUG_TIMING in menuconfig,
 * or just add "#define CONFIG_DEBUG_TIMING 1" above the include to try it quickly).
 * With it off, every macro compiles to nothing.
 */
#pragma once

#ifdef CONFIG_DEBUG_TIMING

#include <stdint.h>
#include "esp_log.h"
#include "esp_timer.h"

struct RenderStats {          /* filled by renderer_render_world() */
    int64_t buildUs, sortUs, rasterUs;
    int voxels, faces;
    /* Async greedy meshing stats (Step 4) */
    int64_t meshBuildUs;      /* Core 1 greedy mesh build duration */
    int64_t dmaUs;            /* DMA framebuffer transfer duration */
    int64_t waitGeomUs;       /* Core 0 waiting for geometry/mesh */
    int dirtyChunks;          /* Number of dirty mesh rebuilds */
};
extern struct RenderStats g_render_stats;

enum { T_INPUT, T_PHYSICS, T_RENDER, T_FLUSH, T_COUNT };

#define TIMING_REPORT_FRAMES 60

static struct {
    int64_t last, acc[T_COUNT], rBuild, rSort, rRaster, wallStart;
    int64_t rMeshBuild, rDma, rWaitGeom;
    int64_t voxels, faces;
    int dirtyChunks;
    int frames;
} s_tm;

/* Call at the top of each frame. */
static inline void timing_frame_begin(void)
{
    s_tm.last = esp_timer_get_time();
    if (s_tm.frames == 0) s_tm.wallStart = s_tm.last;
}

/* Attribute the time since the previous mark to stage `idx`. */
static inline void timing_mark(int idx)
{
    int64_t now = esp_timer_get_time();
    s_tm.acc[idx] += now - s_tm.last;
    s_tm.last = now;
}

/* Call once per frame after the delay. Prints and resets every N frames. */
static inline void timing_frame_end(void)
{
    s_tm.rBuild  += g_render_stats.buildUs;
    s_tm.rSort   += g_render_stats.sortUs;
    s_tm.rRaster += g_render_stats.rasterUs;
    s_tm.rMeshBuild += g_render_stats.meshBuildUs;
    s_tm.rDma    += g_render_stats.dmaUs;
    s_tm.rWaitGeom += g_render_stats.waitGeomUs;
    s_tm.voxels  += g_render_stats.voxels;
    s_tm.faces   += g_render_stats.faces;
    s_tm.dirtyChunks += g_render_stats.dirtyChunks;
    if (++s_tm.frames < TIMING_REPORT_FRAMES) return;

    const double n = (double)s_tm.frames;
    double wallMs = (double)(esp_timer_get_time() - s_tm.wallStart) / 1000.0;
    ESP_LOGI("timing",
             "%.1f fps | input %.2f phys %.2f render %.2f (build %.2f sort %.2f raster %.2f mesh %.2f dma %.2f waitGeom %.2f; %d vox, %d faces, %d dirty) flush %.2f ms",
             1000.0 * n / wallMs,
             s_tm.acc[T_INPUT] / 1000.0 / n, s_tm.acc[T_PHYSICS] / 1000.0 / n,
             s_tm.acc[T_RENDER] / 1000.0 / n,
             s_tm.rBuild / 1000.0 / n, s_tm.rSort / 1000.0 / n, s_tm.rRaster / 1000.0 / n,
             s_tm.rMeshBuild / 1000.0 / n, s_tm.rDma / 1000.0 / n, s_tm.rWaitGeom / 1000.0 / n,
             (int)(s_tm.voxels / s_tm.frames), (int)(s_tm.faces / s_tm.frames),
             (int)(s_tm.dirtyChunks / s_tm.frames),
             s_tm.acc[T_FLUSH] / 1000.0 / n);
    s_tm.frames = 0;
    for (int i = 0; i < T_COUNT; i++) s_tm.acc[i] = 0;
    s_tm.rBuild = s_tm.rSort = s_tm.rRaster = s_tm.voxels = s_tm.faces = 0;
    s_tm.rMeshBuild = s_tm.rDma = s_tm.rWaitGeom = 0;
    s_tm.dirtyChunks = 0;
}

#define TIMING_FRAME_BEGIN() timing_frame_begin()
#define TIMING_MARK(idx)     timing_mark(idx)
#define TIMING_FRAME_END()   timing_frame_end()

#else

#define TIMING_FRAME_BEGIN() ((void)0)
#define TIMING_MARK(idx)     ((void)0)
#define TIMING_FRAME_END()   ((void)0)

#endif
