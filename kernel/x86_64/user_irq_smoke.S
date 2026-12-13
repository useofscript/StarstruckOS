.section .rodata
.balign 16
.global starstruck_user_irq_smoke_start
.global starstruck_user_irq_smoke_exit
.global starstruck_user_irq_smoke_end
.type starstruck_user_irq_smoke_start, @object
starstruck_user_irq_smoke_start:
.Luser_irq_wait:
    pause
    jmp .Luser_irq_wait

/*
 * The kernel's fixed IRQ smoke validator redirects the saved user RIP here.
 * Reaching this code proves the hardware interrupt returned through IRETQ.
 */
starstruck_user_irq_smoke_exit:
    movl $0, %eax
    movl $0xA6, %edi
    int $0x80
    ud2
starstruck_user_irq_smoke_end:
.size starstruck_user_irq_smoke_start, starstruck_user_irq_smoke_end - starstruck_user_irq_smoke_start

.section .note.GNU-stack,"",@progbits
