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
    /* Configure FXSAVE or validated XSAVE before any task context exists. */
    movq %rdi, %r12
    call starstruck_x64_xstate_initialize
    testl %eax, %eax
    jz .Lentry_xstate_failure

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
    .asciz "STARSTRUCKOS: CPU lacks required x87/SSE state support\r\n"

.section .note.GNU-stack,"",@progbits
