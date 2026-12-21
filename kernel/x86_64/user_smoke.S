.section .rodata
.balign 16
.global starstruck_user_smoke_start
.global starstruck_user_smoke_end
.type starstruck_user_smoke_start, @object
starstruck_user_smoke_start:
    /* write(1, message, message_length) */
    movl $1, %eax
    movl $1, %edi
    leaq .Luser_message(%rip), %rsi
    movl $(.Luser_message_end - .Luser_message), %edx
    int $0x80

    /* 0(%rsp): the two channel handles; 16(%rsp): a 64-byte message buffer */
    subq $80, %rsp

    /* channel_create(&pair): ends A (r12) and B (r13) */
    movl $5, %eax
    movq %rsp, %rdi
    int $0x80
    testq %rax, %rax
    jne .Luser_failed
    movl 0(%rsp), %r12d
    movl 4(%rsp), %r13d

    /* duplicate(A, send): a copy of end A that can only send */
    movl $4, %eax
    movq %r12, %rdi
    movl $1, %esi
    int $0x80
    testq %rax, %rax
    jle .Luser_failed
    movq %rax, %rbx

    /* The copy has no receive right (EACCES). */
    movl $7, %eax
    movq %rbx, %rdi
    leaq 16(%rsp), %rsi
    movl $64, %edx
    int $0x80
    cmpq $-13, %rax
    jne .Luser_failed

    /* channel_send(copy, "ping", 4) */
    movl $6, %eax
    movq %rbx, %rdi
    leaq .Luser_ping(%rip), %rsi
    movl $4, %edx
    int $0x80
    testq %rax, %rax
    jne .Luser_failed

    /* close(copy) succeeds once ... */
    movl $3, %eax
    movq %rbx, %rdi
    int $0x80
    testq %rax, %rax
    jne .Luser_failed

    /* ... and the old number is dead afterwards (EBADF). */
    movl $3, %eax
    movq %rbx, %rdi
    int $0x80
    cmpq $-9, %rax
    jne .Luser_failed

    /* channel_receive(B, buffer, 64) gets the 4 bytes "ping" ... */
    movl $7, %eax
    movq %r13, %rdi
    leaq 16(%rsp), %rsi
    movl $64, %edx
    int $0x80
    cmpq $4, %rax
    jne .Luser_failed
    cmpl $0x676E6970, 16(%rsp)
    jne .Luser_failed

    /*
     * ... and then the inbox is empty while A is open. This program holds
     * A itself, so it must not sleep: with NO_WAIT (R10 = 1) it gets EAGAIN.
     * An unknown flag is EINVAL.
     */
    movl $7, %eax
    movq %r13, %rdi
    leaq 16(%rsp), %rsi
    movl $64, %edx
    movl $2, %r10d
    int $0x80
    cmpq $-22, %rax
    jne .Luser_failed
    movl $7, %eax
    movq %r13, %rdi
    leaq 16(%rsp), %rsi
    movl $64, %edx
    movl $1, %r10d
    int $0x80
    cmpq $-11, %rax
    jne .Luser_failed

    /* close(A): B now hears that the other end is gone (EPIPE). */
    movl $3, %eax
    movq %r12, %rdi
    int $0x80
    testq %rax, %rax
    jne .Luser_failed
    movl $7, %eax
    movq %r13, %rdi
    leaq 16(%rsp), %rsi
    movl $64, %edx
    int $0x80
    cmpq $-32, %rax
    jne .Luser_failed

    /* B stays open: the kernel closes it when the program ends. */

    /* yield() */
    movl $2, %eax
    int $0x80

    /* exit(0x5A) */
    movl $0, %eax
    movl $0x5A, %edi
    int $0x80
    ud2

.Luser_failed:
    /* exit(0xE1): a handle or channel syscall returned the wrong result */
    movl $0, %eax
    movl $0xE1, %edi
    int $0x80
    ud2

.Luser_ping:
    .ascii "ping"
.Luser_message:
    .ascii "STARSTRUCKOS: ring3 syscall smoke passed\r\n"
.Luser_message_end:
starstruck_user_smoke_end:
.size starstruck_user_smoke_start, starstruck_user_smoke_end - starstruck_user_smoke_start

.section .note.GNU-stack,"",@progbits
