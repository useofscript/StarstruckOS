.section .rodata
.balign 16
.global starstruck_user_fault_smoke_start
.global starstruck_user_fault_smoke_end
.type starstruck_user_fault_smoke_start, @object
starstruck_user_fault_smoke_start:
    /* This address is canonical and in the user window, but has no mapping. */
    movabsq $0x0000700000009000, %rax
    movq (%rax), %rbx
    /* Reaching this instruction means the expected page fault did not occur. */
    ud2
starstruck_user_fault_smoke_end:
.size starstruck_user_fault_smoke_start, starstruck_user_fault_smoke_end - starstruck_user_fault_smoke_start

.section .note.GNU-stack,"",@progbits
