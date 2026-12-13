.text
.p2align 4
.globl starstruck_x64_task_context_switch_asm
.type starstruck_x64_task_context_switch_asm, @function
starstruck_x64_task_context_switch_asm:
    /* Preserve the outgoing task's complete legacy x87/MMX/SSE register file. */
    fxsave64 96(%rdi)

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

    /* Restore the destination's extended and integer state before resuming. */
    fxrstor64 96(%rsi)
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
