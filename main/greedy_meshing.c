#include "greedy_meshing.h"
#include "world.h"
#include "camera.h"
#include "timing.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "math.h"
#include <string.h>
#include "render_primitives.h"

static const char *TAG = "greedy_mesh";

/* Global greedy mesh instance */
GreedyMesh g_greedy_mesh = { .quads = NULL, .count = 0, .capacity = 0, .build_time_us = 0 };

/* Initialize the greedy mesh (allocates PSRAM). Returns true on success. */
bool greedy_mesh_init(void)
{
    if (g_greedy_mesh.quads != NULL) {
        return true;  /* Already initialized */
    }

    g_greedy_mesh.quads = heap_caps_malloc(sizeof(GreedyQuad) * MAX_GREEDY_QUADS, MALLOC_CAP_SPIRAM);
    if (g_greedy_mesh.quads == NULL) {
        ESP_LOGE(TAG, "Failed to allocate greedy mesh quads in PSRAM!");
        return false;
    }
    g_greedy_mesh.capacity = MAX_GREEDY_QUADS;
    g_greedy_mesh.count = 0;
    g_greedy_mesh.build_time_us = 0;

    ESP_LOGI(TAG, "Greedy mesh initialized: %d quads capacity", MAX_GREEDY_QUADS);
    return true;
}

/* Face directions (matching FACE_DIR in world.h) */
static const int FACE_NORMALS[6][3] = {
    { 1,  0,  0},  /* +X right */
    { -1,  0,  0}, /* -X left */
    { 0,  1,  0},  /* +Y top */
    { 0, -1,  0},  /* -Y bottom */
    { 0,  0,  1},  /* +Z front */
    { 0,  0, -1},  /* -Z back */
};

/* For each face direction, which two axes form the 2D plane of the face */
/* u = horizontal axis in the face plane, v = vertical axis in the face plane */
static const int FACE_U_AXIS[6] = { 2, 2, 0, 0, 0, 0 };  /* Z, Z, X, X, X, X */
static const int FACE_V_AXIS[6] = { 1, 1, 2, 2, 1, 1 };  /* Y, Y, Z, Z, Y, Y */

/* Face winding order: vertices ordered clockwise when viewed from outside */
static const float FACE_QUAD_VERTS[6][4][3] = {
    /* Right (+X): u=Z, v=Y */
    {{ 0.5f, -0.5f, -0.5f}, { 0.5f, -0.5f,  0.5f}, { 0.5f,  0.5f,  0.5f}, { 0.5f,  0.5f, -0.5f}},
    /* Left (-X): u=Z, v=Y */
    {{-0.5f, -0.5f,  0.5f}, {-0.5f, -0.5f, -0.5f}, {-0.5f,  0.5f, -0.5f}, {-0.5f,  0.5f,  0.5f}},
    /* Top (+Y): u=X, v=Z */
    {{-0.5f,  0.5f, -0.5f}, { 0.5f,  0.5f, -0.5f}, { 0.5f,  0.5f,  0.5f}, {-0.5f,  0.5f,  0.5f}},
    /* Bottom (-Y): u=X, v=Z */
    {{-0.5f, -0.5f,  0.5f}, { 0.5f, -0.5f,  0.5f}, { 0.5f, -0.5f, -0.5f}, {-0.5f, -0.5f, -0.5f}},
    /* Front (+Z): u=X, v=Y */
    {{-0.5f, -0.5f,  0.5f}, { 0.5f, -0.5f,  0.5f}, { 0.5f,  0.5f,  0.5f}, {-0.5f,  0.5f,  0.5f}},
    /* Back (-Z): u=X, v=Y */
    {{ 0.5f, -0.5f, -0.5f}, {-0.5f, -0.5f, -0.5f}, {-0.5f,  0.5f, -0.5f}, { 0.5f,  0.5f, -0.5f}},
};

/* Check if a face between self and neighbor is exposed and mergeable.
 * Only merge faces with the SAME block type. */
bool greedy_face_exposed(uint8_t self, uint8_t neighbor)
{
    if (neighbor == BLOCK_AIR) return true;
    const struct BlockDef *ndef = get_block_def(neighbor);
    if (ndef->solid) return false;
    return neighbor != self;  /* Only merge same block type */
}

/* Build mask for a single slice and face direction.
 * Returns true if any faces in this slice.
 * u/v are clamped to [u0,u1] / [v0,v1] so only voxels within the camera
 * render-distance bounding box are considered. */
static bool build_slice_mask(int slice_coord, int face,
                             int dim_u, int dim_v,
                             int u0, int u1, int v0, int v1,
                             uint8_t *mask, int *out_min_u, int *out_min_v,
                             int *out_max_u, int *out_max_v)
{
    const int u_axis = FACE_U_AXIS[face];
    const int v_axis = FACE_V_AXIS[face];
    const int w_axis = 3 - u_axis - v_axis;  /* The slice axis (0=X, 1=Y, 2=Z) */
    const int *normal = FACE_NORMALS[face];
    (void)normal;  /* unused in this function */

    bool any = false;
    *out_min_u = u1 + 1; *out_min_v = v1 + 1;
    *out_max_u = u0 - 1; *out_max_v = v0 - 1;

    for (int v = v0; v <= v1; v++) {
        for (int u = u0; u <= u1; u++) {
            int coords[3];
            coords[w_axis] = slice_coord;
            coords[u_axis] = u;
            coords[v_axis] = v;

            int x = coords[0], y = coords[1], z = coords[2];

            /* Current voxel */
            uint8_t self = voxel_at_unchecked(x, y, z);
            if (self == BLOCK_AIR) {
                mask[v * dim_u + u] = 0;
                continue;
            }

            /* Neighbor in face direction */
            int nx = x + normal[0];
            int ny = y + normal[1];
            int nz = z + normal[2];
            uint8_t neighbor;

            if (!in_chunk_bounds(nx, ny, nz)) {
                neighbor = BLOCK_AIR;
            } else {
                neighbor = voxel_at_unchecked(nx, ny, nz);
            }

            if (greedy_face_exposed(self, neighbor)) {
                mask[v * dim_u + u] = self;  /* Store block type for merging */
                any = true;
                if (u < *out_min_u) *out_min_u = u;
                if (u > *out_max_u) *out_max_u = u;
                if (v < *out_min_v) *out_min_v = v;
                if (v > *out_max_v) *out_max_v = v;
            } else {
                mask[v * dim_u + u] = 0;
            }
        }
    }
    return any;
}

/* Greedy mesh a single 2D slice for one face direction.
 * Emits quads into the target mesh buffer.
 * u/v are clamped to [u0,u1] / [v0,v1] so only voxels within the camera
 * render-distance bounding box are considered. */
static void greedy_mesh_slice(GreedyMesh *mesh, int slice_coord, int face,
                              int dim_u, int dim_v,
                              int u0, int u1, int v0, int v1,
                              uint8_t *mask)
{
    const int u_axis = FACE_U_AXIS[face];
    const int v_axis = FACE_V_AXIS[face];
    const int w_axis = 3 - u_axis - v_axis;

    for (int v = v0; v <= v1; v++) {
        int u = u0;
        while (u <= u1) {
            uint8_t block_type = mask[v * dim_u + u];
            if (block_type == 0) {
                u++;
                continue;
            }

            /* Compute width: extend right while same block type */
            int w = 1;
            while (u + w <= u1 && w < GREEDY_MAX_MERGE && mask[v * dim_u + u + w] == block_type) {
                w++;
            }

            /* Compute height: extend down while all columns have same block type */
            int h = 1;
            bool done = false;
            while (v + h <= v1 && h < GREEDY_MAX_MERGE && !done) {
                for (int k = 0; k < w; k++) {
                    if (mask[(v + h) * dim_u + u + k] != block_type) {
                        done = true;
                        break;
                    }
                }
                if (!done) h++;
            }

            /* Emit quad - use atomic fetch_add for thread-safe parallel mesh building */
            int idx = __sync_fetch_and_add(&mesh->count, 1);
            if (idx >= mesh->capacity) {
                ESP_LOGW(TAG, "Max quads reached (%d), stopping", mesh->capacity);
                return;
            }

            /* Convert (u,v) back to world coordinates */
            int coords[3];
            coords[w_axis] = slice_coord;
            coords[u_axis] = u;
            coords[v_axis] = v;

            int qx = coords[0];
            int qy = coords[1];
            int qz = coords[2];

            /* Quad minimum corner is at (qx, qy, qz) - the voxel coordinates.
             * Geometry is camera-independent; dist_sq is computed per-frame by
             * greedy_mesh_resort_for_camera() using the current camera position,
             * so the sort never goes stale as the camera moves. */
            GreedyQuad *quad = &mesh->quads[idx];
            quad->x = qx;
            quad->y = qy;
            quad->z = qz;
            quad->w = w;
            quad->h = h;
            quad->face = face;
            quad->block_type = block_type;
            quad->dist_sq = 0.0f;

            /* Zero out the mask region: each row is contiguous, use memset */
            for (int vv = 0; vv < h; vv++) {
                memset(&mask[(v + vv) * dim_u + u], 0, w);
            }

            u += w;
        }
    }
}

/* Build the complete greedy mesh for all 6 face directions into the global mesh. */
void greedy_mesh_build(void)
{
    /* Full-world bounds: cover the entire world (legacy single-buffer path).
     * Distance is larger than any world dimension so clamping covers all axes. */
    int max_dim = WORLD_X;
    if (WORLD_Y > max_dim) max_dim = WORLD_Y;
    if (WORLD_Z > max_dim) max_dim = WORLD_Z;
    greedy_mesh_build_into(&g_greedy_mesh, WORLD_X / 2, WORLD_Y / 2, WORLD_Z / 2,
                           max_dim);
}

/* Map a world axis (0=X, 1=Y, 2=Z) to its clamped [lo,hi] voxel range around
 * a centre coordinate. dist is the render-distance radius; results are clamped
 * to world bounds. */
static void axis_range(int axis, int cx, int cy, int cz, int dist,
                       int *lo, int *hi)
{
    int c = (axis == 0) ? cx : (axis == 1) ? cy : cz;
    int size = (axis == 0) ? WORLD_X : (axis == 1) ? WORLD_Y : WORLD_Z;
    int l = c - dist, h = c + dist;
    if (l < 0) l = 0;
    if (h >= size) h = size - 1;
    *lo = l;
    *hi = h;
}

/* Build the greedy mesh for a subset of face directions into a specific buffer.
 * Used for parallel mesh building across both cores.
 * face_start inclusive, face_end exclusive (e.g., 0,3 for faces 0,1,2). */
void greedy_mesh_build_into_faces(GreedyMesh *mesh, int cx, int cy, int cz, int dist,
                                  int face_start, int face_end)
{
    int64_t start = esp_timer_get_time();

    /* Allocate mask buffer in internal SRAM for fast access (max 64x64 = 4096 bytes).
     * Using heap avoids stack overflow on both cores. */
    uint8_t *mask = heap_caps_malloc(64 * 64, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (mask == NULL) {
        ESP_LOGE(TAG, "Failed to allocate mask buffer for mesh build");
        mesh->build_time_us = esp_timer_get_time() - start;
        return;
    }

    /* Process the assigned face directions */
    for (int face = face_start; face < face_end; face++) {
        const int u_axis = FACE_U_AXIS[face];
        const int v_axis = FACE_V_AXIS[face];
        const int w_axis = 3 - u_axis - v_axis;

        int dim_u = (u_axis == 0) ? WORLD_X : (u_axis == 1) ? WORLD_Y : WORLD_Z;
        int dim_v = (v_axis == 0) ? WORLD_X : (v_axis == 1) ? WORLD_Y : WORLD_Z;
        int dim_w = (w_axis == 0) ? WORLD_X : (w_axis == 1) ? WORLD_Y : WORLD_Z;

        /* Clamp each axis to the camera render-distance bounding box. */
        int u_lo, u_hi, v_lo, v_hi, w_lo, w_hi;
        axis_range(u_axis, cx, cy, cz, dist, &u_lo, &u_hi);
        axis_range(v_axis, cx, cy, cz, dist, &v_lo, &v_hi);
        axis_range(w_axis, cx, cy, cz, dist, &w_lo, &w_hi);

        /* For each slice along the face normal direction (clamped range). */
        for (int slice = w_lo; slice <= w_hi; slice++) {
            int min_u, min_v, max_u, max_v;
            if (!build_slice_mask(slice, face, dim_u, dim_v,
                                  u_lo, u_hi, v_lo, v_hi,
                                  mask, &min_u, &min_v, &max_u, &max_v)) {
                continue;  /* No faces in this slice */
            }

            /* Only process the bounding box of active cells */
            if (min_u <= max_u && min_v <= max_v) {
                greedy_mesh_slice(mesh, slice, face, dim_u, dim_v,
                                  u_lo, u_hi, v_lo, v_hi, mask);
            }
        }
    }

    mesh->build_time_us = esp_timer_get_time() - start;

    free(mask);

    ESP_LOGI(TAG, "Built greedy mesh faces %d-%d: %d quads in %lld us",
             face_start, face_end - 1, mesh->count, (long long)mesh->build_time_us);
}

/* Build the complete greedy mesh for all 6 face directions into a specific buffer.
 * Used by Core 1 for async double-buffered mesh generation (legacy single-core path).
 *
 * Only voxels within `dist` blocks of (cx, cy, cz) are meshed. This caps the
 * mesh to the camera's render-distance neighbourhood instead of scanning the
 * entire 64x32x64 world, which was the dominant cost in greedy mode. */
void greedy_mesh_build_into(GreedyMesh *mesh, int cx, int cy, int cz, int dist)
{
    mesh->count = 0;  /* write buffer holds the previous mesh after a swap */
    greedy_mesh_build_into_faces(mesh, cx, cy, cz, dist, 0, 6);
    if (mesh->count > mesh->capacity) mesh->count = mesh->capacity;
}

/* Comparator for sorting indices by precomputed keys in internal SRAM.
 * Uses global static pointers set by greedy_mesh_resort_for_camera. */
static const float *g_sort_keys = NULL;
static const GreedyQuad *g_sort_quads = NULL;

static int greedy_quad_compare_idx(const void *a, const void *b)
{
    uint16_t ia = *(const uint16_t *)a;
    uint16_t ib = *(const uint16_t *)b;
    float ka = g_sort_keys[ia];
    float kb = g_sort_keys[ib];
    if (ka != kb)
        return (ka < kb) ? 1 : -1;
    return (int)g_sort_quads[ia].face - (int)g_sort_quads[ib].face;
}

/* Recompute every quad's minimum depth from the camera and sort the mesh
 * far-to-near for the painter's algorithm.
 *
 * Sort key = minimum view-space Z of the quad's 4 corners (closest point to
 * camera). Quads whose nearest point is farther away are drawn first. This
 * is generally more accurate than center-distance sorting for merged quads
 * with large depth extents, though overlapping depth ranges still require
 * a z-buffer for full correctness.
 *
 * The generated geometry (position, size, face) is independent of the camera;
 * only the painter order depends on it. This is called by Core 0 once per
 * frame, before either core reads the mesh, so the read buffer is never
 * modified by Core 1 and the sort is never stale as the camera moves.
 *
 * Optimisation: compute min_z once, sort indices in internal SRAM using
 * standard qsort (avoids moving 24-byte structs in PSRAM), then apply
 * permutation in a single pass. */
void greedy_mesh_resort_for_camera(GreedyMesh *mesh, float cx, float cy, float cz)
{
    if (mesh == NULL || mesh->count == 0) {
        return;
    }

    int count = mesh->count;
    GreedyQuad *quads = mesh->quads;

    /* Static buffers in internal SRAM (not PSRAM).
     * MAX_GREEDY_QUADS = 8192, so:
     * - indices:      8192 * 2 = 16 KB
     * - keys:         8192 * 4 = 32 KB
     * - inv_indices:  8192 * 2 = 16 KB
     * Total: 64 KB internal SRAM — fits in ESP32-S3's 512 KB internal SRAM. */
    static uint16_t indices[MAX_GREEDY_QUADS];
    static float keys[MAX_GREEDY_QUADS];
    static uint16_t inv_indices[MAX_GREEDY_QUADS];

    /* Precompute camera basis for view transform (avoids recomputing sin/cos
     * for every quad corner — camera_view_transform() does this per call). */
    float yawRad = cam.yaw * M_PI / 180.0f;
    float cosYaw = cosf(yawRad);
    float sinYaw = sinf(yawRad);
    float pitchRad = cam.pitch * M_PI / 180.0f;
    float cosPitch = cosf(pitchRad);
    float sinPitch = sinf(pitchRad);

    /* 1. Compute min view-space Z of each quad's 4 corners and store in keys.
     * Also fill indices array with 0..count-1. */
    for (int i = 0; i < count; i++) {
        GreedyQuad *q = &quads[i];
        const int *normal = FACE_NORMALS[q->face];
        const int u_axis = FACE_U_AXIS[q->face];
        const int v_axis = FACE_V_AXIS[q->face];

        /* Unit vectors for u and v axes in world space. */
        float ux = (u_axis == 0) ? 1.0f : 0.0f;
        float uy = (u_axis == 1) ? 1.0f : 0.0f;
        float uz = (u_axis == 2) ? 1.0f : 0.0f;
        float vx = (v_axis == 0) ? 1.0f : 0.0f;
        float vy = (v_axis == 1) ? 1.0f : 0.0f;
        float vz = (v_axis == 2) ? 1.0f : 0.0f;

        /* Base position (minimum corner of quad in world space).
         * Matches draw_greedy_quad() exactly. */
        float bx = (float)q->x + 0.5f * normal[0] - 0.5f * ux - 0.5f * vx;
        float by = (float)q->y + 0.5f * normal[1] - 0.5f * uy - 0.5f * vy;
        float bz = (float)q->z + 0.5f * normal[2] - 0.5f * uz - 0.5f * vz;

        /* Compute view-space Z of all 4 corners, take minimum (closest point). */
        float min_z = 1e9f;
        for (int ci = 0; ci < 4; ci++) {
            float lx = FACE_QUAD_VERTS[q->face][ci][0];
            float ly = FACE_QUAD_VERTS[q->face][ci][1];
            float lz = FACE_QUAD_VERTS[q->face][ci][2];

            /* Map local [-0.5, 0.5] to [0, w] or [0, h] */
            float u_coord, v_coord;
            if (q->face == FACE_RIGHT || q->face == FACE_LEFT) {
                u_coord = (lz + 0.5f) * q->w;
                v_coord = (ly + 0.5f) * q->h;
            } else if (q->face == FACE_TOP || q->face == FACE_BOTTOM) {
                u_coord = (lx + 0.5f) * q->w;
                v_coord = (lz + 0.5f) * q->h;
            } else {  /* FRONT, BACK */
                u_coord = (lx + 0.5f) * q->w;
                v_coord = (ly + 0.5f) * q->h;
            }

            float wx = bx + ux * u_coord + vx * v_coord;
            float wy = by + uy * u_coord + vy * v_coord;
            float wz = bz + uz * u_coord + vz * v_coord;

            /* View-space transform: translate then rotate (yaw then pitch). */
            float dx = wx - cx;
            float dy = wy - cy;
            float dz = wz - cz;
            float xRot = -dx * sinYaw + dz * cosYaw;
            float zRot = dx * cosYaw + dz * sinYaw;
            float zFinal = dy * sinPitch + zRot * cosPitch;

            if (zFinal < min_z) min_z = zFinal;
        }
        keys[i] = min_z;
        indices[i] = (uint16_t)i;
    }

    /* 2. Sort indices in internal SRAM using standard qsort.
     * Comparator reads keys from internal SRAM, tie-breaks on face from PSRAM. */
    g_sort_keys = keys;
    g_sort_quads = quads;
    qsort(indices, count, sizeof(uint16_t), greedy_quad_compare_idx);
    g_sort_keys = NULL;
    g_sort_quads = NULL;

    /* 3. Reorder quads in PSRAM according to sorted indices.
     * Cycle-following permutation: each element moves to its sorted position.
     *
     * After qsort, indices[i] = original index of element at sorted position i
     * (a "source permutation"). The cycle-following algorithm needs a
     * "destination permutation" where inv_indices[original_index] = sorted_position.
     * Compute the inverse permutation first, then apply it. */
    GreedyQuad temp;
    for (int i = 0; i < count; i++) {
        inv_indices[indices[i]] = (uint16_t)i;
    }
    for (int i = 0; i < count; i++) {
        while (inv_indices[i] != (uint16_t)i) {
            uint16_t target = inv_indices[i];
            temp = quads[i];
            quads[i] = quads[target];
            quads[target] = temp;
            inv_indices[i] = inv_indices[target];
            inv_indices[target] = (uint16_t)target;
        }
    }
}

#ifndef FAR_CLIP
#define FAR_CLIP 100.0f
#endif

static bool frustum_cull_poly(const float v[][3], int n)
{
    float hx = (float)SCR_W / (2.0f * FOV);
    float hy = (float)SCR_H / (2.0f * FOV);
    int f = 0, l = 0, r = 0, b = 0, t = 0;
    for (int i = 0; i < n; i++) {
        float x = v[i][0], y = v[i][1], z = v[i][2];
        f += z > FAR_CLIP;
        l += x < -z * hx;  r += x > z * hx;
        b += y < -z * hy;  t += y > z * hy;
    }
    return f == n || l == n || r == n || b == n || t == n;
}

/* Draw a single greedy quad (similar to draw_voxel_face but for merged quads) */
static void draw_greedy_quad(const GreedyQuad *quad)
{
    const struct BlockDef *def = get_block_def(quad->block_type);
    uint16_t baseColor = def->flatColor;

    /* Face shading */
    float shadeFactor;
    if (quad->face == FACE_TOP)       shadeFactor = 1.15f;
    else if (quad->face == FACE_BOTTOM) shadeFactor = 0.65f;
    else                               shadeFactor = 0.85f;

    int r = (int)((baseColor >> 11) & 0x1F);
    int g = (int)((baseColor >> 5) & 0x3F);
    int b = (int)(baseColor & 0x1F);
    r = (int)(r * shadeFactor); if (r > 31) r = 31;
    g = (int)(g * shadeFactor); if (g > 63) g = 63;
    b = (int)(b * shadeFactor); if (b > 31) b = 31;
    uint16_t shadedColor = (uint16_t)((r << 11) | (g << 5) | b);

    /* Get the 4 corners of the merged quad in world space */
    const int *normal = FACE_NORMALS[quad->face];
    const int u_axis = FACE_U_AXIS[quad->face];
    const int v_axis = FACE_V_AXIS[quad->face];

    /* Backface cull: camera must be on the outward side (matches legacy renderer).
     * Use the face centre (coplanar with the whole merged quad) as the test point. */
    float fc_x = quad->x + 0.5f * normal[0];
    float fc_y = quad->y + 0.5f * normal[1];
    float fc_z = quad->z + 0.5f * normal[2];
    float d = (cam.x - fc_x) * normal[0]
            + (cam.y - fc_y) * normal[1]
            + (cam.z - fc_z) * normal[2];
    if (d <= 0.0f) {
        return;
    }

    /* Base position (minimum corner of the quad on the voxel grid, in world space).
     * quad->x/y/z is the minimum voxel corner. The face plane sits at
     * voxel_pos + 0.5*normal, and the quad's min corner is further offset by
     * -0.5*u_unit - 0.5*v_unit so u_coord/v_coord in [0,w]/[0,h] cover exactly
     * the intended coplanar unit faces. */
    float ux = (u_axis == 0) ? 1.0f : 0.0f;
    float uy = (u_axis == 1) ? 1.0f : 0.0f;
    float uz = (u_axis == 2) ? 1.0f : 0.0f;

    float vx = (v_axis == 0) ? 1.0f : 0.0f;
    float vy = (v_axis == 1) ? 1.0f : 0.0f;
    float vz = (v_axis == 2) ? 1.0f : 0.0f;

    float bx = quad->x + 0.5f * normal[0] - 0.5f * ux - 0.5f * vx;
    float by = quad->y + 0.5f * normal[1] - 0.5f * uy - 0.5f * vy;
    float bz = quad->z + 0.5f * normal[2] - 0.5f * uz - 0.5f * vz;

    /* Transform 4 corners to view space */
    float viewV[4][3];
    for (int i = 0; i < 4; i++) {
        /* FACE_QUAD_VERTS gives local coords for a single voxel face */
        /* Scale by quad dimensions */
        float lx = FACE_QUAD_VERTS[quad->face][i][0];
        float ly = FACE_QUAD_VERTS[quad->face][i][1];
        float lz = FACE_QUAD_VERTS[quad->face][i][2];

        /* Map local [-0.5, 0.5] to [0, w] or [0, h] */
        float u_coord, v_coord;
        if (quad->face == FACE_RIGHT || quad->face == FACE_LEFT) {
            u_coord = (lz + 0.5f) * quad->w;
            v_coord = (ly + 0.5f) * quad->h;
        } else if (quad->face == FACE_TOP || quad->face == FACE_BOTTOM) {
            u_coord = (lx + 0.5f) * quad->w;
            v_coord = (lz + 0.5f) * quad->h;
        } else {  /* FRONT, BACK */
            u_coord = (lx + 0.5f) * quad->w;
            v_coord = (ly + 0.5f) * quad->h;
        }

        float wx = bx + ux * u_coord + vx * v_coord;
        float wy = by + uy * u_coord + vy * v_coord;
        float wz = bz + uz * u_coord + vz * v_coord;

        camera_view_transform(wx, wy, wz,
                              &viewV[i][0], &viewV[i][1], &viewV[i][2]);
    }

    /* Clip against near plane first, then cull the clipped polygon: the side
     * plane tests are only valid for vertices in front of the camera. */
    float clipped[5][3];
    int n = clip_near(viewV, 4, clipped);
    if (n < 3) return;
    if (frustum_cull_poly(clipped, n)) return;

    /* Project to screen */
    int px[5], py[5];
    for (int i = 0; i < n; i++) {
        float s = FOV / clipped[i][2];
        float fx = SCR_W / 2 + clipped[i][0] * s;
        float fy = SCR_H / 2 - clipped[i][1] * s;
        if (fx >  8192.0f) fx =  8192.0f;
        if (fx < -8192.0f) fx = -8192.0f;
        if (fy >  8192.0f) fy =  8192.0f;
        if (fy < -8192.0f) fy = -8192.0f;
        px[i] = (int)fx;
        py[i] = (int)fy;
    }

    /* Fan triangulate and outline */
    for (int i = 1; i < n - 1; i++) {
        fill_triangle_fb(px[0], py[0], px[i], py[i], px[i+1], py[i+1],
                         shadedColor, clipped[0][2], clipped[i][2], clipped[i+1][2]);
    }
    for (int i = 0; i < n; i++) {
        int j = (i + 1) % n;
        /* Edge created by near-plane clipping is not a real quad edge. */
        if (clipped[i][2] <= NEAR_CLIP + 1e-4f && clipped[j][2] <= NEAR_CLIP + 1e-4f) continue;
        draw_outline(px[i], py[i], px[j], py[j]);
    }
}

/* Render a specific mesh buffer over a y-range (two-core, async-safe).
 * Both cores call this with the read buffer pointer. */
void greedy_mesh_render_mesh(const GreedyMesh *mesh, int y_min, int y_max)
{
    set_y_range(y_min, y_max);
    for (int i = 0; i < mesh->count; i++) {
        draw_greedy_quad(&mesh->quads[i]);
    }
}

/* Single-core render (legacy compat, uses global mesh). */
void greedy_mesh_render(void)
{
    greedy_mesh_render_mesh(&g_greedy_mesh, 0, SCR_H);
}

/* Two-core render range (legacy compat, uses global mesh). */
void greedy_mesh_render_range(int y_min, int y_max)
{
    greedy_mesh_render_mesh(&g_greedy_mesh, y_min, y_max);
}

int greedy_mesh_get_quad_count(void)
{
    return g_greedy_mesh.count;
}

void greedy_mesh_reset(void)
{
    g_greedy_mesh.count = 0;
    g_greedy_mesh.build_time_us = 0;
}