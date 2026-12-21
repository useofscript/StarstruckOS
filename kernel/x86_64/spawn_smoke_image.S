/*
 * A complete, tiny static ELF program for the spawn boot smoke. It is built
 * by hand (one read+execute PT_LOAD segment covering the whole file) so the
 * kernel can start it with the same ELF loader that real programs will use.
 *
 * The program: the kernel hands it one channel end as its first handle
 * (0x10001). It waits for "ping" (channel receive sleeps until it arrives),
 * answers "pong" and exits with 0x52. Anything unexpected exits with 0xE4.
 */
.set SPAWN_IMAGE_BASE, 0x700000400000

.section .rodata
.balign 16
.global starstruck_spawn_smoke_image_start
.global starstruck_spawn_smoke_image_end
.type starstruck_spawn_smoke_image_start, @object
starstruck_spawn_smoke_image_start:
.Lelf:
    /* ELF header (64 bytes) */
    .byte 0x7f, 'E', 'L', 'F', 2, 1, 1, 0
    .quad 0
    .word 2                     /* e_type: ET_EXEC */
    .word 62                    /* e_machine: x86-64 */
    .long 1                     /* e_version */
    .quad SPAWN_IMAGE_BASE + (.Lcode - .Lelf)   /* e_entry */
    .quad .Lphdr - .Lelf        /* e_phoff */
    .quad 0                     /* e_shoff */
    .long 0                     /* e_flags */
    .word 64                    /* e_ehsize */
    .word 56                    /* e_phentsize */
    .word 1                     /* e_phnum */
    .word 0, 0, 0               /* e_shentsize, e_shnum, e_shstrndx */
.Lphdr:
    .long 1                     /* p_type: PT_LOAD */
    .long 5                     /* p_flags: R + X */
    .quad 0                     /* p_offset */
    .quad SPAWN_IMAGE_BASE      /* p_vaddr */
    .quad SPAWN_IMAGE_BASE      /* p_paddr */
    .quad .Lend - .Lelf         /* p_filesz */
    .quad .Lend - .Lelf         /* p_memsz */
    .quad 0x1000                /* p_align */
.Lcode:
    subq $80, %rsp
    movl $0x10001, %r12d
    /*
     * channel_receive(first handle, buffer, 64) sleeps until "ping" is
     * there, so -EAGAIN (it never slept) counts as a failure.
     */
    movl $7, %eax
    movq %r12, %rdi
    leaq 16(%rsp), %rsi
    movl $64, %edx
    int $0x80
    cmpq $4, %rax
    jne .Lfailed
    cmpl $0x676E6970, 16(%rsp)
    jne .Lfailed
    /* channel_send(first handle, "pong", 4) */
    movl $6, %eax
    movq %r12, %rdi
    leaq .Lpong(%rip), %rsi
    movl $4, %edx
    int $0x80
    testq %rax, %rax
    jne .Lfailed
    movl $0, %eax
    movl $0x52, %edi
    int $0x80
    ud2
.Lfailed:
    movl $0, %eax
    movl $0xE4, %edi
    int $0x80
    ud2
.Lpong:
    .ascii "pong"
.Lend:
starstruck_spawn_smoke_image_end:
.size starstruck_spawn_smoke_image_start, starstruck_spawn_smoke_image_end - starstruck_spawn_smoke_image_start

/*
 * A parent program for the spawn system call smoke. The kernel maps the ELF
 * image above, unchanged, read-only at SPAWN_PARENT_IMAGE_VA in the parent's
 * memory. The parent makes a channel, starts the image with spawn (system
 * call 8), passing one end, and gets a process handle for the child back. It
 * checks that the passed end left its own table, sends "ping", waits for
 * "pong", then sleeps until the child ends (process_wait, system call 9),
 * checks its exit status 0x52 and closes the process handle. It then starts
 * a second child that never gets "ping", kills it (process_kill, system call
 * 10), checks the killed status and that its channel end closed, and exits
 * with 0x53. Anything else exits 0xE5. 0(%rsp) holds the channel's two handles,
 * 16(%rsp) is a 64-byte buffer and 80(%rsp) receives the exit status.
 */
.set SPAWN_PARENT_IMAGE_VA, 0x700000003000

.balign 16
.global starstruck_spawn_parent_start
.global starstruck_spawn_parent_end
.type starstruck_spawn_parent_start, @object
starstruck_spawn_parent_start:
    subq $96, %rsp
    /* channel_create(rsp) */
    movl $5, %eax
    movq %rsp, %rdi
    int $0x80
    testq %rax, %rax
    jne .Lparent_failed
    movl 0(%rsp), %r12d
    movl 4(%rsp), %r13d

    /* spawn(image, size, &second end, 1) */
    movl $8, %eax
    movabsq $SPAWN_PARENT_IMAGE_VA, %rdi
    movl $(.Lend - .Lelf), %esi
    leaq 4(%rsp), %rdx
    movl $1, %r10d
    int $0x80
    testq %rax, %rax
    jle .Lparent_failed
    movq %rax, %r15

    /* The passed end moved to the child: closing it here must fail. */
    movl $3, %eax
    movq %r13, %rdi
    int $0x80
    cmpq $-9, %rax
    jne .Lparent_failed

    /* channel_send(first end, "ping", 4) */
    movl $6, %eax
    movq %r12, %rdi
    leaq .Lparent_ping(%rip), %rsi
    movl $4, %edx
    int $0x80
    testq %rax, %rax
    jne .Lparent_failed

    /*
     * channel_receive sleeps until "pong" arrives; -EAGAIN is a failure.
     * R10 still holds spawn's handle count, and a receive reads it as its
     * flags (1 would mean "do not wait"), so clear it.
     */
    movl $7, %eax
    movq %r12, %rdi
    leaq 16(%rsp), %rsi
    movl $64, %edx
    xorl %r10d, %r10d
    int $0x80
    cmpq $4, %rax
    jne .Lparent_failed
    cmpl $0x676E6F70, 16(%rsp)
    jne .Lparent_failed

    /*
     * process_wait(child, &status) sleeps until the child has ended and the
     * kernel has cleaned it up, so it returns 0 the first time; -EAGAIN
     * (the caller never slept) counts as a failure here.
     */
    movl $9, %eax
    movq %r15, %rdi
    leaq 80(%rsp), %rsi
    int $0x80
    testq %rax, %rax
    jne .Lparent_failed
    cmpq $0x52, 80(%rsp)
    jne .Lparent_failed
    /* Close the process handle; waiting on it again then fails. */
    movl $3, %eax
    movq %r15, %rdi
    int $0x80
    testq %rax, %rax
    jne .Lparent_failed
    movl $9, %eax
    movq %r15, %rdi
    leaq 80(%rsp), %rsi
    int $0x80
    cmpq $-9, %rax
    jne .Lparent_failed

    /*
     * A second child that would wait for "ping" forever: start it with the
     * end of a new channel, yield so it runs and falls asleep in its
     * receive, then kill it (process_kill, system call 10). Its wait gives
     * the killed status, -9 as a u64.
     */
    movl $5, %eax
    movq %rsp, %rdi
    int $0x80
    testq %rax, %rax
    jne .Lparent_failed
    movl 0(%rsp), %r12d
    movl $8, %eax
    movabsq $SPAWN_PARENT_IMAGE_VA, %rdi
    movl $(.Lend - .Lelf), %esi
    leaq 4(%rsp), %rdx
    movl $1, %r10d
    int $0x80
    testq %rax, %rax
    jle .Lparent_failed
    movq %rax, %r15
    movl $2, %eax
    int $0x80
    movl $10, %eax
    movq %r15, %rdi
    int $0x80
    testq %rax, %rax
    jne .Lparent_failed
    movl $9, %eax
    movq %r15, %rdi
    leaq 80(%rsp), %rsi
    int $0x80
    testq %rax, %rax
    jne .Lparent_failed
    cmpq $-9, 80(%rsp)
    jne .Lparent_failed
    /* The child is gone, so its end closed: sending now gives EPIPE. */
    movl $6, %eax
    movq %r12, %rdi
    leaq .Lparent_ping(%rip), %rsi
    movl $4, %edx
    int $0x80
    cmpq $-32, %rax
    jne .Lparent_failed
    movl $3, %eax
    movq %r15, %rdi
    int $0x80
    testq %rax, %rax
    jne .Lparent_failed
    movl $3, %eax
    movq %r12, %rdi
    int $0x80
    testq %rax, %rax
    jne .Lparent_failed

    movl $0, %eax
    movl $0x53, %edi
    int $0x80
    ud2
.Lparent_failed:
    movl $0, %eax
    movl $0xE5, %edi
    int $0x80
    ud2
.Lparent_ping:
    .ascii "ping"
starstruck_spawn_parent_end:
.size starstruck_spawn_parent_start, starstruck_spawn_parent_end - starstruck_spawn_parent_start

/*
 * The first program the kernel starts after startup, to run beside the
 * desktop (kernel.c, start_after_boot_program). A tiny static ELF like the
 * spawn image above: it yields 8 times and exits with 0x5A.
 */
.set FIRST_PROGRAM_BASE, 0x700000400000

.section .rodata
.balign 16
.global starstruck_first_program_image_start
.global starstruck_first_program_image_end
.type starstruck_first_program_image_start, @object
starstruck_first_program_image_start:
.Lfirst_elf:
    .byte 0x7f, 'E', 'L', 'F', 2, 1, 1, 0
    .quad 0
    .word 2                     /* e_type: ET_EXEC */
    .word 62                    /* e_machine: x86-64 */
    .long 1                     /* e_version */
    .quad FIRST_PROGRAM_BASE + (.Lfirst_code - .Lfirst_elf)   /* e_entry */
    .quad .Lfirst_phdr - .Lfirst_elf    /* e_phoff */
    .quad 0                     /* e_shoff */
    .long 0                     /* e_flags */
    .word 64                    /* e_ehsize */
    .word 56                    /* e_phentsize */
    .word 1                     /* e_phnum */
    .word 0, 0, 0               /* e_shentsize, e_shnum, e_shstrndx */
.Lfirst_phdr:
    .long 1                     /* p_type: PT_LOAD */
    .long 5                     /* p_flags: R + X */
    .quad 0                     /* p_offset */
    .quad FIRST_PROGRAM_BASE    /* p_vaddr */
    .quad FIRST_PROGRAM_BASE    /* p_paddr */
    .quad .Lfirst_end - .Lfirst_elf     /* p_filesz */
    .quad .Lfirst_end - .Lfirst_elf     /* p_memsz */
    .quad 0x1000                /* p_align */
.Lfirst_code:
    movl $8, %r12d
.Lfirst_loop:
    movl $2, %eax
    int $0x80
    decl %r12d
    jnz .Lfirst_loop
    movl $0, %eax
    movl $0x5A, %edi
    int $0x80
    ud2
.Lfirst_end:
starstruck_first_program_image_end:
.size starstruck_first_program_image_start, starstruck_first_program_image_end - starstruck_first_program_image_start

.section .note.GNU-stack,"",@progbits
