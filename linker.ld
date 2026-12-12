OUTPUT_FORMAT(elf64-x86-64)
OUTPUT_ARCH(i386:x86-64)

ENTRY(kmain)

PHDRS
{
    text    PT_LOAD    FLAGS((1 << 0) | (1 << 2)); /* Execute | Read */
    rodata  PT_LOAD    FLAGS(1 << 2);              /* Read-only */
    data    PT_LOAD    FLAGS((1 << 1) | (1 << 2)); /* Write | Read */
}

SECTIONS
{
    . = 0xffffffff80100000;

    .text : AT(ADDR(.text) - 0xffffffff80000000) {
        *(.text .text.*)
    } :text

    . = ALIGN(CONSTANT(MAXPAGESIZE));

    .rodata : AT(ADDR(.rodata) - 0xffffffff80000000) {
        *(.rodata .rodata.*)
    } :rodata

    . = ALIGN(CONSTANT(MAXPAGESIZE));

    .data : AT(ADDR(.data) - 0xffffffff80000000) {
        *(.data .data.*)
    } :data

    .bss : AT(ADDR(.bss) - 0xffffffff80000000) {
        *(.bss .bss.*)
        *(COMMON)
    } :data

    /DISCARD/ : {
        *(.eh_frame)
        *(.note .note.*)
    }
}
