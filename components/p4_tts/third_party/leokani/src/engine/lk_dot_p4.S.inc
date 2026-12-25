/* Leokani engine. MIT, Milliwatt Labs. */
    .text
    .global lk_p4_dot_s16s8
    .type   lk_p4_dot_s16s8, @function
    .align 4
lk_p4_dot_s16s8:

    esp.zero.xacc
    srli a3, a2, 4
    beqz a3, 2f
    esp.vldext.s8.ip q0, q1, a1, 16
    esp.vld.128.ip q2, a0, 16
1:
    esp.vld.128.ip q3, a0, 16
    esp.vmulas.s16.xacc q0, q2
    esp.vmulas.s16.xacc q1, q3
    addi a3, a3, -1
    beqz a3, 2f
    esp.vldext.s8.ip q0, q1, a1, 16
    esp.vld.128.ip q2, a0, 16
    j 1b
2:
    li a4, 0
    esp.srs.s.xacc a0, a4
    ret
    .size lk_p4_dot_s16s8, .-lk_p4_dot_s16s8

    .global lk_p4_dot_g32
    .type   lk_p4_dot_g32, @function
    .align 4
lk_p4_dot_g32:

    beqz a2, 4f
    li a4, 0
3:
    esp.zero.xacc
    esp.vldext.s8.ip q0, q1, a1, 16
    esp.vld.128.ip q2, a0, 16
    esp.vld.128.ip q3, a0, 16
    esp.vmulas.s16.xacc q0, q2
    esp.vmulas.s16.xacc q1, q3
    esp.vldext.s8.ip q0, q1, a1, 16
    esp.vld.128.ip q2, a0, 16
    esp.vld.128.ip q3, a0, 16
    esp.vmulas.s16.xacc q0, q2
    esp.vmulas.s16.xacc q1, q3
    esp.srs.s.xacc a5, a4
    sw a5, 0(a3)
    addi a3, a3, 4
    addi a2, a2, -1
    bnez a2, 3b
4:
    ret
    .size lk_p4_dot_g32, .-lk_p4_dot_g32
