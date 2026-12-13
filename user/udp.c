// udp.c - sends a datagram to the machine running QEMU (10.0.2.2 from
// inside QEMU's user network) and prints the answer, then measures ping.
#include "proxima.h"

void _start(void) {
    char b[160];
    int n = 0;
    const char msg[] = "hello from proxima";
    long s = px_udp_send(0x0A000202, 7777, 5555, msg, sizeof msg - 1);
    unsigned long from = 0;
    char in[128];
    long got = s > 0 ? px_udp_recv(5555, in, sizeof in - 1, 2000, &from) : s;
    px_putstr(b, &n, "UDP ");
    if (got > 0) {
        in[got] = 0;
        px_putstr(b, &n, "answer: ");
        px_putstr(b, &n, in);
        px_putstr(b, &n, " from port ");
        px_putnum(b, &n, from >> 32);
    } else {
        px_putstr(b, &n, "no answer");
    }
    b[n++] = '\n';
    b[n] = 0;
    px_write(b);

    // Ten pings: best and average round trip
    unsigned long best = ~0UL, sum = 0;
    int ok = 0;
    for (int i = 0; i < 10; i++) {
        long us = px_ping(0x0A000202, 1000);
        if (us < 0) continue;
        ok++;
        sum += (unsigned long)us;
        if ((unsigned long)us < best) best = (unsigned long)us;
    }
    n = 0;
    px_putstr(b, &n, "ICMP ping x10: ");
    px_putnum(b, &n, (unsigned long)ok);
    px_putstr(b, &n, " back");
    if (ok) {
        px_putstr(b, &n, ", best ");
        px_putnum(b, &n, best);
        px_putstr(b, &n, " us, average ");
        px_putnum(b, &n, sum / (unsigned long)ok);
        px_putstr(b, &n, " us");
    }
    b[n++] = '\n';
    b[n] = 0;
    px_write(b);
    px_exit();
}
