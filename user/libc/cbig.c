// cbig.c - a program bigger than the old 4 MB limit: 6 MB of initialized
// data (in the file) and 64 MB of zeroed data, both checked.
#include <stdio.h>
#include <string.h>

#define DATA_MB 6
#define BSS_MB 64

// Every 4 KB starts with its page number, so the loader's copy can be checked
#define P(n) [(n) * 4096] = (unsigned char)(n), [(n) * 4096 + 1] = (unsigned char)((n) >> 8)
static unsigned char data[DATA_MB << 20] = { P(0), P(1), P(2), P(100), P(777), P(1000), P(1535) };
static unsigned char bss[BSS_MB << 20];

int main(void) {
    int fails = 0;
    static const int pages[] = { 0, 1, 2, 100, 777, 1000, 1535 };
    for (unsigned i = 0; i < sizeof pages / sizeof *pages; i++) {
        int n = pages[i];
        if (data[n * 4096] != (unsigned char)n || data[n * 4096 + 1] != (unsigned char)(n >> 8)) fails++;
    }
    printf("CBIG data at %p, %d MB, page marks %s\n", (void*)data, DATA_MB, fails ? "WRONG" : "ok");
    unsigned long nonzero = 0;
    for (unsigned long o = 0; o < sizeof bss; o += 4096) nonzero += bss[o] != 0;
    memset(bss, 0x5A, sizeof bss);
    unsigned long wrong = 0;
    for (unsigned long o = 0; o < sizeof bss; o += 4093) wrong += bss[o] != 0x5A;
    printf("CBIG bss at %p, %d MB, nonzero before %lu, wrong after write %lu\n", (void*)bss, BSS_MB, nonzero, wrong);
    fails += nonzero != 0 || wrong != 0;
    printf("CBIG done, failures %d\n", fails);
    return fails;
}
