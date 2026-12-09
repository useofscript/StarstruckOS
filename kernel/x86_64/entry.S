.section .text
.code64
.global _start
.type _start, @function
_start:
    cld
    call starstruck_kernel_main
.Lunexpected_return:
    cli
    hlt
    jmp .Lunexpected_return
.size _start, .-_start

.section .note.GNU-stack,"",@progbits
