/* The loops of kitten_kernels.c on the P4's 128-bit SIMD.
 * - SIMD takes addresses and shifts only in x8 to x15: s0, s1, a0 to a5.
 * - Loads and stores ignore the lowest 4 bits of an address.
 * - esp.vmul.s16 shifts by SAR, rounds down and saturates; esp.vadd.s16 and esp.vsub.s16 saturate. */
    .text
/* Chips before rev v3.0 have no min and max (Zbb). */
.macro LARGER x, y                  /* x = max(x, y) */
#if __riscv_zbb
    max     \x, \x, \y
#else
    bge     \x, \y, 9f
    mv      \x, \y
9:
#endif
.endm
.macro CLAMP16 x                    /* to 16 bits: t5 is 32767, t6 is -32768 */
#if __riscv_zbb
    min     \x, \x, t5
#else
    ble     \x, t5, 9f
    mv      \x, t5
9:
#endif
    LARGER  \x, t6
.endm

.macro FUNC name
    .global \name
    .type   \name, @function
    .align  4
\name:
.endm

/* void kitten_p4_dense_<inputs>(const int16_t *x, const int8_t *w, const int32_t *out, int16_t *y, int tokens, int step)
 * One output for all tokens: the weights come from PSRAM once. */
.macro DENSE name, inputs
FUNC \name
    lw      t0, 0(a2)
    lw      t1, 4(a2)
    mv      t2, a1
    mv      t4, a5
    li      t5, 32767
    li      t6, -32768
1:
    mv      a1, t2
    esp.zero.xacc
    esp.vldext.s8.ip q0, q1, a1, 16
    esp.vld.128.ip q2, a0, 16
    esp.vld.128.ip q3, a0, 16
    .set i, 0
    .rept \inputs / 16 - 1
    .if i & 1
    esp.vldext.s8.ip q0, q1, a1, 16
    esp.vmulas.s16.xacc.ld.ip q2, a0, 16, q4, q6
    esp.vmulas.s16.xacc.ld.ip q3, a0, 16, q5, q7
    .else
    esp.vldext.s8.ip q4, q5, a1, 16
    esp.vmulas.s16.xacc.ld.ip q6, a0, 16, q0, q2
    esp.vmulas.s16.xacc.ld.ip q7, a0, 16, q1, q3
    .endif
    .set i, i + 1
    .endr
    esp.vmulas.s16.xacc q4, q6
    esp.vmulas.s16.xacc q5, q7
    addi    a4, a4, -1
    esp.movx.r.xacc.l a5
    mulh    a5, a5, t0
    add     a5, a5, t1
    CLAMP16 a5
    sh      a5, 0(a3)
    add     a3, a3, t4
    bnez    a4, 1b
    ret
    .size \name, .-\name
.endm
    DENSE kitten_p4_dense_384, 384
    DENSE kitten_p4_dense_1024, 1024

/* int kitten_p4_scores(const int16_t *q, const int16_t *k, int n, int16_t *out, int shift) */
FUNC kitten_p4_scores
    mv      t2, a0
    mv      t3, a2
    mv      t4, a4
    li      t5, 32767
    li      t6, -32768
    mv      t0, t6
1:
    mv      a0, t2
    esp.zero.xacc
    esp.vld.128.ip q0, a0, 16
    esp.vld.128.ip q1, a1, 16
    .rept 3
    esp.vld.128.ip q2, a0, 16
    esp.vmulas.s16.xacc.ld.ip q3, a1, 16, q0, q1
    esp.vld.128.ip q0, a0, 16
    esp.vmulas.s16.xacc.ld.ip q1, a1, 16, q2, q3
    .endr
    esp.vld.128.ip q2, a0, 16
    esp.vmulas.s16.xacc.ld.ip q3, a1, 16, q0, q1
    addi    t3, t3, -1
    esp.vmulas.s16.xacc q2, q3
    esp.movx.r.xacc.l a5
    sra     a5, a5, t4
    CLAMP16 a5
    LARGER  t0, a5
    sh      a5, 0(a3)
    addi    a3, a3, 2
    bnez    t3, 1b
    mv      a0, t0
    ret
    .size kitten_p4_scores, .-kitten_p4_scores

/* int kitten_p4_exp(const int16_t *s, int16_t *w, int vecs, const curve_t *c, const int16_t *top, int shift) */
FUNC kitten_p4_exp
    addi    sp, sp, -16
    sw      s0, 12(sp)
    mv      t2, a2
    mv      t3, a3
    li      s0, 15
    esp.vld.128.ip q7, a4, 0        /* top */
    esp.vld.128.ip q6, a3, 16       /* cap */
    esp.vld.128.ip q5, a3, 16       /* half */
    esp.vld.128.ip q4, a3, 0        /* k */
    addi    t3, t3, 112             /* c[4] */
    li      a4, 1
    sh      a4, 0(sp)
    mv      a4, sp
    esp.zero.xacc
1:
    esp.vld.128.ip q0, a0, 16
    mv      a3, t3
    esp.vsub.s16 q0, q7, q0
    esp.movx.w.sar a5
    esp.vmin.s16 q0, q0, q6
    esp.vsub.s16 q0, q0, q5
    esp.vld.128.ip q1, a3, 16
    esp.vmul.s16 q0, q0, q4         /* the argument, -1 to 1 */
    esp.movx.w.sar s0
    .rept 4
    esp.vld.128.ip q2, a3, 16
    esp.vmul.s16 q1, q1, q0
    esp.vadd.s16 q1, q1, q2
    .endr
    esp.vmul.s16 q1, q1, q1
    esp.vldbc.16.ip q3, a4, 0
    esp.vmul.s16 q1, q1, q1
    addi    t2, t2, -1
    esp.vmul.s16 q1, q1, q1
    esp.vmulas.s16.xacc q1, q3
    esp.vst.128.ip q1, a1, 16
    bnez    t2, 1b
    esp.movx.r.xacc.l a0
    lw      s0, 12(sp)
    addi    sp, sp, 16
    ret
    .size kitten_p4_exp, .-kitten_p4_exp

/* void kitten_p4_mix(const int16_t *w, const int16_t *v, int pairs, int16_t *y, int factor): 64 weighted sums over the tokens */
FUNC kitten_p4_mix
    mv      t2, a0
    mv      t3, a1
    mv      t4, a4
    slli    t1, a2, 5               /* bytes a row */
    li      t0, 64
    li      t5, 32767
    li      t6, -32768
1:
    mv      a0, t2
    mv      a1, t3
    mv      a4, a2
    esp.zero.xacc
    esp.vld.128.ip q0, a0, 16
    esp.vld.128.ip q1, a1, 16
    esp.lp.setup 0, a4, 2f
    esp.vld.128.ip q2, a0, 16
    esp.vmulas.s16.xacc.ld.ip q3, a1, 16, q0, q1
    esp.vld.128.ip q0, a0, 16
2:
    esp.vmulas.s16.xacc.ld.ip q1, a1, 16, q2, q3
    add     t3, t3, t1
    esp.movx.r.xacc.l a4
    esp.movx.r.xacc.h a5
    srli    a4, a4, 8
    slli    a5, a5, 24
    or      a4, a4, a5
    mulh    a4, a4, t4
    addi    t0, t0, -1
    CLAMP16 a4
    sh      a4, 0(a3)
    addi    a3, a3, 2
    bnez    t0, 1b
    ret
    .size kitten_p4_mix, .-kitten_p4_mix

/* void kitten_p4_sum(const int16_t *x, const int16_t *d, int16_t *s, int vecs, const int16_t *factor, sums_t *o) */
FUNC kitten_p4_sum
    addi    sp, sp, -16
    sw      s0, 12(sp)
    li      s0, 1
    sh      s0, 0(sp)
    mv      s0, sp
    esp.vldbc.16.ip q7, s0, 0
    esp.vld.128.ip q6, a4, 0
    li      s0, 15
    esp.movx.w.sar s0
    mv      s0, a2
    mv      t0, a3
    esp.zero.xacc
1:
    esp.vld.128.ip q0, a0, 16
    esp.vld.128.ip q1, a1, 16
    esp.vmul.s16 q0, q0, q6
    addi    t0, t0, -1
    esp.vadd.s16 q0, q0, q1
    esp.vst.128.ip q0, a2, 16
    esp.vmulas.s16.xacc q0, q7
    bnez    t0, 1b
    esp.movx.r.xacc.l a4
    sw      a4, 0(a5)
    esp.zero.xacc
    esp.vld.128.ip q0, s0, 16
2:
    addi    a3, a3, -1
    esp.vmulas.s16.xacc.ld.ip q0, s0, 16, q0, q0
    bnez    a3, 2b
    esp.movx.r.xacc.l a4
    sw      a4, 4(a5)
    esp.movx.r.xacc.h a4
    sw      a4, 8(a5)
    lw      s0, 12(sp)
    addi    sp, sp, 16
    ret
    .size kitten_p4_sum, .-kitten_p4_sum

/* void kitten_p4_norm(const int16_t *s, int16_t *y, const int16_t *t, int vecs, const int16_t *mean_factor, int shift, int shift2) */
FUNC kitten_p4_norm
    esp.vld.128.ip q6, a4, 16
    esp.vld.128.ip q7, a4, 0
    mv      a4, a6
1:
    esp.vld.128.ip q0, a0, 16
    esp.movx.w.sar a5
    esp.vsub.s16 q0, q0, q6
    esp.vld.128.ip q1, a2, 16
    esp.vmul.s16 q0, q0, q7
    esp.movx.w.sar a4
    esp.vld.128.ip q2, a2, 16
    esp.vmul.s16 q0, q0, q1
    addi    a3, a3, -1
    esp.vadd.s16 q0, q0, q2
    esp.vst.128.ip q0, a1, 16
    bnez    a3, 1b
    ret
    .size kitten_p4_norm, .-kitten_p4_norm

/* void kitten_p4_gelu(int16_t *x, int vecs, const curve_t *c, int shift): max(x, 0) less a polynomial of |x| */
FUNC kitten_p4_gelu
    esp.vld.128.ip q7, a2, 16       /* cap */
    esp.vld.128.ip q6, a2, 16       /* half */
    esp.vld.128.ip q5, a2, 16       /* k */
    mv      t2, a2
    mv      t0, a1
    mv      a1, a0
    li      a4, 15
1:
    esp.vld.128.ip q0, a0, 16
    mv      a2, t2
    esp.zero.q q4
    esp.movx.w.sar a3
    esp.vsub.s16 q1, q4, q0
    esp.vmax.s16 q1, q1, q0
    esp.vmax.s16 q0, q0, q4
    esp.vmin.s16 q1, q1, q7
    esp.vsub.s16 q1, q1, q6
    esp.vld.128.ip q2, a2, 16
    esp.vmul.s16 q1, q1, q5
    esp.movx.w.sar a4
    .rept 8
    esp.vld.128.ip q3, a2, 16
    esp.vmul.s16 q2, q2, q1
    esp.vadd.s16 q2, q2, q3
    .endr
    esp.vld.128.ip q3, a2, 16
    addi    t0, t0, -1
    esp.vmul.s16 q2, q2, q3
    esp.vsub.s16 q0, q0, q2
    esp.vst.128.ip q0, a1, 16
    bnez    t0, 1b
    ret
    .size kitten_p4_gelu, .-kitten_p4_gelu

/* void kitten_p4_rows(const int16_t *x, const int8_t *w, const output_t *out, int16_t *y, int outputs, int sixteens) */
FUNC kitten_p4_rows
    addi    sp, sp, -16
    sw      s0, 12(sp)
    mv      t2, a0
    mv      t3, a4
    addi    t4, a5, -1
    li      t5, 32767
    li      t6, -32768
1:
    mv      a0, t2
    mv      s0, t4
    esp.zero.xacc
    esp.vldext.s8.ip q0, q1, a1, 16
    esp.vld.128.ip q2, a0, 16
    esp.vld.128.ip q3, a0, 16
    esp.lp.setup 0, s0, 2f
    esp.vmulas.s16.xacc.ld.ip q2, a0, 16, q0, q2
    esp.vmulas.s16.xacc.ld.ip q3, a0, 16, q1, q3
2:
    esp.vldext.s8.ip q0, q1, a1, 16
    esp.vmulas.s16.xacc q0, q2
    esp.vmulas.s16.xacc q1, q3
    lw      t0, 0(a2)
    lw      t1, 4(a2)
    addi    a2, a2, 8
    addi    t3, t3, -1
    esp.movx.r.xacc.l a5
    mulh    a5, a5, t0
    add     a5, a5, t1
    CLAMP16 a5
    sh      a5, 0(a3)
    addi    a3, a3, 2
    bnez    t3, 1b
    lw      s0, 12(sp)
    addi    sp, sp, 16
    ret
    .size kitten_p4_rows, .-kitten_p4_rows

/* void kitten_p4_conv_<channels>_<taps>(const int16_t *x, const int8_t *w, const output_t *out, int16_t *y, int step)
 * One frame, all outputs. */
.macro LOAD q
    .if (m % N) == N - 1
    esp.vld.128.xp \q, a0, a4
    .else
    esp.vld.128.ip \q, a0, 16
    .endif
    .set m, m + 1
.endm
.macro MACLOAD q, a, b
    .if (m % N) == N - 1
    esp.vmulas.s16.xacc.ld.xp \q, a0, a4, \a, \b
    .else
    esp.vmulas.s16.xacc.ld.ip \q, a0, 16, \a, \b
    .endif
    .set m, m + 1
.endm
.macro CONV name, vecs, taps
FUNC \name
    .set N, \vecs
    .set K, \vecs * \taps / 2
    mv      t2, a0
    li      t3, \vecs * 8
    li      t5, 32767
    li      t6, -32768
1:
    mv      a0, t2
    .set m, 0
    .set i, 0
    esp.zero.xacc
    esp.vldext.s8.ip q0, q1, a1, 16
    LOAD q2
    LOAD q3
    .rept K - 1
    .if i & 1
    esp.vldext.s8.ip q0, q1, a1, 16
    MACLOAD q2, q4, q6
    MACLOAD q3, q5, q7
    .else
    esp.vldext.s8.ip q4, q5, a1, 16
    MACLOAD q6, q0, q2
    MACLOAD q7, q1, q3
    .endif
    .set i, i + 1
    .endr
    .if i & 1
    esp.vmulas.s16.xacc q4, q6
    esp.vmulas.s16.xacc q5, q7
    .else
    esp.vmulas.s16.xacc q0, q2
    esp.vmulas.s16.xacc q1, q3
    .endif
    lw      t0, 0(a2)
    lw      t1, 4(a2)
    addi    a2, a2, 8
    addi    t3, t3, -1
    esp.movx.r.xacc.l a5
    mulh    a5, a5, t0
    add     a5, a5, t1
    CLAMP16 a5
    sh      a5, 0(a3)
    addi    a3, a3, 2
    bnez    t3, 1b
    ret
    .size \name, .-\name
.endm
    CONV kitten_p4_conv_32_3, 4, 3
    CONV kitten_p4_conv_32_11, 4, 11
    CONV kitten_p4_conv_64_3, 8, 3
    CONV kitten_p4_conv_64_7, 8, 7

/* void kitten_p4_snake(const int16_t *y, int16_t *u, const int16_t *t, int vecs, int frames, int shift, const int16_t *poly)
 * kitten_p4_shape: the same after an affine step */
.macro SNAKE name, affine
FUNC \name
    addi    sp, sp, -16
    sw      s0, 12(sp)
    sw      s1, 8(sp)
    mv      t3, a2
    mv      t5, a3
    mv      t6, a4
    mv      a2, a6
    esp.vld.128.ip q4, a2, 16
    esp.vld.128.ip q5, a2, 16
    esp.vld.128.ip q6, a2, 16
    li      a3, 16
    li      a4, 14
    li      s0, 0
    addi    s1, a5, 16
1:
    mv      a2, t3
    mv      t4, t5
2:
    esp.vld.128.ip q0, a0, 16
    .if \affine
    esp.vld.128.ip q1, a2, 16
    esp.vld.128.ip q2, a2, 16
    esp.movx.w.sar a5
    esp.vadd.s16 q0, q0, q1
    esp.vld.128.ip q1, a2, 16
    esp.vmul.s16 q0, q0, q2
    esp.vadd.s16 q0, q0, q1         /* q0: y */
    .endif
    esp.vld.128.ip q1, a2, 16
    esp.vld.128.ip q2, a2, 16
    esp.movx.w.sar s1
    esp.vadd.s16 q3, q0, q2
    esp.vmul.s16 q3, q3, q1         /* q3: whole periods */
    esp.movx.w.sar s0
    esp.vmul.s16 q2, q3, q2
    esp.vsub.s16 q7, q0, q2
    esp.vsub.s16 q7, q7, q2
    esp.vld.128.ip q2, a2, 16
    esp.vmul.s16 q2, q3, q2
    esp.movx.w.sar a5
    esp.vmul.s16 q7, q7, q1
    esp.vadd.s16 q1, q7, q2         /* q1: the phase in a period */
    esp.vld.128.ip q7, a2, 16
    esp.movx.w.sar a3
    esp.vmul.s16 q1, q1, q1
    esp.movx.w.sar a4
    esp.vmul.s16 q2, q1, q7
    esp.vadd.s16 q2, q2, q6
    esp.vmul.s16 q2, q2, q1
    esp.vadd.s16 q2, q2, q5
    esp.vmul.s16 q2, q2, q1
    esp.vadd.s16 q2, q2, q4
    esp.vld.128.ip q3, a2, 16
    esp.vmul.s16 q2, q2, q1         /* q2: sin^2 */
    esp.movx.w.sar s0
    esp.vmul.s16 q2, q2, q3
    esp.vld.128.ip q3, a2, 16
    esp.movx.w.sar a5
    esp.vmul.s16 q2, q2, q3
    addi    t4, t4, -1
    esp.vadd.s16 q0, q0, q2
    esp.vst.128.ip q0, a1, 16
    bnez    t4, 2b
    addi    t6, t6, -1
    bnez    t6, 1b
    lw      s0, 12(sp)
    lw      s1, 8(sp)
    addi    sp, sp, 16
    ret
    .size \name, .-\name
.endm
    SNAKE kitten_p4_snake, 0
    SNAKE kitten_p4_shape, 1

/* void kitten_p4_add(const int16_t *a, const int16_t *b, int16_t *y, int vecs) */
FUNC kitten_p4_add
    esp.vld.128.ip q0, a0, 16
    esp.vld.128.ip q1, a1, 16
    addi    a3, a3, -1
    esp.vadd.s16 q0, q0, q1
    esp.vst.128.ip q0, a2, 16
    bnez    a3, kitten_p4_add
    ret
    .size kitten_p4_add, .-kitten_p4_add

/* void kitten_p4_merge(const int16_t *a, const int16_t *b, const int16_t *t, int16_t *y, int vecs, int frames, const int16_t *slope) */
FUNC kitten_p4_merge
    mv      t3, a2
    mv      t5, a4
    mv      t6, a5
    mv      a4, a6
    esp.vld.128.ip q7, a4, 0
    li      a5, 15
    esp.movx.w.sar a5
1:
    mv      a2, t3
    mv      t4, t5
2:
    esp.vld.128.ip q0, a0, 16
    esp.vld.128.ip q2, a2, 16
    esp.vld.128.ip q1, a1, 16
    esp.vmul.s16 q0, q0, q2
    esp.vld.128.ip q3, a2, 16
    esp.vld.128.ip q4, a2, 16
    esp.vmul.s16 q1, q1, q3
    addi    t4, t4, -1
    esp.vadd.s16 q0, q0, q1
    esp.vadd.s16 q0, q0, q4
    esp.vmul.s16 q1, q0, q7
    esp.vmax.s16 q0, q0, q1
    esp.vst.128.ip q0, a3, 16
    bnez    t4, 2b
    addi    t6, t6, -1
    bnez    t6, 1b
    ret
    .size kitten_p4_merge, .-kitten_p4_merge
