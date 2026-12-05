#include "world.h"

#include "esp_log.h"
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

uint8_t chunkData[CHUNK_SIZE][CHUNK_SIZE][CHUNK_SIZE];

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
    return (x >= 0 && x < CHUNK_SIZE && y >= 0 && y < CHUNK_SIZE && z >= 0 && z < CHUNK_SIZE);
}

bool is_voxel_solid(int x, int y, int z)
{
    if (!in_chunk_bounds(x, y, z)) {
        return false;
    }
    uint8_t bt = chunkData[x][y][z];
    return bt > 0 && BLOCK_DEFS[bt].solid;
}

uint8_t get_voxel_type(int x, int y, int z)
{
    if (!in_chunk_bounds(x, y, z)) {
        return BLOCK_AIR;
    }
    return chunkData[x][y][z];
}

void set_voxel_type(int x, int y, int z, uint8_t type)
{
    if (!in_chunk_bounds(x, y, z)) {
        return;
    }
    chunkData[x][y][z] = type;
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

void world_generate(void)
{
    memset(chunkData, 0, sizeof(chunkData));
    float freq = 0.15f;
    float amp = 1.0f;

    for (int z = 0; z < CHUNK_SIZE; z++) {
        for (int x = 0; x < CHUNK_SIZE; x++) {
            float nx = (float)x;
            float nz = (float)z;
            float heightNoise = sample_terrain_noise(nx, 0.0f, nz, freq, amp);
            int terrainHeight = 3 + (int)roundf(heightNoise * 2.5f);

            /* Base terrain: stacked layers */
            for (int y = 0; y < CHUNK_SIZE; y++) {
                uint8_t blockType = BLOCK_AIR;
                if (y < 1) {
                    blockType = BLOCK_STONE;          /* Deep bedrock layer */
                } else if (y < terrainHeight) {
                    if (y == terrainHeight - 1) {
                        blockType = BLOCK_GRASS;     /* Top grass */
                    } else if (y >= terrainHeight - 3) {
                        blockType = BLOCK_DIRT;      /* Dirt layer below grass */
                    } else {
                        blockType = BLOCK_STONE;     /* Deep stone */
                    }
                } else {
                    blockType = BLOCK_AIR;
                }
                chunkData[x][y][z] = blockType;
            }
        }
    }

    /* Add a decorative tree, rooted on the actual terrain surface. */
    {
        const int tx = 3, tz = 3;
        int base = 0;
        while (base < CHUNK_SIZE && chunkData[tx][base][tz] != BLOCK_AIR) base++;
        if (base >= 1 && base + 3 < CHUNK_SIZE) {
            chunkData[tx][base][tz]     = BLOCK_WOOD;
            chunkData[tx][base + 1][tz] = BLOCK_WOOD;
            chunkData[tx][base + 2][tz] = BLOCK_LEAF;
            chunkData[tx + 1][base + 2][tz] = BLOCK_LEAF;
            chunkData[tx - 1][base + 2][tz] = BLOCK_LEAF;
            chunkData[tx][base + 3][tz] = BLOCK_LEAF;
        }
    }

    ESP_LOGI(TAG, "Perlin terrain generated across %dx%dx%d chunk",
             CHUNK_SIZE, CHUNK_SIZE, CHUNK_SIZE);
}
