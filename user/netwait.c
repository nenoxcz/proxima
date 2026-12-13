// netwait.c - waits 3 seconds for a datagram that never comes, then exits.
// Shows how much CPU time a program uses while it waits on the network.
#include "proxima.h"

void _start(void) {
    char in[64];
    unsigned long from = 0;
    long start = px_uptime_ms();
    long got = px_udp_recv(5600, in, sizeof in, 3000, &from);
    char b[64];
    int n = 0;
    px_putstr(b, &n, got > 0 ? "NETWAIT got data after " : "NETWAIT nothing after ");
    px_putnum(b, &n, (unsigned long)(px_uptime_ms() - start));
    px_putstr(b, &n, " ms\n");
    b[n] = 0;
    px_write(b);
    px_exit();
}
