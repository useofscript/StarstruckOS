ENTRY(_start)

PHDRS
{
    headers PT_LOAD FILEHDR PHDRS FLAGS(4);
    text PT_LOAD FLAGS(5);
    rodata PT_LOAD FLAGS(4);
    data PT_LOAD FLAGS(6);
}

SECTIONS
{
    /* Keep the ELF header/program-header mapping in its own read-only page. */
    .headers 0x1ff000 + SIZEOF_HEADERS : { BYTE(0) } :headers

    . = 0x200000;
    .text : { *(.text .text.*) } :text

    . = ALIGN(0x1000);
    .rodata : { *(.rodata .rodata.*) } :rodata

    . = ALIGN(0x1000);
    .data : { *(.data .data.*) } :data
    .bss : { *(.bss .bss.*) *(COMMON) } :data

    /DISCARD/ :
    {
        *(.eh_frame*)
        *(.comment)
        *(.note.GNU-stack)
        *(.note.gnu.property)
    }
}
