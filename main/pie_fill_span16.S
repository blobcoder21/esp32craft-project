/*
 * ESP32-S3 PIE (128-bit vector) fill routine.
 *
 * void pie_fill_span16(uint16_t *dst, uint16_t color, int count);
 *
 * Fills a contiguous horizontal span of `count` RGB565 pixels with `color`.
 *
 * Xtensa Windowed ABI:
 *   a2 = dst   (uint16_t * framebuffer pointer)
 *   a3 = color (16-bit pre-swapped RGB565 color in low 16 bits)
 *   a4 = count (number of pixels to write)
 *
 * Returns: void.
 *
 * Notes:
 *   - Leaf function: uses only caller-saved registers (a2-a7) + vector q0.
 *   - No callee-saved registers are touched, so none need saving/restoring.
 *   - `entry a1, 32` allocates a 32-byte stack frame. sp+0 is reserved by
 *     `entry` for the return address, so the broadcast scratch slot is
 *     placed at sp+28 (2-byte aligned, clear of the return address).
 *   - `blezi` is NOT a valid Xtensa instruction; replaced with bltz+beqz.
 *   - ee.vldbc.16 broadcast and ee.vst.128.ip store-width/increment semantics
 *     assemble cleanly but their exact runtime behaviour must be confirmed
 *     against Xtensa/ESP-IDF PIE documentation and on hardware.
 */

#include "sdkconfig.h"

    .text
    .align 4

    .type pie_fill_span16, @function
    .global pie_fill_span16
pie_fill_span16:
    entry   a1, 32

    /* Bail early if count <= 0 (blezi is invalid on Xtensa; use bltz+beqz) */
    bltz    a4, .Ldone
    beqz    a4, .Ldone

    /* Pack color into 32-bit (color | (color << 16)) */
    extui   a3, a3, 0, 16           /* Ensure upper 16 bits of a3 are zero */
    slli    a5, a3, 16
    or      a3, a3, a5              /* a3 = [color | color] */

    /* Broadcast scratch slot at sp+28 (clear of return address at sp+0) */
    addi    a5, a1, 28

    /* Peel leading pixels until dst (a2) is 16-byte aligned (up to 7 pixels) */
.Lalign_head:
    extui   a6, a2, 0, 4            /* Check low 4 bits of dst address */
    beqz    a6, .Laligned           /* Jump if 16-byte aligned */
    s16i    a3, a2, 0               /* Write 1 pixel (2 bytes) */
    addi.n  a2, a2, 2               /* dst++ */
    addi.n  a4, a4, -1              /* count-- */
    beqz    a4, .Ldone
    j       .Lalign_head

.Laligned:
    /* Broadcast 16-bit color from scratch slot into all 8 lanes of q0 */
    s32i    a3, a5, 0               /* Store [color|color] at scratch slot */
    ee.vldbc.16 q0, a5              /* Broadcast 16-bit value at [a5] into q0 */

    /* Calculate number of 8-pixel (16-byte) chunks: a5 = count >> 3 */
    srli    a5, a4, 3
    beqz    a5, .Ltail

    /* Zero-overhead hardware loop: 8 pixels (16 bytes) per iteration */
    loopnez a5, .Lloop_end
    ee.vst.128.ip   q0, a2, 16      /* Store 16 bytes (8 pixels), dst += 16 */
.Lloop_end:

    /* Remainder pixels: a4 = count & 7 */
    extui   a4, a4, 0, 3
    beqz    a4, .Ldone

.Ltail:
    loopnez a4, .Ltail_end
    s16i    a3, a2, 0
    addi.n  a2, a2, 2
.Ltail_end:

.Ldone:
    retw.n
    .size pie_fill_span16, .-pie_fill_span16
