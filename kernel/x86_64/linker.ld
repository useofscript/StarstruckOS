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

    .data ALIGN(4096) :
    {
        *(.data .data.*)
    } :data

    .bss ALIGN(4096) (NOLOAD) :
    {
        *(COMMON)
        *(.bss .bss.*)
    } :data

    /DISCARD/ :
    {
        *(.comment)
        *(.eh_frame .eh_frame.*)
        *(.note .note.*)
        *(.gnu .gnu.*)
    }
}
