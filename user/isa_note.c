// isa_note.c - linked into every program when it is built with make CPU=...
// An ELF note (owner "Proxima", type 1) with the x86-64 level the program
// needs; the kernel's loader refuses the program on a CPU below it.
#include <stdint.h>

struct isa_note {
    uint32_t namesz, descsz, type;
    char name[8];
    uint32_t level;
};

__attribute__((section(".note.proxima.isa"), aligned(4), used))
const struct isa_note proxima_isa_note = { 8, 4, 1, "Proxima", ISA_LEVEL };
