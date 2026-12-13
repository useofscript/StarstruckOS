.section .rodata
.balign 16

/*
 * Task A keeps YMM0 = all ones and YMM1 = zero across a cooperative syscall
 * yield. Task B uses the inverse values. Both verify their own registers after
 * the scheduler has run the other CPL3 task. Only AVX1 instructions are used.
 */
.global starstruck_user_xstate_a_start
.global starstruck_user_xstate_a_end
.type starstruck_user_xstate_a_start, @object
starstruck_user_xstate_a_start:
    vxorps %ymm1, %ymm1, %ymm1
    vcmpps $0, %ymm1, %ymm1, %ymm0

    movl $2, %eax
    int $0x80

    vxorps %ymm2, %ymm2, %ymm2
    vcmpps $0, %ymm2, %ymm2, %ymm3
    vxorps %ymm3, %ymm0, %ymm4
    vtestps %ymm4, %ymm4
    jnz .Lxstate_a_failed
    vtestps %ymm1, %ymm1
    jnz .Lxstate_a_failed

    vzeroupper
    movl $0, %eax
    movl $0xA1, %edi
    int $0x80
    ud2

.Lxstate_a_failed:
    vzeroupper
    movl $0, %eax
    movl $0xE1, %edi
    int $0x80
    ud2
starstruck_user_xstate_a_end:
.size starstruck_user_xstate_a_start, starstruck_user_xstate_a_end - starstruck_user_xstate_a_start

.balign 16
.global starstruck_user_xstate_b_start
.global starstruck_user_xstate_b_end
.type starstruck_user_xstate_b_start, @object
starstruck_user_xstate_b_start:
    vxorps %ymm0, %ymm0, %ymm0
    vcmpps $0, %ymm0, %ymm0, %ymm1

    movl $2, %eax
    int $0x80

    vxorps %ymm2, %ymm2, %ymm2
    vcmpps $0, %ymm2, %ymm2, %ymm3
    vxorps %ymm0, %ymm2, %ymm4
    vtestps %ymm4, %ymm4
    jnz .Lxstate_b_failed
    vxorps %ymm1, %ymm3, %ymm5
    vtestps %ymm5, %ymm5
    jnz .Lxstate_b_failed

    vzeroupper
    movl $0, %eax
    movl $0xB1, %edi
    int $0x80
    ud2

.Lxstate_b_failed:
    vzeroupper
    movl $0, %eax
    movl $0xE2, %edi
    int $0x80
    ud2
starstruck_user_xstate_b_end:
.size starstruck_user_xstate_b_start, starstruck_user_xstate_b_end - starstruck_user_xstate_b_start

.section .note.GNU-stack,"",@progbits
