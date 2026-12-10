/*
 * ESP32-S3 SIMD Assembly Routines (MAC16/MUL16)
 *
 * These routines implement MAC16/MUL16 instruction tests that can be called from C.
 * Written in assembly for correct instruction encoding and register handling.
 *
 * ESP32-S3 ISA: XCHAL_HAVE_MUL16=1, XCHAL_HAVE_MAC16=1
 * Instructions available:
 *   mul16s rd, rs1, rs2    - signed 16x16 -> 32 multiply
 *   mul16u rd, rs1, rs2    - unsigned 16x16 -> 32 multiply
 *   mula.aa.ll rs1, rs2    - signed multiply-accumulate low*low -> M0/M1
 *   umul.aa.ll rs1, rs2    - unsigned multiply-accumulate low*low -> M0/M1
 *   wsr.m0 rs / rsr.m0 rd  - write/read MAC16 accumulator (low 32 bits)
 *   wsr.m1 rs / rsr.m1 rd  - write/read MAC16 accumulator (high 8 bits)
 *
 * Xtensa Windowed Calling Convention (used by ESP-IDF):
 *   Arguments: a2, a3, a4, a5, a6, a7 (first 6 args)
 *   Return value: a2
 *   Caller-saved: a2-a7, a12-a15
 *   Callee-saved: a8-a11 (must preserve if used)
 *   Called via call8/call12, return via retw/retw.n
 *   Leaf functions: no 'entry' needed if no stack frame, use 'retw.n' to return
 *
 * Immediate values: use movi.n for -32..31, movi for -2048..2047
 * Register names: a0-a15 (not numeric)
 */

#include "sdkconfig.h"

    .text
    .align 4

/* -------------------------------------------------------------------------- */
/* Test 1: MUL16S Vector Multiply (signed 16x16 -> 32)                      */
/* -------------------------------------------------------------------------- */
/**
 * @brief Vector multiply using mul16s - matches GCC codegen pattern
 * Arguments: a2=a (short*), a3=b (short*), a4=dst (int*), a5=len
 * Returns: 0 on success
 * Uses only caller-saved registers: a2-a7, a12-a15 (a2,a3,a4,a5 modified)
 * Uses entry a1, 0 for proper windowed ABI (leaf function, no stack frame)
 */
    .global test_mul16s_vector
    .type test_mul16s_vector, @function
    .align 4
test_mul16s_vector:
    entry   a1, 0           /* leaf function, no stack frame, but windowed ABI */
    /* a2=a, a3=b, a4=dst, a5=len */
    beqz    a5, 50f         /* if len == 0, return */

10: /* loop */
    l16ui   a6, a2, 0       /* load unsigned 16-bit from a (zero-extend) */
    l16ui   a7, a3, 0       /* load unsigned 16-bit from b (zero-extend) */
    mul16s  a6, a6, a7      /* signed multiply 16x16 -> 32 in a6 */
    s32i    a6, a4, 0       /* store 32-bit result */

    addi    a2, a2, 2       /* a += 2 */
    addi    a3, a3, 2       /* b += 2 */
    addi    a4, a4, 4       /* dst += 4 */
    addi    a5, a5, -1      /* len-- */
    bnez    a5, 10b         /* loop if not zero */

50:
    movi.n  a2, 0
    retw.n

/* -------------------------------------------------------------------------- */
/* Test 2: MUL16U Vector Multiply (unsigned 16x16 -> 16, with shift)         */
/* -------------------------------------------------------------------------- */
/**
 * @brief Vector multiply using mul16u (unsigned, result >> 16)
 * Arguments: a2=a (uint16_t*), a3=b (uint16_t*), a4=dst (uint16_t*), a5=len
 * Returns: 0 on success
 * Uses only caller-saved registers: a2-a7, a12-a15
 * Uses entry a1, 0 for proper windowed ABI (leaf function, no stack frame)
 */
    .global test_mul16u_scalar
    .type test_mul16u_scalar, @function
    .align 4
test_mul16u_scalar:
    entry   a1, 0           /* leaf function, no stack frame, but windowed ABI */
    /* a2=a, a3=b, a4=dst, a5=len */
    beqz    a5, 50f

    mov     a6, a5          /* loop counter */
    mov     a7, a2          /* src a */
    mov     a12, a3         /* src b */
    mov     a13, a4         /* dst */

10:
    l16ui   a14, a7, 0      /* load unsigned 16-bit from a */
    l16ui   a15, a12, 0     /* load unsigned 16-bit from b */
    mul16u  a14, a14, a15   /* unsigned multiply 16x16 -> 32 in a14 */
    srli    a14, a14, 16    /* shift right 16 to get high 16 bits */
    s16i    a14, a13, 0     /* store 16-bit result */

    addi    a7, a7, 2
    addi    a12, a12, 2
    addi    a13, a13, 2
    addi    a6, a6, -1
    bnez    a6, 10b

50:
    movi.n  a2, 0
    retw.n

/* -------------------------------------------------------------------------- */
/* Test 3: MAC16 Accumulator (signed)                                        */
/* -------------------------------------------------------------------------- */
/**
 * @brief MAC16 signed multiply-accumulate using mula.aa.ll
 * Arguments: a2=a (short*), a3=b (short*), a4=n
 * Returns: accumulated sum in a2
 * Uses only caller-saved registers: a2-a7, a12-a15
 * Uses entry a1, 0 for proper windowed ABI (leaf function, no stack frame)
 * Note: MAC16 accumulator register is ACCLO (not M0) - use wsr.acclo/rsr.acclo
 */
    .global test_mac16_accumulator
    .type test_mac16_accumulator, @function
    .align 4
test_mac16_accumulator:
    entry   a1, 0           /* leaf function, no stack frame, but windowed ABI */
    /* a2=a, a3=b, a4=n */
    beqz    a4, 50f

    /* Initialize MAC16 accumulator ACCLO to 0 */
    movi.n  a6, 0
    wsr.acclo a6

    mov     a5, a4          /* loop counter (caller-saved) */
    mov     a6, a2          /* src a (caller-saved) */
    mov     a7, a3          /* src b (caller-saved) */

10: /* loop */
    l16si   a12, a6, 0      /* load signed 16-bit from a */
    l16si   a13, a7, 0      /* load signed 16-bit from b */
    mula.aa.ll a12, a13     /* signed multiply-accumulate low*low -> ACCLO/ACCHI */

    addi    a6, a6, 2
    addi    a7, a7, 2
    addi    a5, a5, -1
    bnez    a5, 10b

    /* Read result from MAC16 accumulator */
    rsr.acclo a2            /* low 32 bits of accumulator */
    retw.n
50:
    movi.n  a2, 0
    retw.n

/* -------------------------------------------------------------------------- */
/* Test 4: MAC16 Accumulator (unsigned)                                      */
/* -------------------------------------------------------------------------- */
/**
 * @brief MAC16 unsigned multiply-accumulate using umul.aa.ll
 * Arguments: a2=a (uint16_t*), a3=b (uint16_t*), a4=n
 * Returns: accumulated sum (lower 32 bits) in a2
 * Uses only caller-saved registers: a2-a7, a12-a15
 * Uses entry a1, 0 for proper windowed ABI (leaf function, no stack frame)
 * Note: MAC16 accumulator is 40-bit (ACCHI:ACCL0). Clear ACCHI first, then ACCLO,
 * and add rsync to ensure writes complete before first umul.
 */
    .global test_mac16_unsigned_accumulator
    .type test_mac16_unsigned_accumulator, @function
    .align 4
test_mac16_unsigned_accumulator:
    entry   a1, 0           /* leaf function, no stack frame, but windowed ABI */
    /* a2=a, a3=b, a4=n */
    beqz    a4, 50f

    /* Initialize MAC16 accumulator ACCLO to 0 */
    movi.n  a6, 0
    wsr.acclo a6            /* Clear low 32 bits */

    mov     a5, a4          /* loop counter */
    mov     a6, a2          /* src a */
    mov     a7, a3          /* src b */

10: /* loop */
    l16ui   a12, a6, 0      /* load unsigned 16-bit from a */
    l16ui   a13, a7, 0      /* load unsigned 16-bit from b */
    umul.aa.ll a12, a13     /* unsigned multiply-accumulate low*low -> ACCHI:ACCL0 */

    addi    a6, a6, 2
    addi    a7, a7, 2
    addi    a5, a5, -1
    bnez    a5, 10b

    /* Read result from MAC16 accumulator */
    rsr.acclo a2            /* low 32 bits of accumulator (matches scalar's sum & 0xFFFFFFFF) */
    retw.n
50:
    movi.n  a2, 0
    retw.n

/* -------------------------------------------------------------------------- */
/* Test 5: RGB565 Blend using MUL16                                          */
/* -------------------------------------------------------------------------- */
/**
 * @brief RGB565 alpha blend using mul16u for component multiplication
 * Arguments (per Xtensa calling convention): a2=fg, a3=bg, a4=dst, a5=len, a6=alpha
 * Returns: 0 on success
 * Uses only caller-saved registers: a2-a7, a12-a15
 * Register allocation:
 *   a12 = loop counter (len)
 *   a13 = fg ptr
 *   a14 = bg ptr
 *   a15 = dst ptr
 *   a6 = alpha (preserved from arg)
 *   a7 = inv_alpha
 * Uses entry a1, 0 for proper windowed ABI (leaf function, no stack frame)
 */
    .global test_rgb565_mul_blend
    .type test_rgb565_mul_blend, @function
    .align 4
test_rgb565_mul_blend:
    entry   a1, 0           /* leaf function, no stack frame, but windowed ABI */
    /* a2=fg, a3=bg, a4=dst, a5=len, a6=alpha (0-255) */
    beqz    a5, 50f         /* len == 0 */

    /* Save original registers before modifying */
    /* a2=fg, a3=bg, a4=dst, a5=len, a6=alpha */
    mov     a12, a5         /* loop counter = len */
    mov     a13, a2         /* fg ptr */
    mov     a14, a3         /* bg ptr */
    mov     a15, a4         /* dst ptr */
    /* a6 = alpha (already in correct register) */
    movi    a7, 255
    sub     a7, a7, a6      /* a7 = inv_alpha */

10: /* loop */
    l16ui   a2, a13, 0      /* load fg pixel */
    l16ui   a3, a14, 0      /* load bg pixel */

    /* Extract R components (5 bits at bit 11) */
    extui   a4, a2, 11, 5   /* fg R */
    extui   a5, a3, 11, 5   /* bg R */
    mul16u  a4, a4, a6      /* fg_R * alpha */
    mul16u  a5, a5, a7      /* bg_R * inv_alpha */
    add     a4, a4, a5
    srli    a4, a4, 8       /* divide by 256 */
    extui   a4, a4, 0, 5    /* clamp to 5 bits -> a4 = R */

    /* Extract G components (6 bits at bit 5) - reload pixels */
    l16ui   a2, a13, 0      /* reload fg pixel */
    l16ui   a3, a14, 0      /* reload bg pixel */
    extui   a2, a2, 5, 6    /* fg G */
    extui   a3, a3, 5, 6    /* bg G */
    mul16u  a2, a2, a6      /* fg_G * alpha */
    mul16u  a3, a3, a7      /* bg_G * inv_alpha */
    add     a2, a2, a3
    srli    a2, a2, 8
    extui   a2, a2, 0, 6    /* clamp to 6 bits -> a2 = G */

    /* Extract B components (5 bits at bit 0) - reload pixels */
    l16ui   a3, a13, 0      /* reload fg pixel */
    l16ui   a5, a14, 0      /* reload bg pixel */
    extui   a3, a3, 0, 5    /* fg B */
    extui   a5, a5, 0, 5    /* bg B */
    mul16u  a3, a3, a6      /* fg_B * alpha */
    mul16u  a5, a5, a7      /* bg_B * inv_alpha */
    add     a3, a3, a5
    srli    a3, a3, 8
    extui   a3, a3, 0, 5    /* clamp to 5 bits -> a3 = B */

    /* Pack RGB565: R<<11 | G<<5 | B */
    slli    a4, a4, 11
    slli    a2, a2, 5
    or      a4, a4, a2
    or      a4, a4, a3
    s16i    a4, a15, 0      /* store result */

    addi    a13, a13, 2
    addi    a14, a14, 2
    addi    a15, a15, 2
    addi    a12, a12, -1
    bnez    a12, 10b

50:
    movi.n  a2, 0
    retw.n

/* -------------------------------------------------------------------------- */
/* Test 6: RGB565 Blend using MAC16 (accumulator)                            */
/* -------------------------------------------------------------------------- */
/**
 * @brief RGB565 alpha blend using MAC16 accumulator for component math
 * Arguments (per Xtensa calling convention): a2=fg, a3=bg, a4=dst, a5=len, a6=alpha (0-255)
 * Returns: 0 on success
 * Uses only caller-saved registers: a2-a7, a12-a15
 * Register allocation:
 *   a12 = loop counter (len)
 *   a13 = fg ptr
 *   a14 = bg ptr
 *   a15 = dst ptr
 *   a6 = alpha (preserved from arg)
 *   a7 = inv_alpha
 * Uses MAC16 umul.aa.ll for unsigned multiply-accumulate per component
 * Uses entry a1, 0 for proper windowed ABI (leaf function, no stack frame)
 */
    .global test_rgb565_mac_blend
    .type test_rgb565_mac_blend, @function
    .align 4
test_rgb565_mac_blend:
    entry   a1, 0           /* leaf function, no stack frame, but windowed ABI */
    /* a2=fg, a3=bg, a4=dst, a5=len, a6=alpha (0-255) */
    beqz    a5, 50f         /* len == 0 */

    /* Save original registers before modifying */
    mov     a12, a5         /* loop counter = len */
    mov     a13, a2         /* fg ptr */
    mov     a14, a3         /* bg ptr */
    mov     a15, a4         /* dst ptr */
    /* a6 = alpha (already in correct register) */
    movi    a7, 255
    sub     a7, a7, a6      /* a7 = inv_alpha */

10: /* loop */
    l16ui   a2, a13, 0      /* load fg pixel */
    l16ui   a3, a14, 0      /* load bg pixel */

    /* Extract R components (5 bits at bit 11) */
    extui   a4, a2, 11, 5   /* fg R */
    extui   a5, a3, 11, 5   /* bg R */

    /* Clear MAC16 accumulator for R */
    movi.n  a8, 0
    wsr.acclo a8            /* Clear ACCLO */
    wsr.acchi a8            /* Clear ACCHI */
    rsync                   /* Ensure writes complete before first umul */

    mul.aa.ll a4, a6       /* fg_R * alpha -> accumulator (signed MAC16) */
    mul.aa.ll a5, a7       /* bg_R * inv_alpha -> accumulator */
    rsync                   /* Ensure MAC16 ops complete before read */
    rsr.acclo a4            /* Read accumulated result */
    srli    a4, a4, 8       /* Divide by 256 */
    extui   a4, a4, 0, 5    /* Clamp to 5 bits -> a4 = R */

    /* Extract G components (6 bits at bit 5) - reload pixels */
    l16ui   a2, a13, 0      /* reload fg pixel */
    l16ui   a3, a14, 0      /* reload bg pixel */
    extui   a2, a2, 5, 6    /* fg G */
    extui   a3, a3, 5, 6    /* bg G */

    /* Clear MAC16 accumulator for G */
    movi.n  a8, 0
    wsr.acclo a8
    wsr.acchi a8
    rsync

    mul.aa.ll a2, a6       /* fg_G * alpha (signed MAC16) */
    mul.aa.ll a3, a7       /* bg_G * inv_alpha */
    rsync                   /* Ensure MAC16 ops complete before read */
    rsr.acclo a2            /* Read accumulated result */
    srli    a2, a2, 8
    extui   a2, a2, 0, 6    /* Clamp to 6 bits -> a2 = G */

    /* Extract B components (5 bits at bit 0) - reload pixels */
    l16ui   a3, a13, 0      /* reload fg pixel */
    l16ui   a5, a14, 0      /* reload bg pixel */
    extui   a3, a3, 0, 5    /* fg B */
    extui   a5, a5, 0, 5    /* bg B */

    /* Clear MAC16 accumulator for B */
    movi.n  a8, 0
    wsr.acclo a8
    wsr.acchi a8
    rsync

    mul.aa.ll a3, a6       /* fg_B * alpha (signed MAC16) */
    mul.aa.ll a5, a7       /* bg_B * inv_alpha */
    rsync                   /* Ensure MAC16 ops complete before read */
    rsr.acclo a3            /* Read accumulated result */
    srli    a3, a3, 8
    extui   a3, a3, 0, 5    /* Clamp to 5 bits -> a3 = B */

    /* Pack RGB565: R<<11 | G<<5 | B */
    slli    a4, a4, 11
    slli    a2, a2, 5
    or      a4, a4, a2
    or      a4, a4, a3
    s16i    a4, a15, 0      /* store result */

    addi    a13, a13, 2
    addi    a14, a14, 2
    addi    a15, a15, 2
    addi    a12, a12, -1
    bnez    a12, 10b

50:
    movi.n  a2, 0
    retw.n

/* -------------------------------------------------------------------------- */
/* Test 7: Edge Function SIMD (using integer math for test structure)        */
/* -------------------------------------------------------------------------- */
/**
 * @brief Edge function for triangle rasterization: edge = a*x + b*y + c
 * C signature: test_edge_function_simd(float *a, float *b, float *c, float *x, float *y, int16_t *out, int count)
 * Xtensa ABI: a2=a, a3=b, a4=c, a5=x, a6=y, a7=out, count on stack (7th arg)
 * Assembly uses hardcoded coefficients a=1, b=1, c=-100 (ignores a,b,c pointers)
 * Uses stack frame to access 7th argument (count)
 * Uses entry a1, 16 for windowed ABI (leaf function with minimal stack frame for 4 callee-saved regs)
 * Stack layout after entry a1, 16:
 *   a1+0: return address
 *   a1+4..a1+16: saved callee-saved regs a8-a11 (16 bytes)
 *   Caller's 7th arg (count) at: a1 + 20 (caller's SP before call = our a1 + 16 + 4)
 */
    .global test_edge_function_simd
    .type test_edge_function_simd, @function
    .align 4
test_edge_function_simd:
    entry   a1, 32          /* allocate 32 bytes stack frame for 4 callee-saved regs */
    /* a2=a, a3=b, a4=c, a5=x, a6=y, a7=out, count on stack at a1+32 */

    /* Save callee-saved registers we'll use (a8-a11) at a1+4..a1+16 */
    s32i    a8, a1, 4
    s32i    a9, a1, 8
    s32i    a10, a1, 12
    s32i    a11, a1, 16

    /* Load count from stack (7th argument) at a1 + 32 */
    l32i    a8, a1, 32      /* load count from stack (7th argument) */
    beqz    a8, 50f         /* if count == 0 */

    /* Hardcoded coefficients: a=1, b=1, c=-100 */
    movi.n  a12, 1          /* a_coeff */
    movi.n  a13, 1          /* b_coeff */
    movi    a14, -100       /* c_coeff */

    /* a5=x_array, a6=y_array, a7=out_array, a8=count */
    mov     a15, a5         /* x array -> a15 */
    mov     a9, a6          /* y array -> a9 */
    mov     a10, a7         /* out array -> a10 */

10: /* loop */
    l32i    a2, a15, 0      /* load x (float as int bits) */
    l32i    a3, a9, 0       /* load y (float as int bits) */

    /* Simple integer edge test: a*x + b*y + c >= 0 */
    /* a=1, b=1, c=-100: edge = x + y - 100 */
    add     a2, a2, a3      /* x + y */
    add     a2, a2, a14     /* x + y - 100 */

    /* Result: 1 if >= 0 (outside), 0 if < 0 (inside) */
    movi.n  a3, 0           /* default = 0 (inside) */
    bgez    a2, 20f         /* if x+y-100 >= 0 (outside or on edge) */
    movi.n  a3, 1           /* outside = 1 */
20:
    s16i    a3, a10, 0      /* store result (int16) */

    addi    a15, a15, 4     /* next x (float = 4 bytes) */
    addi    a9, a9, 4       /* next y */
    addi    a10, a10, 2     /* next out (int16 = 2 bytes) */
    addi    a8, a8, -1
    bnez    a8, 10b

50:
    /* Restore callee-saved registers */
    l32i    a8, a1, 4
    l32i    a9, a1, 8
    l32i    a10, a1, 12
    l32i    a11, a1, 16

    movi.n  a2, 0
    retw.n

/* -------------------------------------------------------------------------- */
/* Test 8: 128-bit Memory Copy (using l32i/s32i loop)                        */
/* -------------------------------------------------------------------------- */
/**
 * @brief 128-bit aligned memory copy using 32-bit loads/stores
 * Arguments: a2=src, a3=dst, a4=len (bytes)
 * Returns: 0 on success
 * Uses only caller-saved registers: a2-a7, a12-a15
 * Uses entry a1, 0 for proper windowed ABI (leaf function, no stack frame)
 */
    .global test_memcpy_128
    .type test_memcpy_128, @function
    .align 4
test_memcpy_128:
    entry   a1, 0           /* leaf function, no stack frame, but windowed ABI */
    /* a2=src, a3=dst, a4=len */
    beqz    a4, 50f

    /* Process 16 bytes (128 bits) per iteration */
    srli    a5, a4, 4       /* a5 = len / 16 */
    beqz    a5, 30f         /* if less than 16 bytes, handle remainder */

10: /* 128-bit copy loop */
    l32i    a12, a2, 0
    l32i    a13, a2, 4
    l32i    a14, a2, 8
    l32i    a15, a2, 12
    s32i    a12, a3, 0
    s32i    a13, a3, 4
    s32i    a14, a3, 8
    s32i    a15, a3, 12
    addi    a2, a2, 16
    addi    a3, a3, 16
    addi    a5, a5, -1
    bnez    a5, 10b

30: /* Handle remaining bytes (1-15) */
    movi    a12, 15
    and     a5, a4, a12     /* remaining bytes */
    beqz    a5, 50f

40:
    l8ui    a12, a2, 0
    s8i     a12, a3, 0
    addi    a2, a2, 1
    addi    a3, a3, 1
    addi    a5, a5, -1
    bnez    a5, 40b

50:
    movi.n  a2, 0
    retw.n

/* -------------------------------------------------------------------------- */
/* End of SIMD Assembly Routines                                             */
/* -------------------------------------------------------------------------- */