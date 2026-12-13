.section .text
.code64
.global _start
.type _start, @function
_start:
    cld
    movw $0xE9, %dx
    leaq .Lentry_message(%rip), %rsi
.Lentry_write:
    lodsb
    testb %al, %al
    jz .Lentry_xstate
    outb %al, %dx
    jmp .Lentry_write

.Lentry_xstate:
    /* x86-64 requires FXSAVE/SSE; verify CPUID before enabling OS support. */
    movq %rdi, %r12
    movl $1, %eax
    cpuid
    btl $24, %edx
    jnc .Lentry_xstate_failure
    btl $25, %edx
    jnc .Lentry_xstate_failure

    /* Enable x87 FPU and OS-managed FXSAVE/SSE state; XSAVE remains disabled. */
    movq %cr0, %rax
    andq $-13, %rax
    orq $0x22, %rax
    movq %rax, %cr0
    movq %cr4, %rax
    orq $0x600, %rax
    movq %rax, %cr4

    movq %r12, %rdi
    call starstruck_kernel_main
.Lunexpected_return:
    cli
    hlt
    jmp .Lunexpected_return

.Lentry_xstate_failure:
    movw $0xE9, %dx
    leaq .Lxstate_failure_message(%rip), %rsi
.Lxstate_failure_write:
    lodsb
    testb %al, %al
    jz .Lentry_halt
    outb %al, %dx
    jmp .Lxstate_failure_write
.Lentry_halt:
    cli
    hlt
    jmp .Lentry_halt
.size _start, .-_start

.section .rodata
.Lentry_message:
    .asciz "STARSTRUCKOS: x86_64 entry reached\r\n"
.Lxstate_failure_message:
    .asciz "STARSTRUCKOS: CPU lacks required FXSAVE/SSE support\r\n"

.section .note.GNU-stack,"",@progbits
