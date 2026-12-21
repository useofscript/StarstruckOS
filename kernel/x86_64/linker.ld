/*
 * Initial fixed-address x86-64 kernel image.
 *
 * Keep the ELF program-header table deliberately small: the loader supports
 * PT_LOAD segments only (plus a narrow set of harmless metadata records).
 * Text and read-only data share an RX segment; writable data and BSS use RW.
 */
OUTPUT_FORMAT(elf64-x86-64)
OUTPUT_ARCH(i386:x86-64)
ENTRY(_start)

PHDRS
{
    text PT_LOAD FLAGS(5);
    data PT_LOAD FLAGS(6);
}

SECTIONS
{
    . = 0x00200000;

    .text ALIGN(4096) :
    {
        KEEP(*(.text.entry))
        *(.text .text.*)
    } :text

    .rodata ALIGN(4096) :
    {
        *(.rodata .rodata.*)
    } :text

    /*
     * Everything from here to starstruck_kernel_writable_end is the
     * kernel's writable data. A live session zeroes it before power-off
     * (kernel/x86_64/live_wipe.h); code and read-only data stay.
     */
    .data ALIGN(4096) :
    {
        starstruck_kernel_writable_start = .;
        *(.data .data.*)
    } :data

    .bss ALIGN(4096) (NOLOAD) :
    {
        *(COMMON)
        *(.bss .bss.*)
    } :data
    starstruck_kernel_writable_end = .;

    /DISCARD/ :
    {
        *(.comment)
        *(.eh_frame .eh_frame.*)
        *(.note .note.*)
        *(.gnu .gnu.*)
    }
}
