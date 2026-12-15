.section .rodata
.balign 16

/*
 * Two ring-3 programs that talk through one channel. The kernel connects
 * them before they run: each gets one end as its first handle (0x10001,
 * STARSTRUCK_HANDLE_FIRST). The ping program sends "ping" and waits for
 * "pong"; the pong program waits for "ping" and answers "pong". While a
 * message has not arrived yet (EAGAIN) a program yields so the other can
 * run, at most 64 times. 16(%rsp) is a 64-byte receive buffer.
 */
.global starstruck_user_channel_ping_start
.global starstruck_user_channel_ping_end
.type starstruck_user_channel_ping_start, @object
starstruck_user_channel_ping_start:
    subq $80, %rsp
    movl $0x10001, %r12d

    /* channel_send(start handle, "ping", 4) */
    movl $6, %eax
    movq %r12, %rdi
    leaq .Lping_word(%rip), %rsi
    movl $4, %edx
    int $0x80
    testq %rax, %rax
    jne .Lping_failed

    movl $64, %r13d
.Lping_wait:
    /* channel_receive(start handle, buffer, 64) */
    movl $7, %eax
    movq %r12, %rdi
    leaq 16(%rsp), %rsi
    movl $64, %edx
    int $0x80
    cmpq $-11, %rax
    jne .Lping_got
    movl $2, %eax
    int $0x80
    decl %r13d
    jnz .Lping_wait
    jmp .Lping_failed
.Lping_got:
    cmpq $4, %rax
    jne .Lping_failed
    cmpl $0x676E6F70, 16(%rsp)
    jne .Lping_failed

    /* exit(0x50) */
    movl $0, %eax
    movl $0x50, %edi
    int $0x80
    ud2
.Lping_failed:
    movl $0, %eax
    movl $0xE2, %edi
    int $0x80
    ud2
.Lping_word:
    .ascii "ping"
starstruck_user_channel_ping_end:
.size starstruck_user_channel_ping_start, starstruck_user_channel_ping_end - starstruck_user_channel_ping_start

.balign 16
.global starstruck_user_channel_pong_start
.global starstruck_user_channel_pong_end
.type starstruck_user_channel_pong_start, @object
starstruck_user_channel_pong_start:
    subq $80, %rsp
    movl $0x10001, %r12d

    movl $64, %r13d
.Lpong_wait:
    movl $7, %eax
    movq %r12, %rdi
    leaq 16(%rsp), %rsi
    movl $64, %edx
    int $0x80
    cmpq $-11, %rax
    jne .Lpong_got
    movl $2, %eax
    int $0x80
    decl %r13d
    jnz .Lpong_wait
    jmp .Lpong_failed
.Lpong_got:
    cmpq $4, %rax
    jne .Lpong_failed
    cmpl $0x676E6970, 16(%rsp)
    jne .Lpong_failed

    /* channel_send(start handle, "pong", 4) */
    movl $6, %eax
    movq %r12, %rdi
    leaq .Lpong_word(%rip), %rsi
    movl $4, %edx
    int $0x80
    testq %rax, %rax
    jne .Lpong_failed

    /* exit(0x51) */
    movl $0, %eax
    movl $0x51, %edi
    int $0x80
    ud2
.Lpong_failed:
    movl $0, %eax
    movl $0xE3, %edi
    int $0x80
    ud2
.Lpong_word:
    .ascii "pong"
starstruck_user_channel_pong_end:
.size starstruck_user_channel_pong_start, starstruck_user_channel_pong_end - starstruck_user_channel_pong_start

.section .note.GNU-stack,"",@progbits
