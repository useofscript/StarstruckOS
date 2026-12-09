; StarstruckOS stage 1: 512-byte BIOS boot sector.
; Loads 16 sectors (8 KiB) from LBA 1 to physical 0x8000.

BITS 16
ORG 0x7C00

start:
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7C00
    cld
    sti

    mov [boot_drive], dl

    mov si, disk_packet
    mov dl, [boot_drive]
    mov ah, 0x42
    int 0x13
    jc disk_error

    mov dl, [boot_drive]
    jmp 0x0000:0x8000

disk_error:
    mov si, error_message
.print:
    lodsb
    test al, al
    jz .halt
    mov ah, 0x0E
    mov bh, 0
    int 0x10
    jmp .print
.halt:
    cli
    hlt
    jmp .halt

boot_drive: db 0
error_message: db "StarstruckOS: stage2 read failed", 0

align 4
disk_packet:
    db 0x10
    db 0
    dw 16
    dw 0x8000
    dw 0
    dq 1

times 510-($-$$) db 0
dw 0xAA55
