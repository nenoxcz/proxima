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
        *(.bss.px)
        *(.bss.px_late)
        *(.bss.px_late2)   /* stage 44+: after every px_late variable */
        *(.bss.px_late3)   /* stage 50+: after every px_late2 variable */
        *(.bss.px_late4)   /* stage 53+: after every px_late3 variable */
        *(.bss.px_late5)   /* stage 58+: after every px_late4 variable */
        *(.bss.px_late6)   /* stage 58 name cache: after every px_late5 variable */
        *(.bss.px_late7)   /* stage 59 home map: after every px_late6 variable */
        *(.bss.px_late7k)  /* stage 62: the rest of stage 59's, in their stage 61 order */
        *(.bss.px_late7m)
        *(.bss.px_late8)   /* stage 61 shared jobs: after every px_late7 variable */
        *(.bss.px_late9)   /* stage 62 home counter: after every px_late8 variable */
        *(.bss.px_late10)  /* stage 64 encryption after close */
        *(.bss.px_late11)  /* stage 65 system files */
        *(.bss.px_late12)  /* stage 66 Windows programs */
        *(.bss.px_late13)  /* stage 68 the desktop */
        *(.bss.px_late14)  /* stage 73 programs' windows */
        *(.bss.px_late15)  /* stage 81 Intel HDA */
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
        /* stac/clac sites, made NOPs at boot on CPUs without SMAP */
        . = ALIGN(8);
        __px_smap_sites = .;
        KEEP(*(.rodata.px_smap))
        __px_smap_sites_end = .;
        *(.rodata.px*)
        /* stage 61+: after every older cold function and string */
        *(.pxl_text)
        *(.pxl_rodata)
        /* stage 62+: after every stage 61 function and string */
        *(.pxl_text2)
        *(.pxl_rodata2)
        *(.pxl_text3)      /* stage 63+ */
        *(.pxl_rodata3)    /* stage 65+ */
        *(.pxl_text4)      /* stage 66+ */
        *(.pxl_rodata4)
        *(.pxl_text5)      /* stage 68+ */
        *(.pxl_rodata5)
    } :cold

    /* Segment edges for the page rights (kernel/arch/harden.c) */
    __kx_text = ADDR(.text);
    __kx_text_end = ADDR(.text) + SIZEOF(.text);
    __kx_ro = ADDR(.rodata);
    __kx_ro_end = ADDR(.rodata) + SIZEOF(.rodata);
    __kx_data = ADDR(.data);
    __kx_data_end = ADDR(.bss) + SIZEOF(.bss);
    __kx_cold = ADDR(.text.px);
    __kx_cold_end = ADDR(.text.px) + SIZEOF(.text.px);

    /DISCARD/ : {
        *(.eh_frame)
        *(.note .note.*)
    }
}
