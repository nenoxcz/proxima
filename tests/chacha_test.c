// chacha_test.c - the kernel's ChaCha20 block (kernel/arch/random.c)
// against the test vector of RFC 8439 section 2.3.2.
#include <stdio.h>
#include "../kernel/arch/random.c"

// What random.c needs from the rest of the kernel; the block function
// itself touches none of it
void write_serial(const char* s) { (void)s; }

int main(void) {
    static const uint32_t want[16] = {
        0xe4e7f110, 0x15593bd1, 0x1fdd0f50, 0xc47120a3, 0xc7f4d1c7, 0x0368c033, 0x9aaa2204, 0x4e6cd4c3,
        0x466482d2, 0x09aa9f07, 0x05d7c214, 0xa2028bd9, 0xd19c12b5, 0xb94e16de, 0xe883d0cb, 0x4e3c50a2,
    };
    uint32_t key[8], out[16];
    for (int i = 0; i < 8; i++)        // key bytes 00 01 02 ... 1f
        key[i] = (uint32_t)(4 * i) | (uint32_t)(4 * i + 1) << 8 | (uint32_t)(4 * i + 2) << 16 | (uint32_t)(4 * i + 3) << 24;
    // counter 1, nonce 00 00 00 09 00 00 00 4a 00 00 00 00: RFC words 12..15
    chacha_block(key, 1 | (uint64_t)0x09000000 << 32, 0x4a000000, out);
    int bad = 0;
    for (int i = 0; i < 16; i++) bad += out[i] != want[i];
    printf("chacha_test: RFC 8439 2.3.2 block %s\n", bad ? "WRONG" : "ok");
    return bad != 0;
}
