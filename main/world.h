#ifndef _WORLD_H_
#define _WORLD_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Voxel world data.
 *
 * Single-chunk voxel world (WORLD_X x WORLD_Y x WORLD_Z, lives in PSRAM), block definitions,
 * face directions, and face vertex tables.
 * Ported from espcraft.ino.
 */

/* World size in blocks. Blocks are centred on integer coordinates, so block
 * (x,y,z) spans [x-0.5, x+0.5] etc. Memory = X*Y*Z bytes (128 KiB at 64x32x64). */
#define WORLD_X 64
#define WORLD_Y 32
#define WORLD_Z 64
#define SEA_LEVEL 10   /* y of the (single) water layer */

/* Block types */
#define BLOCK_AIR    0
#define BLOCK_STONE  1
#define BLOCK_DIRT   2
#define BLOCK_GRASS  3
#define BLOCK_WATER  4
#define BLOCK_WOOD   5
#define BLOCK_LEAF   6

#define NUM_BLOCK_TYPES 7

/* Per-block metadata */
struct BlockDef {
    bool     solid;
    uint16_t flatColor;      /* RGB565 fallback color */
    int      texTileX;
    int      texTileY;
};

extern const struct BlockDef BLOCK_DEFS[NUM_BLOCK_TYPES];

/* Voxel storage (x fastest). Use get_voxel_type/set_voxel_type, or
 * voxel_at_unchecked() in hot loops once the coordinates are known in range. */
extern uint8_t *g_voxels;
static inline uint8_t voxel_at_unchecked(int x, int y, int z)
{
    return g_voxels[((size_t)y * WORLD_Z + (size_t)z) * WORLD_X + (size_t)x];
}

/* Face directions: right(+X), left(-X), top(+Y), bottom(-Y), front(+Z), back(-Z) */
extern const int FACE_DIR[6][3];

/* 4 vertices per face, ordered clockwise when looking at the face from outside. */
extern const float FACE_VERTS[6][4][3];

/* Initialize the voxel world (generate terrain). Returns false if allocation failed. */
bool world_generate(void);

/* A free spot above the terrain near the middle of the world. */
void world_get_spawn(float *x, float *y, float *z);

/* Bounds check */
bool in_chunk_bounds(int x, int y, int z);

/* Is the voxel at (x,y,z) solid? */
bool is_voxel_solid(int x, int y, int z);

/* Get block type at (x,y,z) (AIR if out of bounds). */
uint8_t get_voxel_type(int x, int y, int z);

/* Set block type at (x,y,z) (no-op if out of bounds). */
void set_voxel_type(int x, int y, int z, uint8_t type);

/* Get the block definition for a block type. */
const struct BlockDef *get_block_def(uint8_t bt);

#endif /* _WORLD_H_ */
