/*
 * Final x86-64 transition primitive.
 *
 * System V AMD64 arguments:
 *   RDI = new CR3, RSI = new stack top, RDX = kernel entry, RCX = boot info.
 *
 * This routine is deliberately not called by the current diagnostic loader.
 * The caller must have successfully completed ExitBootServices and validated
 * that every address touched below is mapped by the supplied page tables.
 */
.section .text
.code64
.global starstruck_x64_enter_kernel
.hidden starstruck_x64_enter_kernel
.type starstruck_x64_enter_kernel, @function
starstruck_x64_enter_kernel:
    cli
    cld

    /* Preserve transition arguments before MSR operations. */
    movq %rdi, %r8
    movq %rsi, %rsp
    andq $-16, %rsp
    movq %rdx, %r11
    movq %rcx, %rdi

    /* Enable execute-disable page permissions before loading the new CR3. */
    movl $0xC0000080, %ecx
    rdmsr
    orl $0x00000800, %eax
    wrmsr

    /* Ensure long-mode paging prerequisites and supervisor write protection. */
    movq %cr4, %rax
    orq $0x20, %rax
    movq %rax, %cr4
    movq %cr0, %rax
    orq $0x10000, %rax
    movq %rax, %cr0

    /*
     * Build the 10-byte GDTR on the new stack. The GDT lives in the EFI image's
     * data section, which the PE-section mapper includes in the identity map.
     */
    subq $16, %rsp
    movw $(starstruck_gdt_end - starstruck_gdt - 1), (%rsp)
    leaq starstruck_gdt(%rip), %rax
    movq %rax, 2(%rsp)
    lgdt (%rsp)

    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    xorw %ax, %ax
    movw %ax, %fs
    movw %ax, %gs

    /* Reload CS from the private 64-bit code descriptor. */
    pushq $0x08
    leaq .Lstarstruck_cs_ready(%rip), %rax
    pushq %rax
    lretq

.Lstarstruck_cs_ready:
    addq $16, %rsp
    movq %r8, %cr3
    jmp *%r11

.size starstruck_x64_enter_kernel, .-starstruck_x64_enter_kernel

.section .data
.balign 8
starstruck_gdt:
    .quad 0x0000000000000000
    .quad 0x00AF9A000000FFFF
    .quad 0x00CF92000000FFFF
starstruck_gdt_end:

.section .note.GNU-stack,"",@progbits
