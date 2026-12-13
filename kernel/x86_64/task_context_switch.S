.text
.p2align 4
.globl starstruck_x64_task_context_switch_asm
.type starstruck_x64_task_context_switch_asm, @function
starstruck_x64_task_context_switch_asm:
    /* Save the outgoing task's selected x87/SSE/AVX state. */
    cmpl $0, starstruck_x64_xstate_mode(%rip)
    jne .Lsave_xstate
    fxsave64 128(%rdi)
    jmp .Lsave_done
.Lsave_xstate:
    movq starstruck_x64_xstate_mask(%rip), %rax
    movq %rax, %rdx
    shrq $32, %rdx
    xsave64 128(%rdi)
.Lsave_done:

    /* Save the caller's post-return RSP and continuation address. */
    leaq 8(%rsp), %rax
    movq %rax, 0(%rdi)
    movq (%rsp), %rax
    movq %rax, 8(%rdi)
    movq %rbx, 16(%rdi)
    movq %rbp, 24(%rdi)
    movq %r12, 32(%rdi)
    movq %r13, 40(%rdi)
    movq %r14, 48(%rdi)
    movq %r15, 56(%rdi)
    movq $5, 80(%rdi) /* PREPARED | SAVED */

    /* Restore the destination's selected extended state before resuming. */
    cmpl $0, starstruck_x64_xstate_mode(%rip)
    jne .Lrestore_xstate
    fxrstor64 128(%rsi)
    jmp .Lrestore_done
.Lrestore_xstate:
    movq starstruck_x64_xstate_mask(%rip), %rax
    movq %rax, %rdx
    shrq $32, %rdx
    xrstor64 128(%rsi)
.Lrestore_done:
    movq 16(%rsi), %rbx
    movq 24(%rsi), %rbp
    movq 32(%rsi), %r12
    movq 40(%rsi), %r13
    movq 48(%rsi), %r14
    movq 56(%rsi), %r15
    movq 0(%rsi), %rsp
    jmp *8(%rsi)
.size starstruck_x64_task_context_switch_asm, .-starstruck_x64_task_context_switch_asm

.p2align 4
.globl starstruck_x64_task_start
.type starstruck_x64_task_start, @function
starstruck_x64_task_start:
    subq $8, %rsp
    movq %r13, %rdi
    call *%r12
    movq %rax, %rdi
    call *%r14
    ud2
.size starstruck_x64_task_start, .-starstruck_x64_task_start

.section .note.GNU-stack,"",@progbits
