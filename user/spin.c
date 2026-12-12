// spin.c - keeps one core busy for about 15 seconds, then exits.
// Shows the Hail Mary scheduler giving a busy program a core of its own.
#include "proxima.h"

void _start(void) {
    long pid = px_getpid();
    long start = px_uptime_ms();
    long last = start;
    volatile unsigned long work = 0;
    while (px_uptime_ms() - start < 15000) {
        for (int i = 0; i < 200000; i++) work += (unsigned long)i * 2654435761u;
        long now = px_uptime_ms();
        if (now - last >= 3000) {
            last = now;
            char line[64];
            int n = 0;
            px_putstr(line, &n, "SPIN ");
            px_putnum(line, &n, (unsigned long)pid);
            px_putstr(line, &n, " busy on core ");
            px_putnum(line, &n, (unsigned long)px_getcpu());
            line[n++] = '\n';
            line[n] = 0;
            px_write(line);
        }
    }
    char line[48];
    int n = 0;
    px_putstr(line, &n, "SPIN ");
    px_putnum(line, &n, (unsigned long)pid);
    px_putstr(line, &n, " done\n");
    line[n] = 0;
    px_write(line);
    px_exit();
}
