/*
 * Ring-0 x86-64 exception entry stubs.
 * Error-code exceptions already have a CPU-pushed error code.
 * Other vectors receive a synthetic zero so the common entry has one layout.
 */
.section .text
.code64
.extern starstruck_exception_panic

.macro STARSTRUCK_ISR_NOERR number
.global starstruck_isr\number
.type starstruck_isr\number, @function
starstruck_isr\number:
    pushq $0
    pushq $\number
    jmp starstruck_isr_common
.endm

.macro STARSTRUCK_ISR_ERROR number
.global starstruck_isr\number
.type starstruck_isr\number, @function
starstruck_isr\number:
    pushq $\number
    jmp starstruck_isr_common
.endm

STARSTRUCK_ISR_NOERR 0
STARSTRUCK_ISR_NOERR 1
STARSTRUCK_ISR_NOERR 2
STARSTRUCK_ISR_NOERR 3
STARSTRUCK_ISR_NOERR 4
STARSTRUCK_ISR_NOERR 5
STARSTRUCK_ISR_NOERR 6
STARSTRUCK_ISR_NOERR 7
STARSTRUCK_ISR_ERROR 8
STARSTRUCK_ISR_NOERR 9
STARSTRUCK_ISR_ERROR 10
STARSTRUCK_ISR_ERROR 11
STARSTRUCK_ISR_ERROR 12
STARSTRUCK_ISR_ERROR 13
STARSTRUCK_ISR_ERROR 14
STARSTRUCK_ISR_NOERR 15
STARSTRUCK_ISR_NOERR 16
STARSTRUCK_ISR_ERROR 17
STARSTRUCK_ISR_NOERR 18
STARSTRUCK_ISR_NOERR 19
/* #VE (vector 20) pushes a CPU error code when delivered. */
STARSTRUCK_ISR_ERROR 20
STARSTRUCK_ISR_ERROR 21
STARSTRUCK_ISR_NOERR 22
STARSTRUCK_ISR_NOERR 23
STARSTRUCK_ISR_NOERR 24
STARSTRUCK_ISR_NOERR 25
STARSTRUCK_ISR_NOERR 26
STARSTRUCK_ISR_NOERR 27
STARSTRUCK_ISR_NOERR 28
STARSTRUCK_ISR_ERROR 29
STARSTRUCK_ISR_ERROR 30
STARSTRUCK_ISR_NOERR 31

/* All other IDT slots use a safe, normalized fatal fallback. */
.global starstruck_isr_default
.type starstruck_isr_default, @function
starstruck_isr_default:
    pushq $0
    pushq $255
    jmp starstruck_isr_common

.type starstruck_isr_common, @function
starstruck_isr_common:
    cld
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

    /* 15 saved registers precede the normalized vector/error pair. */
    movq 120(%rsp), %rdi
    movq 128(%rsp), %rsi
    andq $-16, %rsp
    call starstruck_exception_panic

.Lstarstruck_exception_halt:
    cli
    hlt
    jmp .Lstarstruck_exception_halt

.section .rodata
.balign 8
.global starstruck_isr_stub_table
.type starstruck_isr_stub_table, @object
starstruck_isr_stub_table:
    .quad starstruck_isr0
    .quad starstruck_isr1
    .quad starstruck_isr2
    .quad starstruck_isr3
    .quad starstruck_isr4
    .quad starstruck_isr5
    .quad starstruck_isr6
    .quad starstruck_isr7
    .quad starstruck_isr8
    .quad starstruck_isr9
    .quad starstruck_isr10
    .quad starstruck_isr11
    .quad starstruck_isr12
    .quad starstruck_isr13
    .quad starstruck_isr14
    .quad starstruck_isr15
    .quad starstruck_isr16
    .quad starstruck_isr17
    .quad starstruck_isr18
    .quad starstruck_isr19
    .quad starstruck_isr20
    .quad starstruck_isr21
    .quad starstruck_isr22
    .quad starstruck_isr23
    .quad starstruck_isr24
    .quad starstruck_isr25
    .quad starstruck_isr26
    .quad starstruck_isr27
    .quad starstruck_isr28
    .quad starstruck_isr29
    .quad starstruck_isr30
    .quad starstruck_isr31
.size starstruck_isr_stub_table, .-starstruck_isr_stub_table

.section .note.GNU-stack,"",@progbits
