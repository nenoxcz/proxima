// cmem: takes memory 1 MB at a time and touches every page until the
// kernel can't fill one, so the kernel's last word in the serial log shows
// how many free pages were left (stage 38: pages cached on other cores are
// given back before memory counts as gone). Prints its progress.
#include <stdio.h>
#include <stdlib.h>

int main(void) {
    const size_t step = 1 << 20;
    size_t total = 0;
    for (;;) {
        volatile char* p = malloc(step);
        if (!p) { printf("cmem: malloc failed after %zu MB\n", total >> 20); return 0; }
        for (size_t i = 0; i < step; i += 4096) p[i] = 1;
        total += step;
        if ((total & ((8 << 20) - 1)) == 0) { printf("cmem %zu MB\n", total >> 20); fflush(stdout); }
    }
}
