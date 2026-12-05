#include "world.h"

#include "esp_log.h"
#include "esp_heap_caps.h"
#include "math.h"

#include <string.h>

static const char *TAG = "world";

/* -------------------------------------------------------------------------- */
/* Block definitions                                                          */
/* -------------------------------------------------------------------------- */

const struct BlockDef BLOCK_DEFS[NUM_BLOCK_TYPES] = {
    /* BLOCK_AIR    */ { false, 0x0000, 0, 0 },
    /* BLOCK_STONE  */ { true,  0x7BCF, 1, 1 },   /* gray-blue */
    /* BLOCK_DIRT   */ { true,  0xA52A, 2, 2 },   /* brown */
    /* BLOCK_GRASS  */ { true,  0x07E0, 3, 3 },   /* green */
    /* BLOCK_WATER  */ { false, 0x001F, 4, 4 },   /* blue */
    /* BLOCK_WOOD   */ { true,  0x8B45, 5, 5 },   /* wood brown */
    /* BLOCK_LEAF   */ { true,  0x2D50, 6, 6 },   /* dark green */
};

/* -------------------------------------------------------------------------- */
/* Chunk data                                                                 */
/* -------------------------------------------------------------------------- */

uint8_t *g_voxels = NULL;

/* -------------------------------------------------------------------------- */
/* Face directions                                                            */
/* -------------------------------------------------------------------------- */

const int FACE_DIR[6][3] = {
    { 1,  0,  0}, { -1,  0,  0},
    { 0,  1,  0}, { 0, -1,  0},
    { 0,  0,  1}, { 0,  0, -1}
};

/* 4 vertices per face, ordered clockwise when looking at the face from outside. */
const float FACE_VERTS[6][4][3] = {
    /* Right (+X) */
    {{ 0.5f, -0.5f, -0.5f}, { 0.5f, -0.5f,  0.5f}, { 0.5f,  0.5f,  0.5f}, { 0.5f,  0.5f, -0.5f}},
    /* Left (-X) */
    {{-0.5f, -0.5f,  0.5f}, {-0.5f, -0.5f, -0.5f}, {-0.5f,  0.5f, -0.5f}, {-0.5f,  0.5f,  0.5f}},
    /* Top (+Y) */
    {{-0.5f,  0.5f, -0.5f}, { 0.5f,  0.5f, -0.5f}, { 0.5f,  0.5f,  0.5f}, {-0.5f,  0.5f,  0.5f}},
    /* Bottom (-Y) */
    {{-0.5f, -0.5f,  0.5f}, { 0.5f, -0.5f,  0.5f}, { 0.5f, -0.5f, -0.5f}, {-0.5f, -0.5f, -0.5f}},
    /* Front (+Z) */
    {{-0.5f, -0.5f,  0.5f}, { 0.5f, -0.5f,  0.5f}, { 0.5f,  0.5f,  0.5f}, {-0.5f,  0.5f,  0.5f}},
    /* Back (-Z) */
    {{ 0.5f, -0.5f, -0.5f}, {-0.5f, -0.5f, -0.5f}, {-0.5f,  0.5f, -0.5f}, { 0.5f,  0.5f, -0.5f}},
};

/* -------------------------------------------------------------------------- */
/* World accessors                                                            */
/* -------------------------------------------------------------------------- */

bool in_chunk_bounds(int x, int y, int z)
{
    return (x >= 0 && x < WORLD_X && y >= 0 && y < WORLD_Y && z >= 0 && z < WORLD_Z);
}

bool is_voxel_solid(int x, int y, int z)
{
    if (!in_chunk_bounds(x, y, z)) {
        return false;
    }
    uint8_t bt = voxel_at_unchecked(x, y, z);
    return bt > 0 && BLOCK_DEFS[bt].solid;
}

uint8_t get_voxel_type(int x, int y, int z)
{
    if (!in_chunk_bounds(x, y, z)) {
        return BLOCK_AIR;
    }
    return voxel_at_unchecked(x, y, z);
}

void set_voxel_type(int x, int y, int z, uint8_t type)
{
    if (!in_chunk_bounds(x, y, z)) {
        return;
    }
    g_voxels[((size_t)y * WORLD_Z + (size_t)z) * WORLD_X + (size_t)x] = type;
}

const struct BlockDef *get_block_def(uint8_t bt)
{
    if (bt >= NUM_BLOCK_TYPES) {
        return &BLOCK_DEFS[BLOCK_AIR];
    }
    return &BLOCK_DEFS[bt];
}

/* -------------------------------------------------------------------------- */
/* Perlin noise (for terrain generation)                                      */
/* -------------------------------------------------------------------------- */

static const int PERM[256] = {
    151,160,137,91,90,15,131,13,201,95,96,53,194,233,7,225,
    140,36,103,30,69,142,8,99,37,240,21,10,23,190,6,148,
    247,120,234,75,0,26,197,62,94,252,219,203,117,35,11,32,
    57,177,33,88,237,149,56,87,174,20,125,136,171,168,68,175,
    74,165,71,134,139,48,27,166,77,146,158,231,83,111,229,
    122,60,211,133,230,220,105,92,41,55,46,245,40,244,
    102,143,54,65,25,63,161,1,216,80,73,209,76,132,187,208,
    89,18,169,200,196,135,130,116,188,159,86,164,100,109,
    198,173,186,3,64,52,217,226,250,124,123,5,202,38,
    147,118,126,255,82,85,212,207,206,59,227,47,16,58,17,
    182,189,28,42,223,183,170,213,119,248,152,2,44,
    154,163,70,221,153,101,155,167,43,172,9,129,22,39,
    253,19,98,108,110,79,113,224,232,178,185,112,104,218,
    246,97,228,251,34,242,193,238,210,144,12,191,179,162,
    241,81,51,145,235,249,14,239,107,49,192,214,31,181,
    199,106,157,184,84,204,176,115,121,50,45,127,4,150,254,
    138,236,205,93,222,114,67,29,24,72,243,141,128,195,78,
    66,215,61,156,180
};

static float fade(float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); }
static float lerp_float(float t, float a, float b) { return a + t * (b - a); }
static float grad(int hash, float x, float y, float z)
{
    int h = hash & 15;
    float u = h < 8 ? x : y;
    float v = h < 4 ? y : (h == 12 || h == 14 ? x : z);
    return ((h & 1) == 0 ? u : -u) + ((h & 2) == 0 ? v : -v);
}

static float perlin3d(float x, float y, float z)
{
    int X = (int)floorf(x) & 255;
    int Y = (int)floorf(y) & 255;
    int Z = (int)floorf(z) & 255;
    x -= floorf(x); y -= floorf(y); z -= floorf(z);
    float u = fade(x); float v = fade(y); float w = fade(z);
    int A = (PERM[X] + Y) & 255; int AA = (PERM[A] + Z) & 255; int AB = (PERM[(A + 1) & 255] + Z) & 255;
    int B = (PERM[(X + 1) & 255] + Y) & 255; int BA = (PERM[B] + Z) & 255; int BB = (PERM[(B + 1) & 255] + Z) & 255;
    return lerp_float(w, lerp_float(v, lerp_float(u, grad(PERM[AA & 255], x, y, z),
        grad(PERM[BA & 255], x - 1, y, z)),
        lerp_float(u, grad(PERM[AB & 255], x, y - 1, z),
        grad(PERM[BB & 255], x - 1, y - 1, z))),
        lerp_float(v, lerp_float(u, grad(PERM[(AA + 1) & 255], x, y, z - 1),
        grad(PERM[(BA + 1) & 255], x - 1, y, z - 1)),
        lerp_float(u, grad(PERM[(AB + 1) & 255], x, y - 1, z - 1),
        grad(PERM[(BB + 1) & 255], x - 1, y - 1, z - 1))));
}

static float sample_terrain_noise(float x, float y, float z, float freq, float amp)
{
    float n = 0.0f;
    n += amp * perlin3d(x * freq, y * freq, z * freq);
    n += (amp / 2.0f) * perlin3d(x * freq * 2.5f, y * freq * 2.5f, z * freq * 2.5f);
    n += (amp / 4.0f) * perlin3d(x * freq * 4.0f, y * freq * 4.0f, z * freq * 4.0f);
    return n;
}

/* -------------------------------------------------------------------------- */
/* World generation                                                           */
/* -------------------------------------------------------------------------- */

/* Terrain height (number of solid layers) for a column. */
static int column_height(int x, int z)
{
    float n = sample_terrain_noise((float)x + 0.37f, 0.0f, (float)z + 0.71f, 0.045f, 1.0f);
    int h = 13 + (int)roundf(n * 6.0f);
    if (h < 3) h = 3;
    if (h > WORLD_Y - 8) h = WORLD_Y - 8;   /* leave headroom for trees */
    return h;
}

/* Cheap deterministic hash for tree placement. */
static uint32_t hash2(int x, int z)
{
    uint32_t h = (uint32_t)x * 374761393u + (uint32_t)z * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

static void place_tree(int x, int base, int z)
{
    int trunk = 3 + (int)(hash2(z, x) % 2u);          /* 3-4 logs */
    for (int i = 0; i < trunk; i++) set_voxel_type(x, base + i, z, BLOCK_WOOD);
    int top = base + trunk;
    /* Wide layer just under the top, narrow cap above. */
    for (int dz = -1; dz <= 1; dz++)
        for (int dx = -1; dx <= 1; dx++)
            if (dx || dz) set_voxel_type(x + dx, top - 1, z + dz, BLOCK_LEAF);
    set_voxel_type(x, top, z, BLOCK_LEAF);
    set_voxel_type(x + 1, top, z, BLOCK_LEAF);
    set_voxel_type(x - 1, top, z, BLOCK_LEAF);
    set_voxel_type(x, top, z + 1, BLOCK_LEAF);
    set_voxel_type(x, top, z - 1, BLOCK_LEAF);
    set_voxel_type(x, top + 1, z, BLOCK_LEAF);
}

bool world_generate(void)
{
    const size_t bytes = (size_t)WORLD_X * WORLD_Y * WORLD_Z;
    if (g_voxels == NULL) {
        g_voxels = (uint8_t *)heap_caps_calloc(1, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (g_voxels == NULL) {
            g_voxels = (uint8_t *)heap_caps_calloc(1, bytes, MALLOC_CAP_8BIT);
        }
        if (g_voxels == NULL) {
            ESP_LOGE(TAG, "World allocation failed (%u bytes)", (unsigned)bytes);
            return false;
        }
    } else {
        memset(g_voxels, 0, bytes);
    }

    static uint8_t heightMap[WORLD_X][WORLD_Z];

    for (int z = 0; z < WORLD_Z; z++) {
        for (int x = 0; x < WORLD_X; x++) {
            int h = column_height(x, z);
            heightMap[x][z] = (uint8_t)h;
            for (int y = 0; y < h; y++) {
                uint8_t bt;
                if (y == 0)               bt = BLOCK_STONE;   /* bedrock */
                else if (y == h - 1)      bt = BLOCK_GRASS;
                else if (y >= h - 4)      bt = BLOCK_DIRT;
                else                      bt = BLOCK_STONE;
                set_voxel_type(x, y, z, bt);
            }
            /* One water layer where terrain dips below sea level. */
            if (h <= SEA_LEVEL) {
                set_voxel_type(x, SEA_LEVEL, z, BLOCK_WATER);
            }
        }
    }

    /* Trees: roughly one per 7x7 cell, jittered, only on dry grass. */
    for (int cz = 0; cz < WORLD_Z; cz += 7) {
        for (int cx = 0; cx < WORLD_X; cx += 7) {
            uint32_t h = hash2(cx, cz);
            if ((h & 3u) == 0) continue;                       /* some empty cells */
            int x = cx + (int)((h >> 4) % 7u);
            int z = cz + (int)((h >> 9) % 7u);
            if (x < 2 || z < 2 || x >= WORLD_X - 2 || z >= WORLD_Z - 2) continue;
            int top = heightMap[x][z];
            if (top <= SEA_LEVEL + 1) continue;                /* not on beaches/water */
            place_tree(x, top, z);
        }
    }

    ESP_LOGI(TAG, "World generated: %dx%dx%d (%u KiB)", WORLD_X, WORLD_Y, WORLD_Z,
             (unsigned)(bytes / 1024));
    return true;
}

void world_get_spawn(float *x, float *y, float *z)
{
    int cx = WORLD_X / 2, cz = WORLD_Z / 2;
    int top = 0;
    for (int yy = WORLD_Y - 1; yy >= 0; yy--) {
        if (is_voxel_solid(cx, yy, cz)) { top = yy; break; }
    }
    *x = (float)cx;
    *z = (float)cz;
    *y = (float)top + 0.5f + 2.0f;   /* top face + a little air */
}
