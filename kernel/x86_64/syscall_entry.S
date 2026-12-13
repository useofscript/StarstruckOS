.section .text
.code64

/*
 * int 0x80 arrives from CPL3 with the hardware frame:
 * RIP, CS, RFLAGS, old RSP, old SS. Normalize it to the C frame ABI by
 * adding vector/error-code slots, then save every general-purpose register.
 * The DPL3 gate is used only by the controlled UEFI ring-3 smoke process.
 */
.global starstruck_x64_syscall_entry
.type starstruck_x64_syscall_entry, @function
starstruck_x64_syscall_entry:
    cli
    cld
    pushq $0
    pushq $0x80
    pushq %rax
    pushq %rcx
    pushq %rdx
    pushq %rbx
    pushq %rbp
    pushq %rsi
    pushq %rdi
    pushq %r8
    pushq %r9
    pushq %r10
    pushq %r11
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15

    /* The CPL3 hardware frame is mandatory for this entry point. */
    testb $3, 144(%rsp)
    jz .Lsyscall_entry_halt

    /* The TSS RSP0 is 16-byte aligned; this frame preserves call alignment. */
    movq %rsp, %rbx
    movq %rsp, %rdi
    /* C handlers must run with kernel data selectors. */
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    andq $-16, %rsp
    call starstruck_x64_syscall_entry_dispatch
    testl %eax, %eax
    jz .Lsyscall_entry_halt

    /* This entry is CPL3-only; restore the user data selectors before IRETQ. */
    movw $0x23, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movq %rbx, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %r11
    popq %r10
    popq %r9
    popq %r8
    popq %rdi
    popq %rsi
    popq %rbp
    popq %rbx
    popq %rdx
    popq %rcx
    popq %rax
    addq $16, %rsp
    iretq

.Lsyscall_entry_halt:
    cli
.Lsyscall_entry_halt_loop:
    hlt
    jmp .Lsyscall_entry_halt_loop
.size starstruck_x64_syscall_entry, .-starstruck_x64_syscall_entry

.section .note.GNU-stack,"",@progbits
