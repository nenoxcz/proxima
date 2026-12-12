// nap.c - wakes up briefly every half second for about 15 seconds.
// Shows the Hail Mary scheduler squeezing a sleepy program onto a shared core.
#include "proxima.h"

void _start(void) {
    long pid = px_getpid();
    for (int round = 1; round <= 30; round++) {
        volatile unsigned long work = 0;
        for (int i = 0; i < 20000; i++) work += (unsigned long)i;
        if (round % 6 == 0) {
            char line[64];
            int n = 0;
            px_putstr(line, &n, "NAP ");
            px_putnum(line, &n, (unsigned long)pid);
            px_putstr(line, &n, " woke on core ");
            px_putnum(line, &n, (unsigned long)px_getcpu());
            line[n++] = '\n';
            line[n] = 0;
            px_write(line);
        }
        px_sleep(500);
    }
    px_exit();
}
