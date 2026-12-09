/*
 * ESP32-S3 PIE Instruction Validation Test Suite
 *
 * This file contains isolated tests for PIE (Processor Instruction Extensions)
 * instructions on ESP32-S3. It does NOT modify the renderer or enable SIMD
 * in production. It's a standalone validation suite.
 *
 * Build: idf.py build
 * Test:  Run the binary and observe console output
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_cpu.h"
#include "soc/soc_caps.h"

static const char *TAG = "pie_test";

/* -------------------------------------------------------------------------- */
/* PIE Coprocessor Enable                                                     */
/* -------------------------------------------------------------------------- */
/* On Xtensa LX7 (ESP32-S3), the PIE coprocessor must be enabled via the      */
/* CPENABLE register. PIE is typically coprocessor 0 (bit 0).                 */

static inline void pie_enable(void)
{
    /* Enable PIE coprocessor (coprocessor 0) in CPENABLE register */
    asm volatile (
        "rsr.cpenable a2\n"
        "movi.n a3, 1\n"       /* Load immediate 1 into a3 */
        "or a2, a2, a3\n"      /* Set bit 0 for coprocessor 0 (PIE) */
        "wsr.cpenable a2\n"
        "rsync\n"
        ::: "a2", "a3"
    );
}

static inline void pie_disable(void)
{
    /* Disable PIE coprocessor */
    asm volatile (
        "rsr.cpenable a2\n"
        "movi.n a3, 1\n"       /* Load immediate 1 into a3 */
        "xor a2, a2, a3\n"     /* Clear bit 0 */
        "wsr.cpenable a2\n"
        "rsync\n"
        ::: "a2", "a3"
    );
}

/* -------------------------------------------------------------------------- */
/* PIE Assembly Routine Declarations (defined in pie_routines.S)              */
/* -------------------------------------------------------------------------- */

#if defined(CONFIG_IDF_TARGET_ESP32S3) || SOC_CPU_HAS_PIE

extern int pie_test_vld_vst_128_ip(uint8_t *src, uint8_t *dst);
extern int pie_test_vldbc_16_vst_128(uint16_t *color_ptr, uint8_t *dst);
extern int pie_test_vld_vst_h64_ip(uint8_t *src, uint8_t *dst);
extern int pie_test_vadds_s32(int32_t *a, int32_t *b, int32_t *dst);
extern int pie_test_vcmp_andq_notq(int32_t *edge0, int32_t *edge1, int32_t *edge2,
                                   int32_t *zero, uint32_t *mask);
extern void pie_benchmark_store_128(uint16_t *color_ptr, uint8_t *dst);
extern int pie_test_misaligned(uint8_t *misaligned_src, uint8_t *misaligned_dst,
                                uint8_t *aligned_src, uint8_t *aligned_dst);

#else

/* Stubs for non-PIE targets */
static inline int pie_test_vld_vst_128_ip(uint8_t *src, uint8_t *dst) { (void)src; (void)dst; return -1; }
static inline int pie_test_vldbc_16_vst_128(uint16_t *color_ptr, uint8_t *dst) { (void)color_ptr; (void)dst; return -1; }
static inline int pie_test_vld_vst_h64_ip(uint8_t *src, uint8_t *dst) { (void)src; (void)dst; return -1; }
static inline int pie_test_vadds_s32(int32_t *a, int32_t *b, int32_t *dst) { (void)a; (void)b; (void)dst; return -1; }
static inline int pie_test_vcmp_andq_notq(int32_t *e0, int32_t *e1, int32_t *e2, int32_t *z, uint32_t *m) { (void)e0; (void)e1; (void)e2; (void)z; (void)m; return -1; }
static inline void pie_benchmark_store_128(uint16_t *c, uint8_t *d) { (void)c; (void)d; }
static inline int pie_test_misaligned(uint8_t *ms, uint8_t *md, uint8_t *as, uint8_t *ad) { (void)ms; (void)md; (void)as; (void)ad; return -1; }

#endif

/* -------------------------------------------------------------------------- */
/* Test 1: Basic 128-bit Load/Store with esp.vld.128.ip / esp.vst.128.ip       */
/* -------------------------------------------------------------------------- */

static void test_vld_vst_128_ip(void)
{
    ESP_LOGI(TAG, "=== Test 1: esp.vld.128.ip / esp.vst.128.ip ===");

    /* Allocate one 64-byte buffer: [16B canary][16B src][16B dst][16B canary] */
    uint8_t *buf = heap_caps_aligned_alloc(16, 64, MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL);
    if (!buf) {
        ESP_LOGE(TAG, "Failed to allocate aligned memory");
        return;
    }

    uint8_t *canary_before = buf;
    uint8_t *src = buf + 16;
    uint8_t *dst = buf + 32;
    uint8_t *canary_after = buf + 48;

    /* Fill canaries with known pattern */
    memset(canary_before, 0xAA, 16);
    memset(canary_after, 0x55, 16);

    /* Fill source with known pattern */
    for (int i = 0; i < 16; i++) {
        src[i] = (uint8_t)(i * 17);
    }

    /* Clear destination */
    memset(dst, 0, 16);

    /* Call assembly routine */
    int ret = pie_test_vld_vst_128_ip(src, dst);
    (void)ret;

    /* Verify destination matches source pattern */
    bool ok = true;
    for (int i = 0; i < 16; i++) {
        if (dst[i] != (uint8_t)(i * 17)) {
            ESP_LOGE(TAG, "Mismatch at dst[%d]: got 0x%02x, expected 0x%02x",
                     i, dst[i], (uint8_t)(i * 17));
            ok = false;
        }
    }

    /* Verify canaries untouched */
    for (int i = 0; i < 16; i++) {
        if (canary_before[i] != 0xAA) {
            ESP_LOGE(TAG, "Canary before corrupted at [%d]: 0x%02x", i, canary_before[i]);
            ok = false;
        }
        if (canary_after[i] != 0x55) {
            ESP_LOGE(TAG, "Canary after corrupted at [%d]: 0x%02x", i, canary_after[i]);
            ok = false;
        }
    }

    if (ok) {
        ESP_LOGI(TAG, "Test 1 PASSED: 128-bit load/store with IP works correctly");
    } else {
        ESP_LOGE(TAG, "Test 1 FAILED");
    }

    free(buf);
}

/* -------------------------------------------------------------------------- */
/* Test 2: Broadcast Load (esp.vldbc.16) + 128-bit Store                      */
/* -------------------------------------------------------------------------- */

static void test_vldbc_16_vst_128(void)
{
    ESP_LOGI(TAG, "=== Test 2: esp.vldbc.16 + esp.vst.128.ip ===");

    /* Allocate buffer: [2B color][16B canary][16B dst][16B canary] */
    uint8_t *buf = heap_caps_aligned_alloc(16, 50, MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL);
    if (!buf) {
        ESP_LOGE(TAG, "Failed to allocate aligned memory");
        return;
    }

    uint16_t *color_src = (uint16_t *)buf;
    uint8_t *canary_before = buf + 2;
    // align to 16
    canary_before = (uint8_t *)(((uintptr_t)canary_before + 15) & ~15);
    uint8_t *dst = canary_before + 16;
    uint8_t *canary_after = dst + 16;

    /* Fill canaries */
    memset(canary_before, 0xAA, 16);
    memset(canary_after, 0x55, 16);

    /* RGB565 color: 0xF800 (red), byte-swapped for framebuffer = 0x00F8 */
    *color_src = 0xF800;  /* Native RGB565 */
    uint16_t swapped = (uint16_t)(((*color_src) << 8) | ((*color_src) >> 8));  /* 0x00F8 */

    /* Clear destination */
    memset(dst, 0, 16);

    /* Call assembly routine: broadcast color to all 8 lanes, store 16 bytes */
    int ret = pie_test_vldbc_16_vst_128(color_src, dst);
    (void)ret;

    /* Verify all 8 pixels in destination are the swapped color */
    bool ok = true;
    uint16_t *dst16 = (uint16_t *)dst;
    for (int i = 0; i < 8; i++) {
        if (dst16[i] != swapped) {
            ESP_LOGE(TAG, "Pixel %d: got 0x%04x, expected 0x%04x", i, dst16[i], swapped);
            ok = false;
        }
    }

    /* Verify canaries */
    for (int i = 0; i < 16; i++) {
        if (canary_before[i] != 0xAA) {
            ESP_LOGE(TAG, "Canary before corrupted at [%d]: 0x%02x", i, canary_before[i]);
            ok = false;
        }
        if (canary_after[i] != 0x55) {
            ESP_LOGE(TAG, "Canary after corrupted at [%d]: 0x%02x", i, canary_after[i]);
            ok = false;
        }
    }

    if (ok) {
        ESP_LOGI(TAG, "Test 2 PASSED: Broadcast load + 128-bit store works correctly");
    } else {
        ESP_LOGE(TAG, "Test 2 FAILED");
    }

    free(buf);
}

/* -------------------------------------------------------------------------- */
/* Test 3: 64-bit Load/Store (4 pixels) with esp.vld.h.64.ip / esp.vst.h.64.ip */
/* -------------------------------------------------------------------------- */

static void test_vld_vst_h64_ip(void)
{
    ESP_LOGI(TAG, "=== Test 3: esp.vld.h.64.ip / esp.vst.h.64.ip ===");

    /* Allocate one 32-byte buffer: [8B canary][8B src][8B dst][8B canary] */
    uint8_t *buf = heap_caps_aligned_alloc(8, 32, MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL);
    if (!buf) {
        ESP_LOGE(TAG, "Failed to allocate aligned memory");
        return;
    }

    uint8_t *canary_before = buf;
    uint8_t *src = buf + 8;
    uint8_t *dst = buf + 16;
    uint8_t *canary_after = buf + 24;

    memset(canary_before, 0xAA, 8);
    memset(canary_after, 0x55, 8);

    for (int i = 0; i < 8; i++) {
        src[i] = (uint8_t)(i * 31);
    }

    memset(dst, 0, 8);

    int ret = pie_test_vld_vst_h64_ip(src, dst);
    (void)ret;

    bool ok = true;
    for (int i = 0; i < 8; i++) {
        if (dst[i] != (uint8_t)(i * 31)) {
            ESP_LOGE(TAG, "Mismatch at dst[%d]: got 0x%02x, expected 0x%02x",
                     i, dst[i], (uint8_t)(i * 31));
            ok = false;
        }
    }

    for (int i = 0; i < 8; i++) {
        if (canary_before[i] != 0xAA || canary_after[i] != 0x55) {
            ESP_LOGE(TAG, "Canary corrupted");
            ok = false;
        }
    }

    if (ok) {
        ESP_LOGI(TAG, "Test 3 PASSED: 64-bit high-half load/store works correctly");
    } else {
        ESP_LOGE(TAG, "Test 3 FAILED");
    }

    free(buf);
}

/* -------------------------------------------------------------------------- */
/* Test 4: Vector Signed Saturating Add (esp.vadds.s32)                       */
/* -------------------------------------------------------------------------- */

static void test_vadds_s32(void)
{
    ESP_LOGI(TAG, "=== Test 4: esp.vadds.s32 (4x 32-bit lanes) ===");

    /* Initialize two QR registers with 4x 32-bit values each */
    int32_t a_data[4] = {100, 200, 300, 400};
    int32_t b_data[4] = {50, -100, 1000000000, -2000000000};

    /* Align to 16 bytes for esp.vld.128.ip */
    int32_t *a_aligned = heap_caps_aligned_alloc(16, 16, MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL);
    int32_t *b_aligned = heap_caps_aligned_alloc(16, 16, MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL);
    int32_t *r_aligned = heap_caps_aligned_alloc(16, 16, MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL);

    if (!a_aligned || !b_aligned || !r_aligned) {
        ESP_LOGE(TAG, "Failed to allocate aligned memory");
        return;
    }

    memcpy(a_aligned, a_data, 16);
    memcpy(b_aligned, b_data, 16);

    int ret = pie_test_vadds_s32(a_aligned, b_aligned, r_aligned);
    (void)ret;

    /* Expected with saturation: INT32_MAX = 2147483647, INT32_MIN = -2147483648 */
    int32_t expected[4] = {
        150,           /* 100 + 50 */
        100,           /* 200 + (-100) */
        2147483647,    /* 300 + 1000000000 -> saturates to INT32_MAX */
        -2147483648    /* 400 + (-2000000000) -> saturates to INT32_MIN */
    };

    bool ok = true;
    for (int i = 0; i < 4; i++) {
        if (r_aligned[i] != expected[i]) {
            ESP_LOGE(TAG, "Lane %d: got %d, expected %d", i, r_aligned[i], expected[i]);
            ok = false;
        }
    }

    if (ok) {
        ESP_LOGI(TAG, "Test 4 PASSED: VADDS.S32 saturation works correctly");
    } else {
        ESP_LOGE(TAG, "Test 4 FAILED");
    }

    free(a_aligned);
    free(b_aligned);
    free(r_aligned);
}

/* -------------------------------------------------------------------------- */
/* Test 5: Vector Compare + Bitwise Operations (VCMP + ANDQ + NOTQ)          */
/* -------------------------------------------------------------------------- */

static void test_vcmp_andq_notq(void)
{
    ESP_LOGI(TAG, "=== Test 5: esp.vcmp.lt.s32 + esp.notq + esp.andq ===");

    /* Test edge function coverage mask generation */
    int32_t edge0[4] = {10, -5, 0, 100};
    int32_t edge1[4] = {20, 15, -1, 50};
    int32_t edge2[4] = {30, 25, 5, -10};
    int32_t zero[4] = {0, 0, 0, 0};

    /* Align all inputs to 16 bytes */
    int32_t *e0 = heap_caps_aligned_alloc(16, 16, MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL);
    int32_t *e1 = heap_caps_aligned_alloc(16, 16, MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL);
    int32_t *e2 = heap_caps_aligned_alloc(16, 16, MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL);
    int32_t *z = heap_caps_aligned_alloc(16, 16, MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL);
    uint32_t *m = heap_caps_aligned_alloc(16, 16, MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL);

    if (!e0 || !e1 || !e2 || !z || !m) {
        ESP_LOGE(TAG, "Failed to allocate aligned memory");
        return;
    }

    memcpy(e0, edge0, 16);
    memcpy(e1, edge1, 16);
    memcpy(e2, edge2, 16);
    memcpy(z, zero, 16);

    int ret = pie_test_vcmp_andq_notq(e0, e1, e2, z, m);
    (void)ret;

    /* Expected: lane 0: all >=0 -> 0xFFFFFFFF
     *           lane 1: edge0 < 0 -> 0x00000000
     *           lane 2: edge1 < 0 -> 0x00000000
     *           lane 3: edge2 < 0 -> 0x00000000 */
    uint32_t expected[4] = {0xFFFFFFFF, 0x00000000, 0x00000000, 0x00000000};

    bool ok = true;
    for (int i = 0; i < 4; i++) {
        if (m[i] != expected[i]) {
            ESP_LOGE(TAG, "Lane %d: got 0x%08x, expected 0x%08x", i, m[i], expected[i]);
            ok = false;
        }
    }

    if (ok) {
        ESP_LOGI(TAG, "Test 5 PASSED: Vector compare + bitwise ops work correctly");
    } else {
        ESP_LOGE(TAG, "Test 5 FAILED");
    }

    free(e0);
    free(e1);
    free(e2);
    free(z);
    free(m);
}

/* -------------------------------------------------------------------------- */
/* Test 6: PSRAM 128-bit Store Alignment Check                               */
/* -------------------------------------------------------------------------- */

static void test_psram_alignment(void)
{
    ESP_LOGI(TAG, "=== Test 6: PSRAM 128-bit Store Alignment ===");

    /* Allocate in PSRAM: [16B canary][16B dst][16B canary] */
    uint8_t *buf = heap_caps_aligned_alloc(16, 48, MALLOC_CAP_8BIT | MALLOC_CAP_SPIRAM);
    if (!buf) {
        ESP_LOGE(TAG, "Failed to allocate PSRAM");
        return;
    }

    uint8_t *canary_before = buf;
    uint8_t *dst = buf + 16;
    uint8_t *canary_after = buf + 32;

    memset(canary_before, 0xAA, 16);
    memset(canary_after, 0x55, 16);

    /* Broadcast a test color */
    uint16_t color = 0x1234;
    uint16_t swapped = (color << 8) | (color >> 8);

    memset(dst, 0, 16);

    int ret = pie_test_vldbc_16_vst_128(&swapped, dst);
    (void)ret;

    bool ok = true;
    uint16_t *dst16 = (uint16_t *)dst;
    for (int i = 0; i < 8; i++) {
        if (dst16[i] != swapped) {
            ESP_LOGE(TAG, "PSRAM pixel %d: got 0x%04x, expected 0x%04x", i, dst16[i], swapped);
            ok = false;
        }
    }

    for (int i = 0; i < 16; i++) {
        if (canary_before[i] != 0xAA || canary_after[i] != 0x55) {
            ESP_LOGE(TAG, "PSRAM canary corrupted at offset %d", i);
            ok = false;
        }
    }

    /* Check alignment of destination */
    if (((uintptr_t)dst) % 16 != 0) {
        ESP_LOGE(TAG, "Destination not 16-byte aligned: %p", dst);
        ok = false;
    }

    if (ok) {
        ESP_LOGI(TAG, "Test 6 PASSED: PSRAM 128-bit store with alignment works");
    } else {
        ESP_LOGE(TAG, "Test 6 FAILED");
    }

    free(buf);
}

/* -------------------------------------------------------------------------- */
/* Test 7: Misaligned Address Behavior (should align down)                   */
/* -------------------------------------------------------------------------- */

static void test_misaligned_address(void)
{
    ESP_LOGI(TAG, "=== Test 7: Misaligned Address Behavior ===");

    /* Allocate a larger buffer so we can test misaligned offsets */
    uint8_t *buf = heap_caps_aligned_alloc(16, 64, MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL);
    if (!buf) {
        ESP_LOGE(TAG, "Failed to allocate buffer");
        return;
    }

    /* Fill with known pattern */
    for (int i = 0; i < 64; i++) {
        buf[i] = (uint8_t)i;
    }

    /* Test address with offset 4 (not 16-byte aligned) */
    uint8_t *misaligned_src = buf + 4;
    uint8_t *misaligned_dst = buf + 32 + 4;

    /* The hardware should align down to 16-byte boundary */
    int ret = pie_test_misaligned(misaligned_src, misaligned_dst, buf, buf + 32);
    (void)ret;

    /* The load should have come from buf+0 (aligned down from buf+4)
     * The store should have gone to buf+32 (aligned down from buf+36) */
    bool ok = true;
    for (int i = 0; i < 16; i++) {
        if (buf[32 + i] != (uint8_t)i) {
            ESP_LOGE(TAG, "buf[32+%d] = 0x%02x, expected 0x%02x", i, buf[32 + i], (uint8_t)i);
            ok = false;
        }
    }

    /* Original data at buf+4 should be unchanged */
    for (int i = 0; i < 16; i++) {
        if (buf[4 + i] != (uint8_t)(4 + i)) {
            ESP_LOGE(TAG, "Source at buf+4 corrupted: buf[%d] = 0x%02x", 4 + i, buf[4 + i]);
            ok = false;
        }
    }

    if (ok) {
        ESP_LOGI(TAG, "Test 7 PASSED: Misaligned addresses correctly align down");
        ESP_LOGI(TAG, "  (This is expected PIE behavior - not a bug)");
    } else {
        ESP_LOGE(TAG, "Test 7 FAILED: Unexpected misaligned behavior");
    }

    free(buf);
}

/* -------------------------------------------------------------------------- */
/* Test 8: Benchmark Scalar vs PIE Stores                                    */
/* -------------------------------------------------------------------------- */

static void benchmark_stores(void)
{
    ESP_LOGI(TAG, "=== Test 8: Store Benchmark ===");

    const int iterations = 10000;
    const int pixels_per_iter = 8;  /* 8 pixels = 16 bytes */

    /* Internal RAM */
    uint8_t *dst_iram = heap_caps_aligned_alloc(16, 16, MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL);
    uint16_t color = 0xF800;
    uint16_t swapped = (color << 8) | (color >> 8);

    if (!dst_iram) {
        ESP_LOGE(TAG, "Failed to allocate IRAM buffer");
        return;
    }

    /* Benchmark 1: Scalar 16-bit stores */
    int64_t t0 = esp_timer_get_time();
    for (int iter = 0; iter < iterations; iter++) {
        uint16_t *p = (uint16_t *)dst_iram;
        for (int i = 0; i < pixels_per_iter; i++) {
            p[i] = swapped;
        }
    }
    int64_t t1 = esp_timer_get_time();
    int64_t scalar_us = t1 - t0;

    /* Benchmark 2: PIE 128-bit store with broadcast */
    t0 = esp_timer_get_time();
    for (int iter = 0; iter < iterations; iter++) {
        uint8_t *dst_ptr = dst_iram;
        pie_benchmark_store_128(&swapped, dst_ptr);
    }
    t1 = esp_timer_get_time();
    int64_t pie_us = t1 - t0;

    /* Benchmark 3: 32-bit paired stores */
    t0 = esp_timer_get_time();
    for (int iter = 0; iter < iterations; iter++) {
        uint32_t color32 = ((uint32_t)swapped << 16) | swapped;
        uint32_t *p = (uint32_t *)dst_iram;
        for (int i = 0; i < pixels_per_iter / 2; i++) {
            p[i] = color32;
        }
    }
    t1 = esp_timer_get_time();
    int64_t paired32_us = t1 - t0;

    ESP_LOGI(TAG, "Internal RAM (%d iterations x %d pixels):", iterations, pixels_per_iter);
    ESP_LOGI(TAG, "  Scalar 16-bit:  %lld us (%lld ns/pixel)", scalar_us, (scalar_us * 1000) / (iterations * pixels_per_iter));
    ESP_LOGI(TAG, "  PIE 128-bit:    %lld us (%lld ns/pixel)", pie_us, (pie_us * 1000) / (iterations * pixels_per_iter));
    ESP_LOGI(TAG, "  Paired 32-bit:  %lld us (%lld ns/pixel)", paired32_us, (paired32_us * 1000) / (iterations * pixels_per_iter));

    if (pie_us < scalar_us) {
        ESP_LOGI(TAG, "  PIE speedup vs scalar: %.2fx", (float)scalar_us / (float)pie_us);
    } else {
        ESP_LOGW(TAG, "  PIE slower than scalar: %.2fx", (float)pie_us / (float)scalar_us);
    }

    /* PSRAM benchmark */
    uint8_t *dst_psram = heap_caps_aligned_alloc(16, 16, MALLOC_CAP_8BIT | MALLOC_CAP_SPIRAM);
    if (dst_psram) {
        t0 = esp_timer_get_time();
        for (int iter = 0; iter < iterations; iter++) {
            uint16_t *p = (uint16_t *)dst_psram;
            for (int i = 0; i < pixels_per_iter; i++) {
                p[i] = swapped;
            }
        }
        t1 = esp_timer_get_time();
        int64_t scalar_psram_us = t1 - t0;

        t0 = esp_timer_get_time();
        for (int iter = 0; iter < iterations; iter++) {
            uint8_t *dst_ptr = dst_psram;
            pie_benchmark_store_128(&swapped, dst_ptr);
        }
        t1 = esp_timer_get_time();
        int64_t pie_psram_us = t1 - t0;

        ESP_LOGI(TAG, "PSRAM (%d iterations x %d pixels):", iterations, pixels_per_iter);
        ESP_LOGI(TAG, "  Scalar 16-bit:  %lld us (%lld ns/pixel)", scalar_psram_us, (scalar_psram_us * 1000) / (iterations * pixels_per_iter));
        ESP_LOGI(TAG, "  PIE 128-bit:    %lld us (%lld ns/pixel)", pie_psram_us, (pie_psram_us * 1000) / (iterations * pixels_per_iter));

        if (pie_psram_us < scalar_psram_us) {
            ESP_LOGI(TAG, "  PIE speedup vs scalar: %.2fx", (float)scalar_psram_us / (float)pie_psram_us);
        } else {
            ESP_LOGW(TAG, "  PIE slower than scalar: %.2fx", (float)pie_psram_us / (float)scalar_psram_us);
        }

        free(dst_psram);
    }

    free(dst_iram);
}

/* -------------------------------------------------------------------------- */
/* Test 9: Framebuffer Alignment Verification                                */
/* -------------------------------------------------------------------------- */

static void test_framebuffer_alignment(void)
{
    ESP_LOGI(TAG, "=== Test 9: Framebuffer Alignment Verification ===");

    /* This simulates the display driver's framebuffer allocation */
    extern uint16_t *display_fb_get(void);

    uint16_t *fb = display_fb_get();
    if (fb) {
        uintptr_t addr = (uintptr_t)fb;
        ESP_LOGI(TAG, "Framebuffer address: %p (0x%lx)", fb, addr);
        ESP_LOGI(TAG, "  16-byte aligned: %s", (addr & 15) == 0 ? "YES" : "NO");
        ESP_LOGI(TAG, "  8-byte aligned:  %s", (addr & 7) == 0 ? "YES" : "NO");
        ESP_LOGI(TAG, "  4-byte aligned:  %s", (addr & 3) == 0 ? "YES" : "NO");

        /* Row stride = 320 * 2 = 640 bytes */
        ESP_LOGI(TAG, "Row stride (bytes): %d", 320 * 2);
        ESP_LOGI(TAG, "  640 %% 16 = %d", 640 % 16);
        ESP_LOGI(TAG, "  640 %% 8 = %d", 640 % 8);

        /* For x pixel offset, address = fb + x*2
         * 16-byte aligned when (fb + 2*x) % 16 == 0
         * If fb is 16-byte aligned, this means x % 8 == 0 */
        if ((addr & 15) == 0) {
            ESP_LOGI(TAG, "  Aligned x positions for 128-bit store: x %% 8 == 0");
            ESP_LOGI(TAG, "  (x = 0, 8, 16, 24, ..., 312)");
        }
    } else {
        ESP_LOGW(TAG, "Framebuffer not initialized yet");
    }
}

/* -------------------------------------------------------------------------- */
/* Test Runner                                                                */
/* -------------------------------------------------------------------------- */

void pie_test_run_all(void)
{
    ESP_LOGI(TAG, "Starting ESP32-S3 PIE Instruction Validation Suite");
    ESP_LOGI(TAG, "=====================================================");

#if !(defined(CONFIG_IDF_TARGET_ESP32S3) || SOC_CPU_HAS_PIE)
    ESP_LOGE(TAG, "PIE not available on this target (SOC_CPU_HAS_PIE=0)");
    return;
#endif

    /* Enable PIE coprocessor before running tests */
    pie_enable();
    ESP_LOGI(TAG, "PIE coprocessor enabled");

    test_framebuffer_alignment();
    test_vld_vst_128_ip();
    test_vldbc_16_vst_128();
    test_vld_vst_h64_ip();
    test_vadds_s32();
    test_vcmp_andq_notq();
    test_psram_alignment();
    test_misaligned_address();
    benchmark_stores();

    ESP_LOGI(TAG, "=====================================================");
    ESP_LOGI(TAG, "PIE Validation Suite Complete");
}