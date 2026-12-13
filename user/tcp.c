// tcp.c - TCP test: connects to an echo server on the machine running QEMU
// (10.0.2.2:7778), sends 256 KB, reads the echo back, checks every byte and
// reports the speed. Then asks the same server for a short line.
#include "proxima.h"

#define TOTAL (256 * 1024)
static unsigned char out[4096], in[4096];

static void say(const char* what, long v, const char* unit) {
    char b[96];
    int n = 0;
    px_putstr(b, &n, "TCP ");
    px_putstr(b, &n, what);
    if (v >= 0) { px_putnum(b, &n, (unsigned long)v); px_putstr(b, &n, unit); }
    else { px_putstr(b, &n, "-"); px_putnum(b, &n, (unsigned long)-v); }
    b[n++] = '\n';
    b[n] = 0;
    px_write(b);
}

static unsigned char pat(unsigned long i) { return (unsigned char)(i * 131 + (i >> 9)); }

void _start(void) {
    long h = px_tcp_connect(0x0A000202, 7778, 3000);
    if (h < 0) { say("connect failed ", h, ""); px_exit(); }
    say("connected, handle ", h, "");
    long start = px_uptime_ms();
    unsigned long sent = 0, got = 0, bad = 0;
    while (got < TOTAL) {
        if (sent < TOTAL) {
            for (int i = 0; i < 4096; i++) out[i] = pat(sent + (unsigned long)i);
            long n = px_tcp_send(h, out, 4096);
            if (n <= 0) { say("send failed ", n, ""); break; }
            sent += (unsigned long)n;
        }
        // Take whatever echo is there (wait only once everything is sent)
        long n = px_tcp_recv(h, in, sizeof in, sent < TOTAL ? 0 : 30000);
        if (n == -110) { if (sent < TOTAL) continue; say("echo stopped at ", (long)got, " bytes"); break; }
        if (n <= 0) { say("receive ended ", n, ""); break; }
        for (long i = 0; i < n; i++) if (in[i] != pat(got + (unsigned long)i)) bad++;
        got += (unsigned long)n;
    }
    long ms = px_uptime_ms() - start;
    if (ms <= 0) ms = 1;
    say("echoed bytes ", (long)got, "");
    say("wrong bytes ", (long)bad, "");
    say("time ", ms, " ms");
    say("speed ", (long)(got * 1000 / (unsigned long)ms / 1024), " KB/s each way");
    px_tcp_close(h);

    // A second connection: one line out, one line back, then the server closes
    h = px_tcp_connect(0x0A000202, 7778, 3000);
    if (h >= 0) {
        const char q[] = "hello over tcp\n";
        px_tcp_send(h, q, sizeof q - 1);
        long n = px_tcp_recv(h, in, sizeof in - 1, 3000);
        if (n > 0) {
            in[n] = 0;
            char b[128];
            int k = 0;
            px_putstr(b, &k, "TCP answer: ");
            px_putstr(b, &k, (const char*)in);
            b[k] = 0;
            px_write(b);
        }
        px_tcp_close(h);
    }
    px_write("TCP done\n");
    px_exit();
}
