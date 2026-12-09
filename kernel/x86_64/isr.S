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
    /* Common stack layout: vector, error code, RIP, CS, RFLAGS. */
    movq 0(%rsp), %rdi
    movq 8(%rsp), %rsi
    movq 16(%rsp), %rdx
    andq $-16, %rsp
    call starstruck_exception_report
.Lexception_halt:
    cli
    hlt
    jmp .Lexception_halt
.size starstruck_isr_common, .-starstruck_isr_common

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
    movq %rsp, %rdi
    andq $-16, %rsp
    call starstruck_ist_test_report
.List_test_halt:
    cli
    hlt
    jmp .List_test_halt
.size starstruck_ist_test_stub, .-starstruck_ist_test_stub

.section .note.GNU-stack,"",@progbits
