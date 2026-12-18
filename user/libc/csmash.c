// csmash.c - stage 41 stack protector check: a write past the end of a
// stack buffer must be caught when the function returns (the C library
// prints "Stack smashing detected!" and the program stops) instead of the
// program jumping to whatever the write left in the return address.
#include <stdio.h>
#include <string.h>

__attribute__((noinline)) static void overrun(const char* src, size_t n) {
    char buf[16];
    memcpy(buf, src, n);              // n > 16: writes over the canary
    __asm__ volatile("" : : "r"(buf) : "memory");
}

int main(void) {
    char big[64];
    memset(big, 'A', sizeof big);
    overrun(big, 8);
    printf("SMASH in bounds ok, now writing 64 bytes into 16\n");
    fflush(stdout);
    overrun(big, sizeof big);
    printf("SMASH FAIL the overrun was not caught\n");
    return 1;
}
