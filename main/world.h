#ifndef _WORLD_H_
#define _WORLD_H_

#include <stdint.h>

/*
 * Voxel world data.
 *
 * Chunk-based voxel world (8x8x8 chunk initially), block definitions,
 * face directions, and face vertex tables.
 * Ported from espcraft.ino.
 */

#define CHUNK_SIZE 8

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

/* Chunk data: [x][y][z] = block type */
extern uint8_t chunkData[CHUNK_SIZE][CHUNK_SIZE][CHUNK_SIZE];

/* Face directions: right(+X), left(-X), top(+Y), bottom(-Y), front(+Z), back(-Z) */
extern const int FACE_DIR[6][3];

/* 4 vertices per face, ordered clockwise when looking at the face from outside. */
extern const float FACE_VERTS[6][4][3];

/* Initialize the voxel world (generate terrain). */
void world_generate(void);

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
