.section .rodata
.balign 16
.global starstruck_user_irq_smoke_start
.global starstruck_user_irq_smoke_end
.type starstruck_user_irq_smoke_start, @object
starstruck_user_irq_smoke_start:
    /*
     * Keep executing in CPL3 with IF set long enough for the 100 Hz PIT
     * interrupt to arrive. The IRQ handler records the hardware frame and
     * returns through IRETQ to this loop.
     */
    movl $100000000, %ecx
.Luser_irq_wait:
    pause
    loop .Luser_irq_wait

    /* exit(0xA6) after the interrupt-return window. */
    movl $0, %eax
    movl $0xA6, %edi
    int $0x80
    ud2
starstruck_user_irq_smoke_end:
.size starstruck_user_irq_smoke_start, starstruck_user_irq_smoke_end - starstruck_user_irq_smoke_start

.section .note.GNU-stack,"",@progbits
