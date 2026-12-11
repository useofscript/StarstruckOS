.section .text
.global starstruck_x64_copy_bytes
.type starstruck_x64_copy_bytes, @function
starstruck_x64_copy_bytes:
    testq %rdx, %rdx
    jz .Lcopy_success
    movq %rdx, %rcx
    cld
.global starstruck_x64_copy_fault_begin
starstruck_x64_copy_fault_begin:
    rep movsb
.global starstruck_x64_copy_fault_end
.Lcopy_success:
    movl $1, %eax
    ret
.global starstruck_x64_copy_fault_fixup
starstruck_x64_copy_fault_fixup:
    xorl %eax, %eax
    ret
.size starstruck_x64_copy_bytes, .-starstruck_x64_copy_bytes

.section .note.GNU-stack,"",@progbits
