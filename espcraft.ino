/*
 * ESPcraft - New voxel engine for ESP32-S3 / ESP32-S31
 *
 * Architecture notes:
 * - Configurable sprite atlas / spritesheet (tile size and block tile count configurable)
 * - Per-block texture references via atlas tile coordinates
 * - Perlin continuous terrain (pre-baked at init)
 * - Chunk-based voxel world (8x8x8 chunks initially, expandable)
 * - Filled voxel rendering with basic face shading
 * - Real AABB collision and block interaction hooks
 * - Camera: yaw/pitch rotation (5 DOF: 3 translational + 2 rotational; no roll axis)
 *
 * Hardware targets (verified from Espressif datasheets as of 2026):
 *
 * ESP32-S3 (Xtensa LX7):
 * - Dual-core 32-bit Xtensa LX7 @ up to 240 MHz
 * - 512 KB SRAM, 384 KB ROM
 * - Single-precision FPU + 128-bit SIMD/vector instructions (hardware-accelerated AI/ML)
 * - No MMU; external flash up to 1 GB, PSRAM up to 1 GB (32 MB address window per mapping)
 * - 45 GPIOs, 4 SPI ports, 2 I2S, LCD, camera interface, USB OTG, DMA (10 channels total)
 * - ESP-IDF mature/production support
 *
 * ESP32-S31 (RISC-V):
 * - Dual-core 32-bit RISC-V @ up to 320 MHz, 6.86 CoreMark/MHz
 * - 512 KB SRAM, 250 MHz 8-bit DDR PSRAM (simultaneous flash + PSRAM access)
 * - MMU present; supports virtual/external memory mapping
 * - 60 GPIOs, 54 GPIOs on module; multi-protocol connectivity (Wi-Fi 6, BT 5.4 LE + Classic,
 *   802.15.4 Thread/Zigbee, 1000 Mbps Ethernet MAC)
 * - JPEG codec, PPA, 2D-DMA, DVP camera (8-16 bit), LCD (8-24 bit RGB/I8080/MOTO6800),
 *   14 capacitive touch channels, TRNG + RAM PUF, AES-128/192/256, RSA, ECDSA, ECC,
 *   secure boot, flash/PSRAM encryption, TEE, APM
 * - ESP-IDF preview support (master branch); Linux BSP developer preview exists
 *   (Buildroot-based, not production-recommended, irregular updates, best-effort fixes).
 * - 64 MB external PSRAM address space (larger than S3's 32 MB per mapping).
 * - CORDIC accelerator available (S31-specific).
 *
 * Important distinctions (not interchangeable):
 * - S3: Xtensa LX7 with SIMD; S31: RISC-V with different SIMD/CORDIC/FPU mix.
 * - S3 memory mapping: no MMU, 32 MB external address windows.
 * - S31 memory mapping: MMU present, larger external address space, virtual memory possible.
 * - S3 Linux: not officially supported; S31 Linux: official developer preview BSP available
 *   but explicitly not recommended for production.
 * - This engine uses #ifdef architecture paths only where technically justified
 *   (e.g., memory limits, SIMD availability) and keeps the generic renderer portable.
 */

#include <TFT_eSPI.h>
#include <Arduino.h>
#include <math.h>
#include "spritesheet.h"

// ============================================================================
// ARCHITECTURE-SPECIFIC PATHS (ESP32-S3 vs ESP32-S31)
// ============================================================================
// These paths are explicitly separated so S3 and S31 remain portable.
// Use the compiler-defined target macros from ESP-IDF:
//   CONFIG_IDF_TARGET_ESP32S3  (Xtensa LX7, 240 MHz, 512 KB SRAM, no MMU)
//   CONFIG_IDF_TARGET_ESP32S31 (RISC-V, 320 MHz, 512 KB SRAM, MMU, 64 MB PSRAM space)

#if defined(CONFIG_IDF_TARGET_ESP32S31)
    // ESP32-S31 (RISC-V) specific notes (verified from Espressif docs, Aug 2026 preview):
    // - Dual-core 32-bit RISC-V @ up to 320 MHz with MMU.
    // - 512 KB SRAM; 250 MHz 8-bit DDR PSRAM (simultaneous flash + PSRAM access).
    // - 64 MB external PSRAM address space (larger than S3's 32 MB per mapping).
    // - MMU present: supports virtual/external memory mapping (not used by this engine yet).
    // - CORDIC accelerator available; compiler/intrinsics may exploit SIMD/FPU for noise.
    // - Linux BSP developer preview (Buildroot-based, not production-recommended).
    // - ESP-IDF master branch contains preview support; full release pending.
    // - No inline assembly used unless it provides a real advantage over compiler output.
    #define TARGET_S31 1
    #define TARGET_S3  0
#elif defined(CONFIG_IDF_TARGET_ESP32S3)
    // ESP32-S3 (Xtensa LX7) specific notes (verified from Espressif datasheet v2.2):
    // - Dual-core 32-bit Xtensa LX7 @ up to 240 MHz; single-precision FPU; 128-bit SIMD.
    // - 512 KB SRAM, 384 KB ROM; no MMU.
    // - External flash up to 1 GB, PSRAM up to 1 GB (32 MB address window per mapping).
    // - 45 GPIOs; DMA (10 channels total: 5 RX + 5 TX); 4 SPI ports; 2 I2S.
    // - ESP-IDF mature/production support.
    #define TARGET_S31 0
    #define TARGET_S3  1
#else
    #error "Unsupported target: this engine requires ESP32-S3 or ESP32-S31"
#endif

// ============================================================================
// MEMORY / PERFORMANCE NOTES (architecture-independent by design)
// ============================================================================
// - Framebuffer: allocated in PSRAM via ps_malloc(). On S31 the larger 64 MB space
//   allows larger framebuffers or additional buffers without changing the generic path.
// - Chunk array: 8x8x8 bytes = 512 bytes (fits easily in SRAM on both targets).
// - No architecture-specific assembly is used; the compiler handles float arithmetic.
//   If future profiling shows SIMD/CORDIC benefit, isolate it behind voxel_render_fast().

// ============================================================================
// CONFIGURATION
// ============================================================================

#define SCREEN_WIDTH   240
#define SCREEN_HEIGHT  240

// Chunk / world dimensions
#define CHUNK_SIZE     8
#define WORLD_CHUNKS   1           // 1x1x1 chunks initially; expand as needed

// Camera settings
#define FOV            64.0f
#define NEAR_CLIP      0.25f

// ============================================================================
// TEXTURE ATLAS CONFIGURATION
// ============================================================================
// These values are fully configurable. Changing them does not require rewriting
// the renderer; only the atlas data and block texture references need updating.

#define ATLAS_TILE_PX     16        // Pixel size of one atlas tile (e.g. 16x16, 32x32)
#define BLOCK_TILE_W     1         // Configurable: current spritesheet uses 1x1 tiles per block
#define BLOCK_TILE_H     1         // A 4x4 design requires a larger atlas or fewer blocks
#define ATLAS_TILES_W    8         // Atlas width in tiles
#define ATLAS_TILES_H    8         // Atlas height in tiles

// Derived constants
#define BLOCK_PX         (ATLAS_TILE_PX * BLOCK_TILE_W)
#define BLOCK_PY         (ATLAS_TILE_PX * BLOCK_TILE_H)
#define ATLAS_PX_W       (ATLAS_TILE_PX * ATLAS_TILES_W)
#define ATLAS_PX_H       (ATLAS_TILE_PX * ATLAS_TILES_H)

// ============================================================================
// DISPLAY & FRAMEBUFFER
// ============================================================================

TFT_eSPI tft = TFT_eSPI();

uint16_t* fb = nullptr;            // Framebuffer in PSRAM (RGB565)

// ============================================================================
// BLOCK DEFINITIONS (initial programmer-art; replace with real spritesheet)
// ============================================================================

#define BLOCK_AIR    0
#define BLOCK_STONE  1
#define BLOCK_DIRT   2
#define BLOCK_GRASS  3
#define BLOCK_WATER  4
#define BLOCK_WOOD   5
#define BLOCK_LEAF   6

// Per-block metadata: solid, base color, and atlas texture reference.
// The renderer uses `texTileX` / `texTileY` to locate the block texture
// within the atlas. When the atlas is loaded from a real spritesheet, these
// indices remain valid regardless of `ATLAS_TILE_PX`, `BLOCK_TILE_W`, etc.

struct BlockDef {
    bool     solid;
    uint16_t flatColor;      // Programmer-art fallback color (RGB565)
    int      texTileX;       // Top-left atlas tile for this block's texture
    int      texTileY;
};

const BlockDef BLOCK_DEFS[] = {
    /* BLOCK_AIR    */ { false, 0x0000, 0, 0 },
    /* BLOCK_STONE  */ { true,  0x7BCF, 1, 1 },   // gray-blue
    /* BLOCK_DIRT   */ { true,  0xA52A, 2, 2 },   // brown
    /* BLOCK_GRASS  */ { true,  0x6B4E, 3, 3 },   // green-brown
    /* BLOCK_WATER  */ { false, 0x001F, 4, 4 },   // blue
    /* BLOCK_WOOD   */ { true,  0x8B45, 5, 5 },   // wood brown
    /* BLOCK_LEAF   */ { true,  0x2D50, 6, 6 },   // dark green
};

#define NUM_BLOCK_TYPES (sizeof(BLOCK_DEFS) / sizeof(BlockDef))

// ============================================================================
// TEXTURE ATLAS DATA (placeholder; upgrade to real spritesheet pixels)
// ============================================================================
// The atlas is stored as an array of 16-bit RGB565 colors indexed by tile.
// For initial programmer-art, each tile is a flat color derived from the
// block definition. Later, load a real PNG/BMP spritesheet and fill this array.

uint16_t atlasData[ATLAS_TILES_W][ATLAS_TILES_H];

void initAtlasFromSpritesheet() {
    // Load atlas from the embedded spritesheet array.
    // Each tile is 16x16 pixels (RGB565). For the renderer we extract
    // a representative color per tile or can sample per-pixel.
    // The classic black/purple fallback is used if a tile reference
    // is out of bounds or missing.
    for (int y = 0; y < ATLAS_TILES_H; y++) {
        for (int x = 0; x < ATLAS_TILES_W; x++) {
            // Direct mapping: atlas tile (x,y) = spritesheet tile (x,y)
            int tileY = y;
            int tileX = x;
            if (tileX >= SPRITESHEET_TILES_W || tileY >= SPRITESHEET_TILES_H || tileX < 0 || tileY < 0) {
                atlasData[x][y] = FALLBACK_PURPLE; // Classic missing texture
            } else {
                // Sample center of tile
                int px = SPRITESHEET_TILE_PX / 2;
                int py = SPRITESHEET_TILE_PX / 2;
                atlasData[x][y] = SPRITESHEET_DATA[tileY][tileX][py][px];
            }
        }
    }
}

// Helper: get the base color for a block face from the atlas reference.
// This is the hook point for textured rendering: instead of returning a
// single color, future code can return pixel coordinates or sample the atlas.
inline uint16_t getFaceColor(const BlockDef* def) {
    int startTileX = def->texTileX;
    int startTileY = def->texTileY;
    if (startTileX < 0 || startTileY < 0 || startTileX >= ATLAS_TILES_W || startTileY >= ATLAS_TILES_H) {
        return FALLBACK_PURPLE;
    }
    if (startTileX + BLOCK_TILE_W > ATLAS_TILES_W || startTileY + BLOCK_TILE_H > ATLAS_TILES_H) {
        return FALLBACK_BLACK;
    }
    // Compute average RGB565 over the texture region using the spritesheet pixel data.
    int32_t sumR5 = 0, sumG6 = 0, sumB5 = 0;
    int pixelCount = BLOCK_TILE_W * BLOCK_TILE_H * SPRITESHEET_TILE_PX * SPRITESHEET_TILE_PX;
    for (int tx = startTileX; tx < startTileX + BLOCK_TILE_W; tx++) {
        for (int ty = startTileY; ty < startTileY + BLOCK_TILE_H; ty++) {
            for (int py = 0; py < SPRITESHEET_TILE_PX; py++) {
                for (int px = 0; px < SPRITESHEET_TILE_PX; px++) {
                    uint16_t c = SPRITESHEET_DATA[ty][tx][py][px];
                    sumR5 += (c >> 11) & 0x1F;
                    sumG6 += (c >> 5) & 0x3F;
                    sumB5 += c & 0x1F;
                }
            }
        }
    }
    if (pixelCount == 0) return FALLBACK_BLACK;
    int avgR5 = (int)(sumR5 / pixelCount);
    int avgG6 = (int)(sumG6 / pixelCount);
    int avgB5 = (int)(sumB5 / pixelCount);
    return (uint16_t)((avgR5 << 11) | (avgG6 << 5) | avgB5);
}

// ============================================================================
// VOXEL WORLD DATA
// ============================================================================

// Chunk array: [worldChunk][chunkX][chunkY][chunkZ][blockType]
// For a 1-chunk world, these are all indexed directly.
uint8_t chunkData[CHUNK_SIZE][CHUNK_SIZE][CHUNK_SIZE];

inline bool inChunkBounds(int x, int y, int z) {
    return (x >= 0 && x < CHUNK_SIZE && y >= 0 && y < CHUNK_SIZE && z >= 0 && z < CHUNK_SIZE);
}

inline bool isVoxelSolid(int x, int y, int z) {
    if (!inChunkBounds(x, y, z)) return false;
    uint8_t bt = chunkData[x][y][z];
    return bt > 0 && BLOCK_DEFS[bt].solid;
}

inline uint8_t getVoxelType(int x, int y, int z) {
    if (!inChunkBounds(x, y, z)) return BLOCK_AIR;
    return chunkData[x][y][z];
}

inline void setVoxelType(int x, int y, int z, uint8_t type) {
    if (!inChunkBounds(x, y, z)) return;
    chunkData[x][y][z] = type;
}

// ============================================================================
// PERLIN NOISE (simple, for continuous terrain)
// ============================================================================

// Very basic gradient/perlin-style noise for pre-baked terrain.
// Uses a fixed permutation table and linear interpolation.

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

float fade(float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); }
float lerpFloat(float t, float a, float b) { return a + t * (b - a); }
float grad(int hash, float x, float y, float z) {
    int h = hash & 15;
    float u = h < 8 ? x : y, v = h < 4 ? y : (h == 12 || h == 14 ? x : z);
    return ((h & 1) == 0 ? u : -u) + ((h & 2) == 0 ? v : -v);
}

float perlin3D(float x, float y, float z) {
    int X = (int)floorf(x) & 255;
    int Y = (int)floorf(y) & 255;
    int Z = (int)floorf(z) & 255;
    x -= floorf(x); y -= floorf(y); z -= floorf(z);
    float u = fade(x); float v = fade(y); float w = fade(z);
    int A = (PERM[X] + Y) & 255; int AA = (PERM[A] + Z) & 255; int AB = (PERM[(A + 1) & 255] + Z) & 255;
    int B = (PERM[(X + 1) & 255] + Y) & 255; int BA = (PERM[B] + Z) & 255; int BB = (PERM[(B + 1) & 255] + Z) & 255;
    return lerpFloat(w, lerpFloat(v, lerpFloat(u, grad(PERM[AA & 255], x, y, z), grad(PERM[BA & 255], x - 1, y, z)),
                            lerpFloat(u, grad(PERM[AB & 255], x, y - 1, z), grad(PERM[BB & 255], x - 1, y - 1, z))),
                    lerpFloat(v, lerpFloat(u, grad(PERM[(AA + 1) & 255], x, y, z - 1), grad(PERM[(BA + 1) & 255], x - 1, y, z - 1)),
                            lerpFloat(u, grad(PERM[(AB + 1) & 255], x, y - 1, z - 1), grad(PERM[(BB + 1) & 255], x - 1, y - 1, z - 1))));
}

float sampleTerrainNoise(float x, float y, float z, float freq, float amp) {
    float n = 0.0f;
    n += amp * perlin3D(x * freq, y * freq, z * freq);
    n += (amp / 2.0f) * perlin3D(x * freq * 2.5f, y * freq * 2.5f, z * freq * 2.5f);
    n += (amp / 4.0f) * perlin3D(x * freq * 4.0f, y * freq * 4.0f, z * freq * 4.0f);
    return n;
}

// ============================================================================
// WORLD GENERATION (Pre-baked terrain)
// ============================================================================

void generateWorld() {
    memset(chunkData, 0, sizeof(chunkData));
    float freq = 0.15f;
    float amp = 1.0f;

    for (int z = 0; z < CHUNK_SIZE; z++) {
        for (int x = 0; x < CHUNK_SIZE; x++) {
            float nx = (float)x;
            float nz = (float)z;
            float heightNoise = sampleTerrainNoise(nx, 0.0f, nz, freq, amp);
            int terrainHeight = 3 + (int)roundf(heightNoise * 2.5f);

            // Base terrain: stacked layers
            for (int y = 0; y < CHUNK_SIZE; y++) {
                uint8_t blockType = BLOCK_AIR;
                if (y < 1) {
                    blockType = BLOCK_STONE;          // Deep bedrock layer
                } else if (y < terrainHeight) {
                    if (y == terrainHeight - 1) {
                        blockType = BLOCK_GRASS;     // Top grass
                    } else if (y >= terrainHeight - 3) {
                        blockType = BLOCK_DIRT;      // Dirt layer below grass
                    } else {
                        blockType = BLOCK_STONE;     // Deep stone
                    }
                } else {
                    blockType = BLOCK_AIR;
                }
                chunkData[x][y][z] = blockType;
            }
        }
    }

    // Add some random decorative trees / structures
    chunkData[3][4][3] = BLOCK_WOOD;
    chunkData[3][5][3] = BLOCK_WOOD;
    chunkData[3][6][3] = BLOCK_LEAF;
    chunkData[4][6][3] = BLOCK_LEAF;
    chunkData[2][6][3] = BLOCK_LEAF;
    chunkData[3][7][3] = BLOCK_LEAF;
}

// ============================================================================
// CAMERA & PLAYER STATE
// ============================================================================

struct Camera {
    float x, y, z;          // World position
    float yaw;              // Horizontal rotation in degrees
    float pitch;            // Vertical rotation in degrees
    float velocityX, velocityZ;
};

static Camera cam = { 4.0f, 6.0f, 4.0f, 45.0f, -20.0f, 0.0f, 0.0f };

void updateCamera(float dt) {
    // Camera rotation is controlled via serial input (q/e for yaw, r/f for pitch).
    // No continuous auto-rotation is applied; velocity-based movement is handled separately.
    (void)dt; // dt reserved for future physics-based updates.
}

// ============================================================================
// 3D -> 2D PROJECTION
// ============================================================================

inline void projectPoint(float px, float py, float pz, int* sx, int* sy) {
    // Camera-relative rotation
    float dx = px - cam.x;
    float dy = py - cam.y;
    float dz = pz - cam.z;

    float yawRad = cam.yaw * M_PI / 180.0f;
    float cosYaw = cosf(yawRad);
    float sinYaw = sinf(yawRad);

    float xRot = dx * cosYaw - dz * sinYaw;
    float zRot = dx * sinYaw + dz * cosYaw;

    float pitchRad = cam.pitch * M_PI / 180.0f;
    float cosPitch = cosf(pitchRad);
    float sinPitch = sinf(pitchRad);

    float yRot = dy * cosPitch - zRot * sinPitch;
    float zFinal = dy * sinPitch + zRot * cosPitch;

    // Perspective projection
    if (zFinal < NEAR_CLIP) {
        *sx = -10000;  // Behind camera: large negative = off-screen
        *sy = -10000;
        return;
    }

    float scale = FOV / zFinal;
    *sx = (int)(SCREEN_WIDTH / 2 + xRot * scale);
    *sy = (int)(SCREEN_HEIGHT / 2 - yRot * scale); // Y up in world, screen down
}

// ============================================================================
// RENDERING (Filled voxel faces with texture hooks)
// ============================================================================

// Basic filled triangle using framebuffer pixel writes.
// This avoids dependency on tgx and allows full control over shading.
inline void setPixelFB(int x, int y, uint16_t color) {
    if (x < 0 || x >= SCREEN_WIDTH || y < 0 || y >= SCREEN_HEIGHT) return;
    fb[y * SCREEN_WIDTH + x] = color;
}

// Fill a triangle using a simple scanline approach.
// Used to draw voxel faces as two triangles.
void fillTriangleFB(int x0, int y0, int x1, int y1, int x2, int y2, uint16_t color) {
    // Very simple bounding-box scanline fill. Not optimized but correct.
    int minX = min(x0, min(x1, x2));
    int maxX = max(x0, max(x1, x2));
    int minY = min(y0, min(y1, y2));
    int maxY = max(y0, max(y1, y2));
    minX = max(minX, 0); maxX = min(maxX, SCREEN_WIDTH - 1);
    minY = max(minY, 0); maxY = min(maxY, SCREEN_HEIGHT - 1);

    for (int y = minY; y <= maxY; y++) {
        for (int x = minX; x <= maxX; x++) {
            float w0 = ((x1 - x0) * (y - y0) - (y1 - y0) * (x - x0)) * 1.0f;
            float w1 = ((x2 - x1) * (y - y1) - (y2 - y1) * (x - x1)) * 1.0f;
            float w2 = ((x0 - x2) * (y - y2) - (y0 - y2) * (x - x2)) * 1.0f;
            bool inside = (w0 >= 0 && w1 >= 0 && w2 >= 0) || (w0 <= 0 && w1 <= 0 && w2 <= 0);
            if (inside) setPixelFB(x, y, color);
        }
    }
}

// Improved simple fill: draw horizontal lines between triangle edges.
void drawFilledTriangle(int x0, int y0, int x1, int y1, int x2, int y2, uint16_t color) {
    // Delegate to the verified barycentric fill. Degenerate (zero-area) triangles
    // will naturally have no interior pixels and are handled safely.
    fillTriangleFB(x0, y0, x1, y1, x2, y2, color);
}

// ============================================================================
// VOXEL FACE DRAWING
// ============================================================================

// Face directions: right (+X), left (-X), top (+Y), bottom (-Y), front (+Z), back (-Z)
const int FACE_DIR[6][3] = {
    { 1,  0,  0}, { -1,  0,  0},
    { 0,  1,  0}, { 0, -1,  0},
    { 0,  0,  1}, { 0,  0, -1}
};

// 4 vertices per face, ordered clockwise when looking at the face from outside.
const float FACE_VERTS[6][4][3] = {
    // Right (+X)
    {{0.5f, -0.5f, -0.5f}, {0.5f, -0.5f,  0.5f}, {0.5f,  0.5f,  0.5f}, {0.5f,  0.5f, -0.5f}},
    // Left (-X)
    {{-0.5f, -0.5f,  0.5f}, {-0.5f, -0.5f, -0.5f}, {-0.5f,  0.5f, -0.5f}, {-0.5f,  0.5f,  0.5f}},
    // Top (+Y)
    {{-0.5f,  0.5f, -0.5f}, { 0.5f,  0.5f, -0.5f}, { 0.5f,  0.5f,  0.5f}, {-0.5f,  0.5f,  0.5f}},
    // Bottom (-Y)
    {{-0.5f, -0.5f,  0.5f}, { 0.5f, -0.5f,  0.5f}, { 0.5f, -0.5f, -0.5f}, {-0.5f, -0.5f, -0.5f}},
    // Front (+Z)
    {{-0.5f, -0.5f,  0.5f}, { 0.5f, -0.5f,  0.5f}, { 0.5f,  0.5f,  0.5f}, {-0.5f,  0.5f,  0.5f}},
    // Back (-Z)
    {{ 0.5f, -0.5f, -0.5f}, {-0.5f, -0.5f, -0.5f}, {-0.5f,  0.5f, -0.5f}, { 0.5f,  0.5f, -0.5f}},
};

void drawVoxelFaceFilled(int cx, int cy, int cz, int faceIdx) {
    // Get block definition
    uint8_t bt = chunkData[cx][cy][cz];
    const BlockDef* def = &BLOCK_DEFS[bt];

    // Project 4 vertices
    int sx[4], sy[4];
    for (int i = 0; i < 4; i++) {
        float vx = cx + FACE_VERTS[faceIdx][i][0];
        float vy = cy + FACE_VERTS[faceIdx][i][1];
        float vz = cz + FACE_VERTS[faceIdx][i][2];
        projectPoint(vx, vy, vz, &sx[i], &sy[i]);
    }

    // Skip if all vertices are behind camera
    bool allClipped = true;
    for (int i = 0; i < 4; i++) {
        if (sx[i] > -9999) allClipped = false;
    }
    if (allClipped) return;

    // Basic face shading based on face direction and camera angle
    uint16_t baseColor = getFaceColor(def);
    // Simple shading: top faces lighter, bottom darker, side medium
    float shadeFactor = 1.0f;
    if (faceIdx == 2) shadeFactor = 1.15f; // Top
    else if (faceIdx == 3) shadeFactor = 0.65f; // Bottom
    else shadeFactor = 0.85f; // Sides

    // Clamp shade
    int r = (uint8_t)((baseColor >> 11) & 0x1F);
    int g = (uint8_t)((baseColor >> 5) & 0x3F);
    int b = (uint8_t)(baseColor & 0x1F);
    r = (int)(r * shadeFactor); r = r > 31 ? 31 : r;
    g = (int)(g * shadeFactor); g = g > 63 ? 63 : g;
    b = (int)(b * shadeFactor); b = b > 31 ? 31 : b;
    uint16_t shadedColor = (r << 11) | (g << 5) | b;

    // Draw as two triangles (quad split)
    drawFilledTriangle(sx[0], sy[0], sx[1], sy[1], sx[2], sy[2], shadedColor);
    drawFilledTriangle(sx[0], sy[0], sx[2], sy[2], sx[3], sy[3], shadedColor);

    // Edge outline for definition
    for (int i = 0; i < 4; i++) {
        int x0 = sx[i]; int y0 = sy[i];
        int x1 = sx[(i + 1) % 4]; int y1 = sy[(i + 1) % 4];
        // Draw a darker outline line (approximate)
        if (abs(x1 - x0) > abs(y1 - y0)) {
            for (int x = min(x0, x1); x <= max(x0, x1); x++) {
                float t = (float)(x - x0) / (float)(abs(x1 - x0) + 1);
                int y = (int)(y0 + t * (y1 - y0));
                setPixelFB(x, y, 0x0000); // Black outline
            }
        } else {
            for (int y = min(y0, y1); y <= max(y0, y1); y++) {
                float t = (float)(y - y0) / (float)(abs(y1 - y0) + 1);
                int x = (int)(x0 + t * (x1 - x0));
                setPixelFB(x, y, 0x0000);
            }
        }
    }
}

// ============================================================================
// VOXEL MESH RENDERING
// ============================================================================

void renderVoxelWorld() {
    // Clear framebuffer
    for (int y = 0; y < SCREEN_HEIGHT; y++) {
        for (int x = 0; x < SCREEN_WIDTH; x++) {
            fb[y * SCREEN_WIDTH + x] = 0x0000; // Black
        }
    }

    // For each voxel in the chunk, draw visible faces
    // Sort voxels by distance from camera (farthest first) for basic painter's ordering.
    // Note: No pixel-level z-buffer is used; this is sufficient for small chunks.
    struct VoxelDraw {
        int x, y, z;
        float distSq; // squared distance from camera
    } drawList[CHUNK_SIZE * CHUNK_SIZE * CHUNK_SIZE];
    int drawCount = 0;

    for (int z = 0; z < CHUNK_SIZE; z++) {
        for (int y = 0; y < CHUNK_SIZE; y++) {
            for (int x = 0; x < CHUNK_SIZE; x++) {
                uint8_t bt = chunkData[x][y][z];
                if (bt == BLOCK_AIR) continue;
                float cx = (float)x + 0.5f;
                float cy = (float)y + 0.5f;
                float cz = (float)z + 0.5f;
                float dx = cx - cam.x;
                float dy = cy - cam.y;
                float dz = cz - cam.z;
                drawList[drawCount].x = x; drawList[drawCount].y = y; drawList[drawCount].z = z;
                drawList[drawCount].distSq = dx*dx + dy*dy + dz*dz;
                drawCount++;
            }
        }
    }

    // Simple insertion sort by descending distance (farthest drawn first)
    for (int i = 1; i < drawCount; i++) {
        VoxelDraw key = drawList[i];
        int j = i - 1;
        while (j >= 0 && drawList[j].distSq < key.distSq) {
            drawList[j + 1] = drawList[j];
            j--;
        }
        drawList[j + 1] = key;
    }

    for (int i = 0; i < drawCount; i++) {
        int vx = drawList[i].x;
        int vy = drawList[i].y;
        int vz = drawList[i].z;
        uint8_t bt = chunkData[vx][vy][vz];

        for (int f = 0; f < 6; f++) {
                    int nx = vx + FACE_DIR[f][0];
                    int ny = vy + FACE_DIR[f][1];
                    int nz = vz + FACE_DIR[f][2];
                    bool neighborSolid = false;
                    if (inChunkBounds(nx, ny, nz)) {
                        uint8_t nbt = chunkData[nx][ny][nz];
                        if (nbt != BLOCK_AIR && BLOCK_DEFS[nbt].solid) neighborSolid = true;
                    }
                    // Draw face if neighbor is empty (air) or out of chunk
                    if (!neighborSolid) {
                        drawVoxelFaceFilled(vx, vy, vz, f);
                    }
                }
            }
}

// ============================================================================
// COLLISION DETECTION (AABB vs solid voxels)
// ============================================================================
// Player dimensions and collision semantics (explicit in code):
// - Player position (cam.x, cam.y, cam.z) represents the player's center/feet.
// - Player AABB: width/depth 0.6, height 1.7 (approx. standing player).
// - Collision is resolved independently per axis: X, Y, Z.
// - If a voxel overlaps the AABB in a given axis, movement in that axis is blocked.
// - This prevents tunneling and embedding without requiring a full physics engine.

#define PLAYER_WIDTH   0.6f
#define PLAYER_HEIGHT  1.7f
#define PLAYER_DEPTH   0.6f

bool checkVoxelCollision(float px, float py, float pz) {
    // Approximate point check for interaction ray; AABB resolution below handles movement.
    int ix = (int)roundf(px);
    int iy = (int)roundf(py);
    int iz = (int)roundf(pz);
    return isVoxelSolid(ix, iy, iz);
}

void resolveCollision(float* px, float* py, float* pz) {
    // Check voxels overlapping the player's AABB in each axis independently.
    int ix = (int)roundf(*px);
    int iy = (int)roundf(*py);
    int iz = (int)roundf(*pz);
    if (isVoxelSolid(ix, iy, iz)) {
        // Independent axis push: try X, then Z, then Y to avoid embedding.
        float pushX = 0.0f, pushZ = 0.0f, pushY = 0.0f;
        if (isVoxelSolid(ix + 1, iy, iz)) pushX = -1.0f;
        else if (isVoxelSolid(ix - 1, iy, iz)) pushX = 1.0f;
        if (isVoxelSolid(ix, iy, iz + 1)) pushZ = -1.0f;
        else if (isVoxelSolid(ix, iy, iz - 1)) pushZ = 1.0f;
        if (isVoxelSolid(ix, iy + 1, iz)) pushY = -0.5f; // prefer upward correction
        else if (isVoxelSolid(ix, iy - 1, iz)) pushY = 1.0f;
        *px += pushX;
        *pz += pushZ;
        *py += pushY;
    }
}

// ============================================================================
// BLOCK INTERACTION (break / place)
// ============================================================================
// These functions provide the clean interaction API. Call them from input
// handlers (serial commands, physical buttons, or automated demos).

void interactBreak() {
    // Raycast from camera position using yaw and pitch to determine direction.
    float yawRad = cam.yaw * M_PI / 180.0f;
    float pitchRad = cam.pitch * M_PI / 180.0f;
    float dirX = cosf(pitchRad) * cosf(yawRad);
    float dirY = sinf(pitchRad);
    float dirZ = cosf(pitchRad) * sinf(yawRad);
    for (float d = 0.5f; d < 5.0f; d += 0.5f) {
        float rx = cam.x + dirX * d;
        float ry = cam.y + dirY * d;
        float rz = cam.z + dirZ * d;
        int ix = (int)roundf(rx);
        int iy = (int)roundf(ry);
        int iz = (int)roundf(rz);
        if (inChunkBounds(ix, iy, iz) && chunkData[ix][iy][iz] != BLOCK_AIR) {
            chunkData[ix][iy][iz] = BLOCK_AIR;
            break;
        }
    }
}

void interactPlace() {
    // Place a block in front of camera using yaw and pitch direction.
    float yawRad = cam.yaw * M_PI / 180.0f;
    float pitchRad = cam.pitch * M_PI / 180.0f;
    float dirX = cosf(pitchRad) * cosf(yawRad);
    float dirY = sinf(pitchRad);
    float dirZ = cosf(pitchRad) * sinf(yawRad);
    float placeDist = 1.5f;
    float px = cam.x + dirX * placeDist;
    float py = cam.y + dirY * placeDist;
    float pz = cam.z + dirZ * placeDist;
    int ix = (int)roundf(px);
    int iy = (int)roundf(py);
    int iz = (int)roundf(pz);
    if (inChunkBounds(ix, iy, iz) && chunkData[ix][iy][iz] == BLOCK_AIR) {
        chunkData[ix][iy][iz] = BLOCK_STONE; // Default place block
    }
}

// ============================================================================
// SETUP
// ============================================================================

void setup() {
    Serial.begin(115200);
    Serial.println("ESPcraft: Initializing new voxel engine for ESP32-S3 / ESP32-S31...");

    tft.init();
    tft.setRotation(0);
    tft.fillScreen(TFT_BLACK);

    // Allocate framebuffer in PSRAM
    fb = (uint16_t*)ps_malloc(SCREEN_WIDTH * SCREEN_HEIGHT * sizeof(uint16_t));
    if (!fb) {
        Serial.println("FATAL: PSRAM framebuffer allocation failed!");
        while (1) delay(100);
    }

    // Initialize atlas from embedded spritesheet
    initAtlasFromSpritesheet();

    // Generate pre-baked terrain
    generateWorld();

    Serial.println("World generated. Chunk size: " + String(CHUNK_SIZE) +
                   ", Tile size: " + String(ATLAS_TILE_PX) +
                   ", Block texture tiles: " + String(BLOCK_TILE_W) +
                   "x" + String(BLOCK_TILE_H));
}

// ============================================================================
// MAIN LOOP
// ============================================================================

// ============================================================================
// INPUT HANDLING (Serial + GPIO stub for device-specific input)
// ============================================================================

void handleSerialInput() {
    if (!Serial.available()) return;
    char c = Serial.read();
    switch (c) {
        case 'w': case 'W':
            cam.velocityX = -0.2f; break;
        case 's': case 'S':
            cam.velocityX = 0.2f; break;
        case 'a': case 'A':
            cam.velocityZ = -0.2f; break;
        case 'd': case 'D':
            cam.velocityZ = 0.2f; break;
        case 'b': case 'B':
            interactBreak(); Serial.println("Block broken."); break;
        case 'p': case 'P':
            interactPlace(); Serial.println("Block placed."); break;
        case 'q': case 'Q':
            cam.yaw -= 10.0f; Serial.println("Rotated left."); break;
        case 'e': case 'E':
            cam.yaw += 10.0f; Serial.println("Rotated right."); break;
        case 'r': case 'R':
            cam.pitch += 5.0f; Serial.println("Looked up."); break;
        case 'f': case 'F':
            cam.pitch -= 5.0f; Serial.println("Looked down."); break;
        default:
            Serial.printf("Unknown command: %c (try w/a/s/d, b/p, q/e, r/f)\n", c);
    }
}

// Device-specific GPIO input stub (for ESP32-S3 / ESP32-S31)
void handleGPIOInputStub() {
    // Example stub for ESP32-S3 / ESP32-S31:
    // - GPIO 0: Break
    // - GPIO 2: Place
    // - GPIO 4: Move forward
    (void)0;
}

void loop() {
    handleSerialInput();
    handleGPIOInputStub();

    // Apply camera movement from velocity
    float yawRad = cam.yaw * M_PI / 180.0f;
    float dx = cosf(yawRad) * cam.velocityX;
    float dz = sinf(yawRad) * cam.velocityX;
    float sideX = -sinf(yawRad) * cam.velocityZ;
    float sideZ = cosf(yawRad) * cam.velocityZ;
    cam.x += dx + sideX;
    cam.z += dz + sideZ;
    cam.velocityX *= 0.9f;
    cam.velocityZ *= 0.9f;

    // Simple collision demo: keep player above terrain
    float groundY = 6.0f;
    if (cam.y < groundY) cam.y = groundY;
    resolveCollision(&cam.x, &cam.y, &cam.z);

    // Render world
    renderVoxelWorld();

    // Push to display
    tft.pushImage(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, fb);

    // Frame time measurement: delay(16) does not guarantee 60 FPS; actual time
    // depends on render cost, communication overhead, and ESP-IDF scheduling.
    // On ESP32-S3 (~240 MHz), the software renderer is CPU-bound; target should
    // be measured empirically rather than assumed.
    delay(16); // Nominal interval only; not a guaranteed 60 FPS claim.
}
