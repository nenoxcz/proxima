// Monocypher 4.0.3 (third_party/monocypher, unchanged) inside the kernel,
// for checking program signatures (sched/appsig.c): BLAKE2b and the
// arithmetic Ed25519 needs (Ed25519 itself: kmono_ed25519.c). Everything it
// adds goes to the cold segment (px_cold.h), so no hot function, table or
// variable moves.
#pragma clang section text=".text.px_cold" rodata=".rodata.px_mono" data=".data.px_mono" bss=".bss.px_late2"
#include "../../third_party/monocypher/monocypher.c"
