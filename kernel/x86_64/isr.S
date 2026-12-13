.section .text
.code64

.macro STARSTRUCK_ISR_NO_ERROR vector
.global starstruck_isr_\vector
.type starstruck_isr_\vector, @function
starstruck_isr_\vector:
    pushq $0
    pushq $\vector
    jmp starstruck_isr_common
.size starstruck_isr_\vector, .-starstruck_isr_\vector
.endm

.macro STARSTRUCK_ISR_ERROR vector
.global starstruck_isr_\vector
.type starstruck_isr_\vector, @function
starstruck_isr_\vector:
    /* The CPU has already pushed the exception error code. */
    pushq $\vector
    jmp starstruck_isr_common
.size starstruck_isr_\vector, .-starstruck_isr_\vector
.endm

STARSTRUCK_ISR_NO_ERROR 0
STARSTRUCK_ISR_NO_ERROR 1
STARSTRUCK_ISR_NO_ERROR 2
STARSTRUCK_ISR_NO_ERROR 3
STARSTRUCK_ISR_NO_ERROR 4
STARSTRUCK_ISR_NO_ERROR 5
STARSTRUCK_ISR_NO_ERROR 6
STARSTRUCK_ISR_NO_ERROR 7
STARSTRUCK_ISR_ERROR 8
STARSTRUCK_ISR_NO_ERROR 9
STARSTRUCK_ISR_ERROR 10
STARSTRUCK_ISR_ERROR 11
STARSTRUCK_ISR_ERROR 12
STARSTRUCK_ISR_ERROR 13
STARSTRUCK_ISR_ERROR 14
STARSTRUCK_ISR_NO_ERROR 15
STARSTRUCK_ISR_NO_ERROR 16
STARSTRUCK_ISR_ERROR 17
STARSTRUCK_ISR_NO_ERROR 18
STARSTRUCK_ISR_NO_ERROR 19
STARSTRUCK_ISR_ERROR 20
STARSTRUCK_ISR_ERROR 21
STARSTRUCK_ISR_NO_ERROR 22
STARSTRUCK_ISR_NO_ERROR 23
STARSTRUCK_ISR_NO_ERROR 24
STARSTRUCK_ISR_NO_ERROR 25
STARSTRUCK_ISR_NO_ERROR 26
STARSTRUCK_ISR_NO_ERROR 27
STARSTRUCK_ISR_NO_ERROR 28
STARSTRUCK_ISR_ERROR 29
STARSTRUCK_ISR_ERROR 30
STARSTRUCK_ISR_NO_ERROR 31

.global starstruck_isr_common
.type starstruck_isr_common, @function
starstruck_isr_common:
    cli
    cld
    /* Preserve every GPR so the controlled breakpoint probe can return. */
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
    /* Pass the complete normalized frame; CS identifies its origin. */
    movq %rsp, %rdi
    movq %rsp, %rbx
    /* Run kernel C handlers with kernel data selectors, not user selectors. */
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    andq $-16, %rsp
    call starstruck_exception_report
    testl %eax, %eax
    jz .Lexception_halt
    testb $3, 144(%rbx)
    jz .Lexception_kernel_segments
    movw $0x23, %ax
    jmp .Lexception_segments_ready
.Lexception_kernel_segments:
    movw $0x10, %ax
.Lexception_segments_ready:
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movq %rbx, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %r11
    popq %r10
    popq %r9
    popq %r8
    popq %rdi
    popq %rsi
    popq %rbp
    popq %rbx
    popq %rdx
    popq %rcx
    popq %rax
    addq $16, %rsp
    iretq
.Lexception_halt:
    cli
    hlt
    jmp .Lexception_halt
.size starstruck_isr_common, .-starstruck_isr_common


.global starstruck_syscall_stub
.type starstruck_syscall_stub, @function
starstruck_syscall_stub:
    pushq $0
    pushq $0x80
    jmp starstruck_syscall_common
.size starstruck_syscall_stub, .-starstruck_syscall_stub

.global starstruck_syscall_common
.type starstruck_syscall_common, @function
starstruck_syscall_common:
    cli
    cld
    /* The syscall ABI uses the same normalized 15-GPR frame as exceptions. */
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
    movq %rsp, %rdi
    movq %rsp, %rbx
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    andq $-16, %rsp
    call starstruck_syscall_report
    /* Syscall frames are accepted only from CPL3, so restore user selectors. */
    movw $0x23, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movq %rbx, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %r11
    popq %r10
    popq %r9
    popq %r8
    popq %rdi
    popq %rsi
    popq %rbp
    popq %rbx
    popq %rdx
    popq %rcx
    popq %rax
    addq $16, %rsp
    iretq
.size starstruck_syscall_common, .-starstruck_syscall_common

.macro STARSTRUCK_IRQ vector
.global starstruck_irq_\vector
.type starstruck_irq_\vector, @function
starstruck_irq_\vector:
    pushq $0
    pushq $((32 + \vector))
    jmp starstruck_irq_common
.size starstruck_irq_\vector, .-starstruck_irq_\vector
.endm

STARSTRUCK_IRQ 0
STARSTRUCK_IRQ 1
STARSTRUCK_IRQ 2
STARSTRUCK_IRQ 3
STARSTRUCK_IRQ 4
STARSTRUCK_IRQ 5
STARSTRUCK_IRQ 6
STARSTRUCK_IRQ 7
STARSTRUCK_IRQ 8
STARSTRUCK_IRQ 9
STARSTRUCK_IRQ 10
STARSTRUCK_IRQ 11
STARSTRUCK_IRQ 12
STARSTRUCK_IRQ 13
STARSTRUCK_IRQ 14
STARSTRUCK_IRQ 15

.global starstruck_irq_common
.type starstruck_irq_common, @function
starstruck_irq_common:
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
    movq 120(%rsp), %rdi
    movq %rsp, %rbx
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    andq $-16, %rsp
    call starstruck_irq_dispatch
    testb $3, 144(%rbx)
    jz .Lirq_kernel_segments
    movw $0x23, %ax
    jmp .Lirq_segments_ready
.Lirq_kernel_segments:
    movw $0x10, %ax
.Lirq_segments_ready:
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movq %rbx, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %r11
    popq %r10
    popq %r9
    popq %r8
    popq %rdi
    popq %rsi
    popq %rbp
    popq %rbx
    popq %rdx
    popq %rcx
    popq %rax
    addq $16, %rsp
    iretq
.size starstruck_irq_common, .-starstruck_irq_common

.global starstruck_isr_default
.type starstruck_isr_default, @function
starstruck_isr_default:
    cli
    cld
    movw $0xE9, %dx
    leaq .Lunexpected_message(%rip), %rsi
.Lunexpected_write:
    lodsb
    testb %al, %al
    jz .Lunexpected_halt
    outb %al, %dx
    jmp .Lunexpected_write
.Lunexpected_halt:
    hlt
    jmp .Lunexpected_halt
.size starstruck_isr_default, .-starstruck_isr_default

.section .rodata
.balign 8
.global starstruck_isr_stub_table
.type starstruck_isr_stub_table, @object
starstruck_isr_stub_table:
    .quad starstruck_isr_0
    .quad starstruck_isr_1
    .quad starstruck_isr_2
    .quad starstruck_isr_3
    .quad starstruck_isr_4
    .quad starstruck_isr_5
    .quad starstruck_isr_6
    .quad starstruck_isr_7
    .quad starstruck_isr_8
    .quad starstruck_isr_9
    .quad starstruck_isr_10
    .quad starstruck_isr_11
    .quad starstruck_isr_12
    .quad starstruck_isr_13
    .quad starstruck_isr_14
    .quad starstruck_isr_15
    .quad starstruck_isr_16
    .quad starstruck_isr_17
    .quad starstruck_isr_18
    .quad starstruck_isr_19
    .quad starstruck_isr_20
    .quad starstruck_isr_21
    .quad starstruck_isr_22
    .quad starstruck_isr_23
    .quad starstruck_isr_24
    .quad starstruck_isr_25
    .quad starstruck_isr_26
    .quad starstruck_isr_27
    .quad starstruck_isr_28
    .quad starstruck_isr_29
    .quad starstruck_isr_30
    .quad starstruck_isr_31
.size starstruck_isr_stub_table, .-starstruck_isr_stub_table

.balign 8
.global starstruck_irq_stub_table
.type starstruck_irq_stub_table, @object
starstruck_irq_stub_table:
    .quad starstruck_irq_0
    .quad starstruck_irq_1
    .quad starstruck_irq_2
    .quad starstruck_irq_3
    .quad starstruck_irq_4
    .quad starstruck_irq_5
    .quad starstruck_irq_6
    .quad starstruck_irq_7
    .quad starstruck_irq_8
    .quad starstruck_irq_9
    .quad starstruck_irq_10
    .quad starstruck_irq_11
    .quad starstruck_irq_12
    .quad starstruck_irq_13
    .quad starstruck_irq_14
    .quad starstruck_irq_15
.size starstruck_irq_stub_table, .-starstruck_irq_stub_table

.Lunexpected_message:
    .asciz "STARSTRUCKOS: unexpected interrupt\r\n"

/*
 * Synthetic IST-path probe. Vector 0x81 has no CPU error code; the C reporter
 * validates that the hardware switched RSP into the dedicated IST1 stack.
 */
.global starstruck_ist_test_stub
.type starstruck_ist_test_stub, @function
starstruck_ist_test_stub:
    cld
    pushq %rax
    pushq %rbx
    pushq %rcx
    pushq %rdx
    pushq %rsi
    pushq %rdi
    pushq %rbp
    pushq %r8
    pushq %r9
    pushq %r10
    pushq %r11
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    leaq 120(%rsp), %rdi
    movq %rsp, %r12
    andq $-16, %rsp
    call starstruck_ist_test_report
    movq %r12, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %r11
    popq %r10
    popq %r9
    popq %r8
    popq %rbp
    popq %rdi
    popq %rsi
    popq %rdx
    popq %rcx
    popq %rbx
    popq %rax
    iretq
.size starstruck_ist_test_stub, .-starstruck_ist_test_stub

.section .note.GNU-stack,"",@progbits
