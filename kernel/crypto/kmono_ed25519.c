// Monocypher's Ed25519 (RFC 8032, SHA-512) for the kernel's signature checks;
// a file of its own because it reuses static names from monocypher.c
// (see kmono.c for where it goes).
#pragma clang section text=".text.px_cold" rodata=".rodata.px_mono" data=".data.px_mono" bss=".bss.px_late2"
#include "../../third_party/monocypher/optional/monocypher-ed25519.c"
