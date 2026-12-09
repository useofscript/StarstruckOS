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
    jz .Lentry_ready
    outb %al, %dx
    jmp .Lentry_write

.Lentry_ready:
    call starstruck_kernel_main
.Lunexpected_return:
    cli
    hlt
    jmp .Lunexpected_return
.size _start, .-_start

.section .rodata
.Lentry_message:
    .asciz "STARSTRUCKOS: x86_64 entry reached\r\n"

.section .note.GNU-stack,"",@progbits
