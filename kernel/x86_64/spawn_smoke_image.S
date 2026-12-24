/*
 * A complete, tiny static ELF program for the spawn boot smoke. It is built
 * by hand (one read+execute PT_LOAD segment covering the whole file) so the
 * kernel can start it with the same ELF loader that real programs will use.
 *
 * The program: the kernel hands it one channel end as its first handle
 * (0x10001). It waits for "ping" (channel receive sleeps until it arrives),
 * answers "pong" and exits with 0x52 (0x54 when its memory limit is under 5 pages). Anything unexpected exits with 0xE4.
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
     * memory_grow(5): granted under the default limit of 64 pages (exit
     * 0x52 at the end); a parent that gave this program 4 pages sees
     * -ENOMEM (-12) here and the exit status 0x54 instead.
     */
    movl $12, %eax
    movl $5, %edi
    int $0x80
    movl $0x52, %r14d
    cmpq $-12, %rax
    jne 1f
    movl $0x54, %r14d
    jmp 2f
1:
    testq %rax, %rax
    jle .Lfailed
2:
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
    movl %r14d, %edi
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
 * checks its exit status 0x54 (it gave the child 4 pages; asking for 3 children first fails with -EPERM) and closes the process handle. It then starts
 * a second child that never gets "ping", kills it (process_kill, system call
 * 10), checks the killed status and that its channel end closed, checks
 * that making channels stops at its limit (-EMFILE), and exits with 0x53. Anything else exits 0xE5. 0(%rsp) holds the channel's two handles,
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

    /*
     * Limits for a child (R8, service-manager.md step 3): {pages, children,
     * channel ends, processor share}. 3 children is more than this program
     * has (2), so spawn refuses with -EPERM (-1) before starting anything.
     */
    movl $4, 16(%rsp)
    movl $3, 20(%rsp)
    movl $2, 24(%rsp)
    movl $0, 28(%rsp)
    movl $8, %eax
    movabsq $SPAWN_PARENT_IMAGE_VA, %rdi
    movl $(.Lend - .Lelf), %esi
    xorl %edx, %edx
    xorl %r10d, %r10d
    leaq 16(%rsp), %r8
    int $0x80
    cmpq $-1, %rax
    jne .Lparent_failed
    /* No children: allowed, and the ping/pong child starts with these. */
    movl $0, 20(%rsp)

    /* spawn(image, size, &second end, 1, &limits) */
    movl $8, %eax
    movabsq $SPAWN_PARENT_IMAGE_VA, %rdi
    movl $(.Lend - .Lelf), %esi
    leaq 4(%rsp), %rdx
    movl $1, %r10d
    leaq 16(%rsp), %r8
    int $0x80
    xorl %r8d, %r8d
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
    /* 0x54: the child's memory_grow stopped at the 4 pages given above. */
    cmpq $0x54, 80(%rsp)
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

    /*
     * Per-program limit: a program may hold at most 8 channel ends (4
     * whole channels). Creating channels must stop with -EMFILE (-24)
     * within 4 tries, before the system's pool of 8 runs out (-ENFILE).
     * The kernel closes these when it cleans the parent up.
     */
    movl $4, %r14d
.Lparent_limit:
    movl $5, %eax
    movq %rsp, %rdi
    int $0x80
    cmpq $-24, %rax
    je .Lparent_limit_hit
    testq %rax, %rax
    jne .Lparent_failed
    decl %r14d
    jnz .Lparent_limit
    jmp .Lparent_failed
.Lparent_limit_hit:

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
 * spawn image above: it asks for 2 extra memory pages and checks them and
 * the memory limit and sleep's arguments, yields 8 times and exits with 0x5A
 * (0xE9 on a failed check).
 */
.set FIRST_PROGRAM_BASE, 0x700000400000
/* STARSTRUCK_ADDRESS_SPACE_HEAP_BASE (address_space.h). */
.set FIRST_PROGRAM_HEAP, 0x700010000000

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
    /*
     * memory_grow(2) (system call 12): two zeroed, writable pages at the
     * start of the heap window; the second one keeps what is written.
     */
    movl $12, %eax
    movl $2, %edi
    int $0x80
    movabsq $FIRST_PROGRAM_HEAP, %rcx
    cmpq %rcx, %rax
    jne .Lfirst_failed
    movq %rax, %r13
    cmpq $0, 0(%r13)
    jne .Lfirst_failed
    cmpq $0, 4096(%r13)
    jne .Lfirst_failed
    movabsq $0x1122334455667788, %rdx
    movq %rdx, 4096(%r13)
    cmpq 4096(%r13), %rdx
    jne .Lfirst_failed
    /* 63 more would pass the limit of 64: -ENOMEM (-12). */
    movl $12, %eax
    movl $63, %edi
    int $0x80
    cmpq $-12, %rax
    jne .Lfirst_failed
    /*
     * sleep (system call 13): more than a minute is refused (-EINVAL); 0 ms
     * returns 0 at once. No real wait here: startup is measured once this
     * program has ended, so a sleep would count as startup time.
     */
    movl $13, %eax
    movl $60001, %edi
    int $0x80
    cmpq $-22, %rax
    jne .Lfirst_failed
    movl $13, %eax
    xorl %edi, %edi
    int $0x80
    testq %rax, %rax
    jne .Lfirst_failed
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
.Lfirst_failed:
    movl $0, %eax
    movl $0xE9, %edi
    int $0x80
    ud2
.Lfirst_end:
starstruck_first_program_image_end:
.size starstruck_first_program_image_start, starstruck_first_program_image_end - starstruck_first_program_image_start

/*
 * The WRAITH launch-check smoke (kernel.c, run_wraith_launch_smoke): a
 * stand-in WRAITH service and a program that starts others. The kernel maps
 * the first-program image above, unchanged, read-only at
 * WRAITH_SMOKE_IMAGE_VA in their shared memory.
 *
 * The service holds the kernel's WRAITH channel as its first handle
 * (0x10001). For each program start the kernel asks about, it allows the
 * first (after checking that process_control refuses the asker, which is
 * not a spawned program, with -ESRCH), blocks the second, ignores the third (the kernel's wait runs out)
 * and quits on the fourth without answering (its end closes). Exit 0x57;
 * anything unexpected exits 0xE7.
 *
 * The launcher starts the image four times: the first runs (it waits for
 * it and checks its 0x5A); the other three are refused with -EACCES (-13).
 * Exit 0x58; anything unexpected exits 0xE8.
 */
.set WRAITH_SMOKE_IMAGE_VA, 0x700000003000

.balign 16
.global starstruck_wraith_smoke_service_start
.global starstruck_wraith_smoke_service_end
.type starstruck_wraith_smoke_service_start, @object
starstruck_wraith_smoke_service_start:
    subq $96, %rsp
    movl $0x10001, %r12d
    xorl %r13d, %r13d
.Lservice_next:
    /* channel_receive(handle, rsp + 16, 64): sleeps until a question comes. */
    movl $7, %eax
    movq %r12, %rdi
    leaq 16(%rsp), %rsi
    movl $64, %edx
    xorl %r10d, %r10d
    int $0x80
    cmpq $64, %rax
    jne .Lservice_failed
    /* Version 1, kind 1 (a program start). */
    cmpl $0x00010001, 16(%rsp)
    jne .Lservice_failed
    incl %r13d
    cmpl $1, %r13d
    jne .Lservice_not_first
    /*
     * process_control(handle, asker, pause): the asker is not a program
     * started with spawn, so the kernel says -ESRCH (-3). This checks that
     * the call reaches WRAITH's control path from ring 3.
     */
    movl $11, %eax
    movq %r12, %rdi
    movl 44(%rsp), %esi         /* the parent pid: event byte 28 */
    movl $1, %edx
    int $0x80
    cmpq $-3, %rax
    jne .Lservice_failed
.Lservice_not_first:
    cmpl $3, %r13d
    je .Lservice_next
    cmpl $4, %r13d
    je .Lservice_done
    /* The answer: version 1, kind 0x100, the question's sequence, 1 or 2. */
    movl $0x01000001, 0(%rsp)
    movl 20(%rsp), %eax
    movl %eax, 4(%rsp)
    movq %r13, 8(%rsp)
    movl $6, %eax
    movq %r12, %rdi
    movq %rsp, %rsi
    movl $16, %edx
    int $0x80
    testq %rax, %rax
    jne .Lservice_failed
    jmp .Lservice_next
.Lservice_done:
    movl $0, %eax
    movl $0x57, %edi
    int $0x80
    ud2
.Lservice_failed:
    movl $0, %eax
    movl $0xE7, %edi
    int $0x80
    ud2
starstruck_wraith_smoke_service_end:
.size starstruck_wraith_smoke_service_start, starstruck_wraith_smoke_service_end - starstruck_wraith_smoke_service_start

.balign 16
.global starstruck_wraith_smoke_launcher_start
.global starstruck_wraith_smoke_launcher_end
.type starstruck_wraith_smoke_launcher_start, @object
starstruck_wraith_smoke_launcher_start:
    subq $32, %rsp
    /* spawn(image, size, no handles): allowed, so a process handle. */
    movl $8, %eax
    movabsq $WRAITH_SMOKE_IMAGE_VA, %rdi
    movl $(.Lfirst_end - .Lfirst_elf), %esi
    xorl %edx, %edx
    xorl %r10d, %r10d
    int $0x80
    testq %rax, %rax
    jle .Llauncher_failed
    movq %rax, %r15
    /* process_wait(child, rsp): it ran and ended with 0x5A. */
    movl $9, %eax
    movq %r15, %rdi
    movq %rsp, %rsi
    int $0x80
    testq %rax, %rax
    jne .Llauncher_failed
    cmpq $0x5A, 0(%rsp)
    jne .Llauncher_failed
    movl $3, %eax
    movq %r15, %rdi
    int $0x80
    testq %rax, %rax
    jne .Llauncher_failed
    /* Blocked, then no answer in time, then the service gone: -EACCES. */
    movl $3, %r14d
.Llauncher_refused:
    movl $8, %eax
    movabsq $WRAITH_SMOKE_IMAGE_VA, %rdi
    movl $(.Lfirst_end - .Lfirst_elf), %esi
    xorl %edx, %edx
    xorl %r10d, %r10d
    int $0x80
    cmpq $-13, %rax
    jne .Llauncher_failed
    decl %r14d
    jnz .Llauncher_refused
    movl $0, %eax
    movl $0x58, %edi
    int $0x80
    ud2
.Llauncher_failed:
    movl $0, %eax
    movl $0xE8, %edi
    int $0x80
    ud2
starstruck_wraith_smoke_launcher_end:
.size starstruck_wraith_smoke_launcher_start, starstruck_wraith_smoke_launcher_end - starstruck_wraith_smoke_launcher_start

.section .note.GNU-stack,"",@progbits
