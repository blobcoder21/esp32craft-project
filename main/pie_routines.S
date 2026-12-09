/*
 * ESP32-S3 PIE Assembly Routines
 *
 * These routines implement PIE instruction tests that can be called from C.
 * Written in assembly for correct instruction encoding and register handling.
 *
 * Instruction prefix: ee. (per ESP-IDF test_pie_routines.S)
 * Register names: q0-q7, a0-a15
 *
 * Calling Convention (for leaf functions without stack frame):
 *   Arguments: a0, a1, a2, a3, a4, a5 (first 6 args in caller's window)
 *   Return value: a2
 *
 * Note: These are leaf functions that don't use 'entry' instruction,
 * so they share the register window with the caller.
 * SOC_CPU_HAS_PIE is not defined in ESP-IDF for ESP32-S3 yet,
 * but the Xtensa LX7 core in ESP32-S3 does support PIE instructions.
 */

#include "sdkconfig.h"

    .text
    .align 4

/* -------------------------------------------------------------------------- */
/* Test 1: 128-bit Load/Store with ee.vld.128.ip / ee.vst.128.ip           */
/* -------------------------------------------------------------------------- */

/**
 * @brief Test 128-bit load/store (no post-increment for single op)
 *
 * @param src  Source buffer (16-byte aligned, at least 16 bytes)
 * @param dst  Destination buffer (16-byte aligned, at least 16 bytes)
 * @return 0 on success
 */
    .type pie_test_vld_vst_128_ip, @function
    .global pie_test_vld_vst_128_ip
pie_test_vld_vst_128_ip:
    /* a0 = src, a1 = dst */
    ee.vld.128.ip  q0, a0, 0     /* Load 16 bytes from src, no increment */
    ee.vst.128.ip  q0, a1, 0     /* Store 16 bytes to dst, no increment */
    movi.n  a2, 0                  /* Return 0 (success) */
    ret
    .size  pie_test_vld_vst_128_ip, .-pie_test_vld_vst_128_ip


/* -------------------------------------------------------------------------- */
/* Test 2: Broadcast Load (ee.vldbc.16) + 128-bit Store                     */
/* -------------------------------------------------------------------------- */

/**
 * @brief Test broadcast load + 128-bit store
 *
 * Broadcasts a 16-bit value to all 8 lanes of a QR register, then stores 16 bytes.
 *
 * @param color_ptr  Pointer to 16-bit color value (will be broadcast)
 * @param dst        Destination buffer (16-byte aligned, at least 16 bytes)
 */
    .type pie_test_vldbc_16_vst_128, @function
    .global pie_test_vldbc_16_vst_128
pie_test_vldbc_16_vst_128:
    /* a0 = color_ptr, a1 = dst */
    ee.vldbc.16    q0, a0          /* Broadcast 16-bit value at color_ptr to all 8 lanes of q0 */
    ee.vst.128.ip  q0, a1, 0       /* Store 16 bytes (8 pixels) to dst, no increment */
    movi.n  a2, 0
    ret
    .size  pie_test_vldbc_16_vst_128, .-pie_test_vldbc_16_vst_128


/* -------------------------------------------------------------------------- */
/* Test 3: 64-bit Load/Store (High half)                                     */
/* -------------------------------------------------------------------------- */

/**
 * @brief Test 64-bit high-half load/store
 *
 * @param src  Source buffer (8-byte aligned, at least 8 bytes)
 * @param dst  Destination buffer (8-byte aligned, at least 8 bytes)
 */
    .type pie_test_vld_vst_h64_ip, @function
    .global pie_test_vld_vst_h64_ip
pie_test_vld_vst_h64_ip:
    /* a0 = src, a1 = dst */
    ee.vld.h.64.ip  q0, a0, 0      /* Load 8 bytes into high half of q0, no increment */
    ee.vst.h.64.ip  q0, a1, 0      /* Store 8 bytes from high half of q0, no increment */
    movi.n  a2, 0
    ret
    .size  pie_test_vld_vst_h64_ip, .-pie_test_vld_vst_h64_ip


/* -------------------------------------------------------------------------- */
/* Test 4: Vector Signed Saturating Add (ee.vadds.s32)                      */
/* -------------------------------------------------------------------------- */

/**
 * @brief Test 4x 32-bit signed saturating add
 *
 * @param a      First vector (4 int32_t, 16-byte aligned)
 * @param b      Second vector (4 int32_t, 16-byte aligned)
 * @param dst    Destination (4 int32_t, 16-byte aligned)
 */
    .type pie_test_vadds_s32, @function
    .global pie_test_vadds_s32
pie_test_vadds_s32:
    /* a0 = a, a1 = b, a2 = dst */
    ee.vld.128.ip  q0, a0, 0
    ee.vld.128.ip  q1, a1, 0
    ee.vadds.s32   q2, q0, q1       /* Signed saturating add */
    ee.vst.128.ip  q2, a2, 0
    movi.n  a2, 0
    ret
    .size  pie_test_vadds_s32, .-pie_test_vadds_s32


/* -------------------------------------------------------------------------- */
/* Test 5: Vector Compare + Bitwise Operations                               */
/* -------------------------------------------------------------------------- */

/**
 * @brief Test vector compare (LT) + NOT + AND for edge coverage mask
 *
 * Computes: mask = (edge0 >= 0) & (edge1 >= 0) & (edge2 >= 0)
 * using: NOT(VCMP.LT(edge, zero))
 *
 * @param edge0  First edge vector (4 int32_t)
 * @param edge1  Second edge vector (4 int32_t)
 * @param edge2  Third edge vector (4 int32_t)
 * @param zero   Zero vector (4 int32_t)
 * @param mask   Output mask (4 uint32_t)
 */
    .type pie_test_vcmp_andq_notq, @function
    .global pie_test_vcmp_andq_notq
pie_test_vcmp_andq_notq:
    /* a0 = edge0, a1 = edge1, a2 = edge2, a3 = zero, a4 = mask */
    ee.vld.128.ip  q0, a0, 0      /* edge0 */
    ee.vld.128.ip  q1, a1, 0      /* edge1 */
    ee.vld.128.ip  q2, a2, 0      /* edge2 */
    ee.vld.128.ip  q3, a3, 0      /* zero */

    /* Compare each edge < 0 -> all 1s if true, all 0s if false */
    ee.vcmp.lt.s32  q4, q0, q3     /* q4 = edge0 < 0 */
    ee.vcmp.lt.s32  q5, q1, q3     /* q5 = edge1 < 0 */
    ee.vcmp.lt.s32  q6, q2, q3     /* q6 = edge2 < 0 */

    /* NOT to get >= 0 masks */
    ee.notq         q4, q4
    ee.notq         q5, q5
    ee.notq         q6, q6

    /* AND all three: inside = (e0>=0) & (e1>=0) & (e2>=0) */
    ee.andq         q7, q4, q5
    ee.andq         q7, q7, q6

    /* Store result */
    ee.vst.128.ip  q7, a4, 0

    movi.n  a2, 0
    ret
    .size  pie_test_vcmp_andq_notq, .-pie_test_vcmp_andq_notq


/* -------------------------------------------------------------------------- */
/* Test 6: PIE Store Benchmark Helper                                        */
/* -------------------------------------------------------------------------- */

/**
 * @brief Single PIE store iteration for benchmarking
 *
 * Broadcasts color and stores 8 pixels via 128-bit store.
 *
 * @param color_ptr  Pointer to 16-bit color
 * @param dst        Destination buffer (16-byte aligned)
 */
    .type pie_benchmark_store_128, @function
    .global pie_benchmark_store_128
pie_benchmark_store_128:
    /* a0 = color_ptr, a1 = dst */
    ee.vldbc.16    q0, a0
    ee.vst.128.ip  q0, a1, 0
    ret
    .size  pie_benchmark_store_128, .-pie_benchmark_store_128


/* -------------------------------------------------------------------------- */
/* Test 7: Misaligned Address Behavior                                       */
/* -------------------------------------------------------------------------- */

/**
 * @brief Test misaligned address behavior (should align down)
 *
 * @param misaligned_src  Source pointer with offset (e.g., +4)
 * @param misaligned_dst  Destination pointer with offset (e.g., +4)
 * @param aligned_src     Expected aligned source base (for verification)
 * @param aligned_dst     Expected aligned destination base (for verification)
 */
    .type pie_test_misaligned, @function
    .global pie_test_misaligned
pie_test_misaligned:
    /* a0 = misaligned_src, a1 = misaligned_dst, a2 = aligned_src, a3 = aligned_dst */
    ee.vld.128.ip  q0, a0, 0     /* Load from misaligned src (hardware aligns down) */
    ee.vst.128.ip  q0, a1, 0     /* Store to misaligned dst (hardware aligns down) */
    movi.n  a2, 0
    ret
    .size  pie_test_misaligned, .-pie_test_misaligned


/* -------------------------------------------------------------------------- */
/* QR Register Save/Restore (for context switch testing)                     */
/* -------------------------------------------------------------------------- */

/**
 * @brief Load all 8 QR registers from 128-byte aligned buffer
 *
 * @param src  16-byte aligned buffer of 128 bytes (8 * 16)
 */
    .type pie_load_q_regs, @function
    .global pie_load_q_regs
pie_load_q_regs:
    /* a0 = src */
    ee.vld.128.ip  q0, a0, 16
    ee.vld.128.ip  q1, a0, 16
    ee.vld.128.ip  q2, a0, 16
    ee.vld.128.ip  q3, a0, 16
    ee.vld.128.ip  q4, a0, 16
    ee.vld.128.ip  q5, a0, 16
    ee.vld.128.ip  q6, a0, 16
    ee.vld.128.ip  q7, a0, 16
    ret
    .size  pie_load_q_regs, .-pie_load_q_regs


/**
 * @brief Store all 8 QR registers to 128-byte aligned buffer
 *
 * @param dst  16-byte aligned buffer of 128 bytes
 */
    .type pie_store_q_regs, @function
    .global pie_store_q_regs
pie_store_q_regs:
    /* a0 = dst */
    ee.vst.128.ip  q0, a0, 16
    ee.vst.128.ip  q1, a0, 16
    ee.vst.128.ip  q2, a0, 16
    ee.vst.128.ip  q3, a0, 16
    ee.vst.128.ip  q4, a0, 16
    ee.vst.128.ip  q5, a0, 16
    ee.vst.128.ip  q6, a0, 16
    ee.vst.128.ip  q7, a0, 16
    ret
    .size  pie_store_q_regs, .-pie_store_q_regs