#ifndef _GREEDY_MESHING_H_
#define _GREEDY_MESHING_H_

#include <stdint.h>
#include <stdbool.h>

#include "world.h"

/*
 * Greedy Meshing for Voxel World
 *
 * Generates merged quads for each face direction, reducing vertex count
 * and rasterization workload compared to per-voxel face generation.
 *
 * Algorithm based on Mikola Lysenko's 0fps.net article:
 * https://0fps.net/2012/06/30/meshing-in-a-minecraft-game/
 */

/* Maximum number of greedy quads. A fully solid 64x32x64 world would need
 * at most 6 quads per face direction per slice = 6 * (32 + 64 + 64) = 960,
 * but with terrain variation and multiple materials, allow generous headroom. */
#define MAX_GREEDY_QUADS 8192

/* Max merged quad extent (voxels) along each axis. Painter's sort by quad
 * centre is only reliable when quads are small relative to their spacing. */
#ifndef GREEDY_MAX_MERGE
#define GREEDY_MAX_MERGE 4
#endif

/* Face directions (matching FACE_DIR in world.h) */
#define FACE_RIGHT  0  /* +X */
#define FACE_LEFT   1  /* -X */
#define FACE_TOP    2  /* +Y */
#define FACE_BOTTOM 3  /* -Y */
#define FACE_FRONT  4  /* +Z */
#define FACE_BACK   5  /* -Z */

/* A merged quad from greedy meshing.
 * Represents a rectangular face on a voxel grid plane. */
typedef struct {
    int x, y, z;           /* Minimum corner (voxel coordinates) */
    int w, h;              /* Width and height in voxels (>= 1) */
    uint8_t face;          /* Face direction 0-5 */
    uint8_t block_type;    /* Block type for color lookup */
    float dist_sq;         /* Distance squared from camera (for sorting) */
} GreedyQuad;

/* Greedy mesh state */
typedef struct {
    GreedyQuad *quads;     /* Dynamically allocated in PSRAM */
    int count;
    int capacity;
    int64_t build_time_us;  /* Meshing time for profiling */
} GreedyMesh;

/* Global greedy mesh instance */
extern GreedyMesh g_greedy_mesh;

/* Initialize the greedy mesh (allocates PSRAM). Returns true on success. */
bool greedy_mesh_init(void);

/* Build the greedy mesh for the entire world.
 * Call this when the world changes (block placed/broken) or periodically.
 * Targets the global g_greedy_mesh (single-buffer legacy path). */
void greedy_mesh_build(void);

/* Build the greedy mesh into a specific mesh buffer (for async double-buffering).
 * Core 1 calls this to build into the back buffer while Core 0 renders from
 * the front buffer. Only voxels within `dist` blocks of (cx, cy, cz) are meshed,
 * capping the mesh to the camera's render-distance neighbourhood.
 * Does not touch the global g_greedy_mesh. */
void greedy_mesh_build_into(GreedyMesh *mesh, int cx, int cy, int cz, int dist);

/* Parallel variant: build only a subset of face directions [face_start, face_end).
 * Used to split work across both cores. Each core must call with disjoint ranges.
 * The mesh->count is updated atomically so both cores can append safely. */
void greedy_mesh_build_into_faces(GreedyMesh *mesh, int cx, int cy, int cz, int dist,
                                  int face_start, int face_end);

/* Recompute every quad's distance from the given camera position and sort the
 * mesh far-to-near for the painter's algorithm.
 *
 * Geometry is camera-independent; only the painter order depends on the camera.
 * Call this on Core 0 once per frame, before either core reads the mesh, so the
 * read buffer is never modified by Core 1 and the sort is never stale. */
void greedy_mesh_resort_for_camera(GreedyMesh *mesh, float cx, float cy, float cz);

/* Check if a face is exposed (visible) from a given voxel to its neighbor.
 * Considers block type compatibility for merging. */
bool greedy_face_exposed(uint8_t self, uint8_t neighbor);

/* Render the greedy mesh (single-core, for testing). */
void greedy_mesh_render(void);

/* Render a specific mesh buffer over a y-range (two-core, async-safe).
 * Core 0 and Core 1 both call this with the read buffer pointer. */
void greedy_mesh_render_mesh(const GreedyMesh *mesh, int y_min, int y_max);

/* Two-core rendering: render a y-range of the global greedy mesh (legacy compat). */
void greedy_mesh_render_range(int y_min, int y_max);

/* Get the current quad count for profiling. */
int greedy_mesh_get_quad_count(void);

/* Reset the greedy mesh (free resources if needed). */
void greedy_mesh_reset(void);

#endif /* _GREEDY_MESHING_H_ */