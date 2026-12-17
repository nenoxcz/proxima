OUTPUT_FORMAT(elf64-x86-64)
OUTPUT_ARCH(i386:x86-64)

ENTRY(kmain)

PHDRS
{
    text    PT_LOAD    FLAGS((1 << 0) | (1 << 2)); /* Execute | Read */
    rodata  PT_LOAD    FLAGS(1 << 2);              /* Read-only */
    data    PT_LOAD    FLAGS((1 << 1) | (1 << 2)); /* Write | Read */
    cold    PT_LOAD    FLAGS((1 << 0) | (1 << 2)); /* Execute | Read */
}

SECTIONS
{
    . = 0xffffffff80100000;

    .text : AT(ADDR(.text) - 0xffffffff80000000) {
        *(.text .text.[!p]* .text.p[!x]*)
    } :text

    . = ALIGN(CONSTANT(MAXPAGESIZE));

    .rodata : AT(ADDR(.rodata) - 0xffffffff80000000) {
        *(.rodata .rodata.[!p]* .rodata.p[!x]*)
    } :rodata

    . = ALIGN(CONSTANT(MAXPAGESIZE));

    .data : AT(ADDR(.data) - 0xffffffff80000000) {
        *(.data .data.*)
    } :data

    .bss : AT(ADDR(.bss) - 0xffffffff80000000) {
        *(.bss .bss.[!p]* .bss.p[!x]*)
        *(COMMON)
        /* new variables, kept last so they move no other kernel variable:
           under QEMU a 64-byte shift of the file system's variables made
           open+read 6% slower */
        *(.bss.px*)
    } :data

    /* New code that runs rarely (PX_COLD: .text.px_cold) and its strings
       (PX_STR: .rodata.px), in a segment of their own after everything else
       (kernel/include/px_cold.h). Kept out of .text and .rodata so that
       neither grows: when .text crossed a page, every table and variable
       after it moved by 4 KB, and under QEMU file reads in cmp were 5-10%
       slower. */
    . = ALIGN(CONSTANT(MAXPAGESIZE));
    .text.px : AT(ADDR(.text.px) - 0xffffffff80000000) {
        *(.text.px*)
        *(.rodata.px*)
    } :cold

    /DISCARD/ : {
        *(.eh_frame)
        *(.note .note.*)
    }
}
