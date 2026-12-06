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
 * Call this when the world changes (block placed/broken) or periodically. */
void greedy_mesh_build(void);

/* Check if a face is exposed (visible) from a given voxel to its neighbor.
 * Considers block type compatibility for merging. */
bool greedy_face_exposed(uint8_t self, uint8_t neighbor);

/* Render the greedy mesh (single-core, for testing). */
void greedy_mesh_render(void);

/* Two-core rendering: render a y-range of the greedy mesh. */
void greedy_mesh_render_range(int y_min, int y_max);

/* Get the current quad count for profiling. */
int greedy_mesh_get_quad_count(void);

/* Reset the greedy mesh (free resources if needed). */
void greedy_mesh_reset(void);

#endif /* _GREEDY_MESHING_H_ */