#pragma once
// Where new code that runs rarely goes (see linker.ld): functions in
// .text.px_cold and their strings in .rodata.px sit in a segment of their own
// after .bss, so adding a feature grows neither .text nor .rodata and moves
// no hot code, table or variable. Under QEMU the cmp
// open+read item swings by 5% with where its code and data land.
#define PX_COLD __attribute__((cold, noinline, section(".text.px_cold")))
// New code that runs often (on every save, say) but is kept out of .text
// the same way, without telling the compiler that it is rare
#define PX_SIDE __attribute__((noinline, section(".text.px_cold")))
// Filler in the place of code that moved or changed size, so the code after
// it stays where the last measured stage had it (kernel/layout.order lists
// it by name; tools/kernel_layout.sh)
#define PX_PAD(name, n) \
    __attribute__((naked, used, section(".text." #name))) static void name(void) { \
        __asm__ volatile(".fill " #n ", 1, 0xcc"); }
// Stage 61+: new code and strings after all of the above (.pxl_text,
// .pxl_rodata). A changed cold function moves there too and leaves a stub
// of its old size (PX_FILL, then a jump to it), so that no older cold
// function or string moves (under QEMU the file items swing with where code
// lands; the kernel file's size is kept fixed too: tools/make_esp.py)
#define PX_LATE __attribute__((cold, noinline, section(".pxl_text")))
#define PX_STRL(s) ({ static const char px_strl_[] __attribute__((section(".pxl_rodata"))) = s; px_strl_; })
#define PX_FILL(n) __asm__ volatile("jmp 1f\n\t.fill " #n ", 1, 0xcc\n1:")
// Stage 62+: the same once more, after everything stage 61 put last. The
// strings are not plain char arrays here, because the linker gathers every
// mergeable string into one block where .rodata.px's are (so stage 61's
// .pxl_rodata strings went there, and new ones would move what follows it)
#define PX_LATE2 __attribute__((cold, noinline, section(".pxl_text2")))
#define PX_STRL2(s) ({ static const struct { char c[sizeof s]; } px_strl2_ __attribute__((section(".pxl_rodata2"))) = { s }; px_strl2_.c; })
#define PX_LATE3 __attribute__((cold, noinline, section(".pxl_text3")))   // stage 63+: after stage 62's
#define PX_STRL3(s) ({ static const struct { char c[sizeof s]; } px_strl3_ __attribute__((section(".pxl_rodata3"))) = { s }; px_strl3_.c; })   // stage 65+
// Stage 66+: after everything stage 65 put last, so that code keeps its addresses
#define PX_LATE4 __attribute__((cold, noinline, section(".pxl_text4")))
#define PX_STRL4(s) ({ static const struct { char c[sizeof s]; } px_strl4_ __attribute__((section(".pxl_rodata4"))) = { s }; px_strl4_.c; })
// Stage 68+: after everything stage 67 put last
#define PX_LATE5 __attribute__((cold, noinline, section(".pxl_text5")))
// The same place for a function that hot code calls (not cold: a call to a
// cold function makes the caller's code around it cold)
#define PX_SIDE5 __attribute__((noinline, section(".pxl_text5")))
#define PX_STRL5(s) ({ static const struct { char c[sizeof s]; } px_strl5_ __attribute__((section(".pxl_rodata5"))) = { s }; px_strl5_.c; })
// A string literal kept in .rodata.px
#define PX_STR(s) ({ static const char px_str_[] __attribute__((section(".rodata.px"))) = s; px_str_; })
// A variable kept in .bss.px (last in .bss)
#define PX_BSS __attribute__((section(".bss.px")))
#define PX_BSS_LATE __attribute__((section(".bss.px_late")))   // stage 41+: after every older PX_BSS variable
#define PX_BSS_LATE2 __attribute__((section(".bss.px_late2")))  // stage 44+: after every PX_BSS_LATE variable
#define PX_BSS_LATE3 __attribute__((section(".bss.px_late3")))  // stage 50+: after every PX_BSS_LATE2 variable
#define PX_BSS_LATE4 __attribute__((section(".bss.px_late4")))  // stage 53+: after every PX_BSS_LATE3 variable
#define PX_BSS_LATE5 __attribute__((section(".bss.px_late5")))  // stage 58+: after every PX_BSS_LATE4 variable
#define PX_BSS_LATE6 __attribute__((section(".bss.px_late6")))  // stage 58 (name cache): after every PX_BSS_LATE5 variable
#define PX_BSS_LATE7 __attribute__((section(".bss.px_late7")))  // stage 59 (home map): after every PX_BSS_LATE6 variable
// stage 62: px_late7 split in three, in the order the compiler gave its
// variables in stage 61 (new variables elsewhere in the file reordered them)
#define PX_BSS_LATE7K __attribute__((section(".bss.px_late7k")))
#define PX_BSS_LATE7M __attribute__((section(".bss.px_late7m")))
#define PX_BSS_LATE8 __attribute__((section(".bss.px_late8")))  // stage 61 (shared jobs): after every PX_BSS_LATE7 variable
#define PX_BSS_LATE9 __attribute__((section(".bss.px_late9")))  // stage 62 (home counter): after every PX_BSS_LATE8 variable
#define PX_BSS_LATE10 __attribute__((section(".bss.px_late10")))  // stage 64 (encryption after close): after every PX_BSS_LATE9 variable
#define PX_BSS_LATE11 __attribute__((section(".bss.px_late11")))  // stage 65 (system files): after every PX_BSS_LATE10 variable
#define PX_BSS_LATE12 __attribute__((section(".bss.px_late12")))  // stage 66 (Windows programs): after every PX_BSS_LATE11 variable
#define PX_BSS_LATE13 __attribute__((section(".bss.px_late13")))  // stage 68 (the desktop): after every PX_BSS_LATE12 variable
#define PX_BSS_LATE14 __attribute__((section(".bss.px_late14")))  // stage 73 (programs' windows): after every PX_BSS_LATE13 variable
#define PX_BSS_LATE15 __attribute__((section(".bss.px_late15")))  // stage 81 (Intel HDA): after every PX_BSS_LATE14 variable
