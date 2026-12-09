.section .text
.global _start
.type _start, @function
_start:
    testq %rdi, %rdi
    jz .Linvalid_boot_info
    cmpl $2, (%rdi)
    jne .Linvalid_boot_info
    cmpl $184, 4(%rdi)
    jne .Linvalid_boot_info
    leaq .Lvalid_message(%rip), %rsi
    jmp .Lwrite_message

.Linvalid_boot_info:
    leaq .Linvalid_message(%rip), %rsi

.Lwrite_message:
    movw $0xE9, %dx
.Lwrite_loop:
    lodsb
    testb %al, %al
    jz .Lhalt
    outb %al, %dx
    jmp .Lwrite_loop

.Lhalt:
    cli
.Lhalt_loop:
    hlt
    jmp .Lhalt_loop

.size _start, .-_start

.section .rodata
.Lvalid_message:
    .asciz "STARSTRUCK KERNEL: handoff reached\r\n"
.Linvalid_message:
    .asciz "STARSTRUCK KERNEL: invalid boot information\r\n"

.section .note.GNU-stack,"",@progbits
