.text
.p2align 4
.globl starstruck_test_call_on_stack
.type starstruck_test_call_on_stack, @function
starstruck_test_call_on_stack:
    pushq %rbx
    pushq %rbp
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rsp, %r12
    movq %rdi, %r13
    movq %rsi, %r14
    movq %rdx, %r15
    movq %r13, %rsp
    andq $-16, %rsp
    movq %r15, %rdi
    call *%r14
    movq %r12, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbp
    popq %rbx
    ret
.size starstruck_test_call_on_stack, .-starstruck_test_call_on_stack

.section .note.GNU-stack,"",@progbits
