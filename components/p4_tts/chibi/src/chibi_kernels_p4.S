/* The products of chibi_kernels.h on the P4's 128-bit SIMD (Xesppie). Each step multiplies what an earlier one loaded, so
 * that no instruction waits for the load just before it, and nothing is read past the ends unless said. */
    .text

/* int32_t chibi_p4_dot_s16s8(const int16_t *x, const int8_t *w, int n) */
    .global chibi_p4_dot_s16s8
    .type   chibi_p4_dot_s16s8, @function
    .align  4
chibi_p4_dot_s16s8:
    esp.zero.xacc
    andi    a3, a2, 16
    beqz    a3, 1f
    esp.vldext.s8.ip q0, q1, a1, 16
    esp.vld.128.ip q2, a0, 16
    esp.vld.128.ip q3, a0, 16
    esp.vmulas.s16.xacc q0, q2
    esp.vmulas.s16.xacc q1, q3
1:
    srli    a2, a2, 5
    beqz    a2, 4f
    esp.vldext.s8.ip q0, q1, a1, 16
    esp.vld.128.ip q2, a0, 16
    esp.vld.128.ip q3, a0, 16
    addi    a2, a2, -1
    beqz    a2, 3f
2:
    esp.vldext.s8.ip q4, q5, a1, 16
    esp.vmulas.s16.xacc.ld.ip q6, a0, 16, q0, q2
    esp.vmulas.s16.xacc.ld.ip q7, a0, 16, q1, q3
    esp.vldext.s8.ip q0, q1, a1, 16
    esp.vmulas.s16.xacc.ld.ip q2, a0, 16, q4, q6
    esp.vmulas.s16.xacc.ld.ip q3, a0, 16, q5, q7
    addi    a2, a2, -1
    bnez    a2, 2b
3:
    esp.vldext.s8.ip q4, q5, a1, 16
    esp.vmulas.s16.xacc.ld.ip q6, a0, 16, q0, q2
    esp.vmulas.s16.xacc.ld.ip q7, a0, 16, q1, q3
    esp.vmulas.s16.xacc q4, q6
    esp.vmulas.s16.xacc q5, q7
4:
    esp.movx.r.xacc.l a0
    ret
    .size chibi_p4_dot_s16s8, .-chibi_p4_dot_s16s8

/* int32_t chibi_p4_dot_s16s16_256(const int16_t *a, const int16_t *b, int n) */
    .global chibi_p4_dot_s16s16_256
    .type   chibi_p4_dot_s16s16_256, @function
    .align  4
chibi_p4_dot_s16s16_256:
    esp.zero.xacc
    srli    a2, a2, 4
    beqz    a2, 3f
    esp.vld.128.ip q0, a0, 16
    esp.vld.128.ip q1, a1, 16
    addi    a2, a2, -1
    beqz    a2, 2f
1:
    esp.vld.128.ip q3, a1, 16
    esp.vmulas.s16.xacc.ld.ip q2, a0, 16, q0, q1
    esp.vld.128.ip q1, a1, 16
    esp.vmulas.s16.xacc.ld.ip q0, a0, 16, q2, q3
    addi    a2, a2, -1
    bnez    a2, 1b
2:
    esp.vld.128.ip q3, a1, 16
    esp.vmulas.s16.xacc.ld.ip q2, a0, 16, q0, q1
    esp.vmulas.s16.xacc q2, q3
3:
    esp.movx.r.xacc.l a0
    esp.movx.r.xacc.h a1            /* bits 32 to 39 */
    srli    a0, a0, 8
    slli    a1, a1, 24
    or      a0, a0, a1
    ret
    .size chibi_p4_dot_s16s16_256, .-chibi_p4_dot_s16s16_256

/* void chibi_p4_dot_rows_48(const int16_t *a, const int16_t *b, int count, int32_t *out)
 * Keeps `a` in six registers. Reads 32 bytes past the last row. */
    .global chibi_p4_dot_rows_48
    .type   chibi_p4_dot_rows_48, @function
    .align  4
chibi_p4_dot_rows_48:
    esp.vld.128.ip q0, a0, 16
    esp.vld.128.ip q1, a0, 16
    esp.vld.128.ip q2, a0, 16
    esp.vld.128.ip q3, a0, 16
    esp.vld.128.ip q4, a0, 16
    esp.vld.128.ip q5, a0, 16
    esp.vld.128.ip q6, a1, 16
    esp.vld.128.ip q7, a1, 16
1:
    esp.zero.xacc
    esp.vmulas.s16.xacc.ld.ip q6, a1, 16, q0, q6
    esp.vmulas.s16.xacc.ld.ip q7, a1, 16, q1, q7
    esp.vmulas.s16.xacc.ld.ip q6, a1, 16, q2, q6
    esp.vmulas.s16.xacc.ld.ip q7, a1, 16, q3, q7
    esp.vmulas.s16.xacc.ld.ip q6, a1, 16, q4, q6
    esp.vmulas.s16.xacc.ld.ip q7, a1, 16, q5, q7
    addi    a2, a2, -1
    esp.movx.r.xacc.l a5
    sw      a5, 0(a3)
    addi    a3, a3, 4
    bnez    a2, 1b
    ret
    .size chibi_p4_dot_rows_48, .-chibi_p4_dot_rows_48

/* void chibi_p4_dot_rows_64(const int16_t *a, const int16_t *b, int count, int32_t *out)
 * Reads 32 bytes past the last row. */
    .global chibi_p4_dot_rows_64
    .type   chibi_p4_dot_rows_64, @function
    .align  4
chibi_p4_dot_rows_64:
    esp.vld.128.ip q0, a0, 16
    esp.vld.128.ip q1, a0, 16
    esp.vld.128.ip q2, a0, 16
    esp.vld.128.ip q3, a0, 16
    mv      a4, a0                  /* the second half of `a` */
    esp.vld.128.ip q6, a1, 16
    esp.vld.128.ip q7, a1, 16
1:
    esp.zero.xacc
    esp.vmulas.s16.xacc.ld.ip q6, a1, 16, q0, q6
    esp.vmulas.s16.xacc.ld.ip q7, a1, 16, q1, q7
    esp.vld.128.ip q4, a0, 16
    esp.vmulas.s16.xacc.ld.ip q6, a1, 16, q2, q6
    esp.vld.128.ip q5, a0, 16
    esp.vmulas.s16.xacc.ld.ip q7, a1, 16, q3, q7
    esp.vmulas.s16.xacc.ld.ip q6, a1, 16, q4, q6
    esp.vld.128.ip q4, a0, 16
    esp.vmulas.s16.xacc.ld.ip q7, a1, 16, q5, q7
    esp.vld.128.ip q5, a0, 16
    mv      a0, a4
    esp.vmulas.s16.xacc.ld.ip q6, a1, 16, q4, q6
    addi    a2, a2, -1
    esp.vmulas.s16.xacc.ld.ip q7, a1, 16, q5, q7
    esp.movx.r.xacc.l a5
    sw      a5, 0(a3)
    addi    a3, a3, 4
    bnez    a2, 1b
    ret
    .size chibi_p4_dot_rows_64, .-chibi_p4_dot_rows_64
