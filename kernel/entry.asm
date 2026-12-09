; 32-bit kernel entry point. The linker places this section first.
BITS 32
GLOBAL _start
EXTERN kernel_main

SECTION .text.entry
_start:
    cli
    mov esp, 0x90000
    xor ebp, ebp
    call kernel_main

.hang:
    cli
    hlt
    jmp .hang
