.section .rodata
.balign 16

/*
 * Task A keeps YMM0 = all ones and YMM1 = zero across a cooperative syscall
 * yield. Task B uses the inverse values. Both verify their own registers after
 * the scheduler has run the other CPL3 task.
 */
.global starstruck_user_xstate_a_start
.global starstruck_user_xstate_a_end
.type starstruck_user_xstate_a_start, @object
starstruck_user_xstate_a_start:
    vpcmpeqd %ymm0, %ymm0, %ymm0
    vpxor %ymm1, %ymm1, %ymm1

    movl $2, %eax
    int $0x80

    vpcmpeqd %ymm2, %ymm2, %ymm2
    vpxor %ymm3, %ymm3, %ymm3
    vpcmpeqd %ymm0, %ymm2, %ymm4
    vptest %ymm4, %ymm2
    jnc .Lxstate_a_failed
    vpcmpeqd %ymm1, %ymm3, %ymm5
    vptest %ymm5, %ymm2
    jnc .Lxstate_a_failed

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
    vpxor %ymm0, %ymm0, %ymm0
    vpcmpeqd %ymm1, %ymm1, %ymm1

    movl $2, %eax
    int $0x80

    vpxor %ymm2, %ymm2, %ymm2
    vpcmpeqd %ymm3, %ymm3, %ymm3
    vpcmpeqd %ymm4, %ymm0, %ymm2
    vptest %ymm4, %ymm3
    jnc .Lxstate_b_failed
    vpcmpeqd %ymm5, %ymm1, %ymm3
    vptest %ymm5, %ymm3
    jnc .Lxstate_b_failed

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
