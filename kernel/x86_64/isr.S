.section .text
.code64
.global starstruck_isr_default
.type starstruck_isr_default, @function
starstruck_isr_default:
    cli
    cld
    movw $0xE9, %dx
    leaq .Lexception_message(%rip), %rsi
.Lexception_write:
    lodsb
    testb %al, %al
    jz .Lexception_halt
    outb %al, %dx
    jmp .Lexception_write
.Lexception_halt:
    hlt
    jmp .Lexception_halt
.size starstruck_isr_default, .-starstruck_isr_default

.section .rodata
.Lexception_message:
    .asciz "STARSTRUCKOS: exception or interrupt received\r\n"

.section .note.GNU-stack,"",@progbits
