.section .text
.global _start
.type _start, @function
.extern starstruck_kernel_early_init
_start:
    testq %rdi, %rdi
    jz .Linvalid_boot_info
    cmpl $2, (%rdi)
    jne .Linvalid_boot_info
    cmpl $184, 4(%rdi)
    jne .Linvalid_boot_info

    leaq .Lvalid_message(%rip), %rsi
    call .Lwrite_message
    call starstruck_kernel_early_init

    /* Exercise the installed IDT through a real software exception. */
    int3

.Lhalt:
    cli
.Lhalt_loop:
    hlt
    jmp .Lhalt_loop

.Linvalid_boot_info:
    leaq .Linvalid_message(%rip), %rsi
    call .Lwrite_message
    jmp .Lhalt

.Lwrite_message:
    movw $0xE9, %dx
.Lwrite_loop:
    lodsb
    testb %al, %al
    jz .Lwrite_done
    outb %al, %dx
    jmp .Lwrite_loop
.Lwrite_done:
    ret

.size _start, .-_start

.section .rodata
.Lvalid_message:
    .asciz "STARSTRUCK KERNEL: handoff reached\r\n"
.Linvalid_message:
    .asciz "STARSTRUCK KERNEL: invalid boot information\r\n"

.section .note.GNU-stack,"",@progbits
