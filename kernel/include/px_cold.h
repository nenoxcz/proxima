#pragma once
// Where new code that runs rarely goes (see linker.ld): functions in
// .text.px_cold and their strings in .rodata.px sit in a segment of their own
// after .bss, so adding a feature grows neither .text nor .rodata and moves
// no hot code, table or variable. Under QEMU the cmp
// open+read item swings by 5% with where its code and data land.
#define PX_COLD __attribute__((cold, noinline, section(".text.px_cold")))
// A string literal kept in .rodata.px
#define PX_STR(s) ({ static const char px_str_[] __attribute__((section(".rodata.px"))) = s; px_str_; })
// A variable kept in .bss.px (last in .bss)
#define PX_BSS __attribute__((section(".bss.px")))
