.section .text
.code64
.p2align 4
.globl starstruck_x64_user_iret_enter
.type starstruck_x64_user_iret_enter, @function
starstruck_x64_user_iret_enter:
    /*
     * The caller has validated the descriptor, private CR3, and TSS.RSP0.
     * Build the architectural five-slot IRETQ frame on the task's execution
     * stack. User interrupts use the separate lower TSS.RSP0 stack region.
     */
    cli
    cld
    movq %rdi, %rax
    pushq 32(%rax)       /* SS */
    pushq 24(%rax)       /* user RSP */
    pushq 16(%rax)       /* RFLAGS */
    pushq 8(%rax)        /* CS */
    pushq 0(%rax)        /* RIP */

    /* Load user data selectors before changing CPL. */
    movw $0x23, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs

    /* Do not expose any kernel FS/GS base to the initial user context. */
    xorl %eax, %eax
    xorl %edx, %edx
    movl $0xC0000100, %ecx
    wrmsr
    movl $0xC0000101, %ecx
    wrmsr
    movl $0xC0000102, %ecx
    wrmsr

    /* Start user code with a deterministic, zeroed general-register file. */
    xorq %rbx, %rbx
    xorq %rcx, %rcx
    xorq %rdx, %rdx
    xorq %rsi, %rsi
    xorq %rdi, %rdi
    xorq %rbp, %rbp
    xorq %r8, %r8
    xorq %r9, %r9
    xorq %r10, %r10
    xorq %r11, %r11
    xorq %r12, %r12
    xorq %r13, %r13
    xorq %r14, %r14
    xorq %r15, %r15
    xorq %rax, %rax
    iretq
    ud2
.size starstruck_x64_user_iret_enter, .-starstruck_x64_user_iret_enter

.section .note.GNU-stack,"",@progbits
