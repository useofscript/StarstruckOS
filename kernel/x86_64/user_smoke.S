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

    /* duplicate(0x10001, 1): a second handle to the kernel's smoke object */
    movl $4, %eax
    movl $0x10001, %edi
    movl $1, %esi
    int $0x80
    testq %rax, %rax
    jle .Luser_failed
    movq %rax, %rbx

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

    /* yield() */
    movl $2, %eax
    int $0x80

    /* exit(0x5A) */
    movl $0, %eax
    movl $0x5A, %edi
    int $0x80
    ud2

.Luser_failed:
    /* exit(0xE1): a handle syscall returned the wrong result */
    movl $0, %eax
    movl $0xE1, %edi
    int $0x80
    ud2

.Luser_message:
    .ascii "STARSTRUCKOS: ring3 syscall smoke passed\r\n"
.Luser_message_end:
starstruck_user_smoke_end:
.size starstruck_user_smoke_start, starstruck_user_smoke_end - starstruck_user_smoke_start

.section .note.GNU-stack,"",@progbits
