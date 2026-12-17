// tcpb.c - TCP speed test against tools/linux-compare/tcphost.py on the
// machine running QEMU (10.0.2.2). Four parts:
//   upload    8 MB to the sink (port 7779), timed until the sink says it
//             has every byte
//   download  8 MB from the source (port 7780), every byte checked
//   echo      256 KB to the echo server (port 7778) and back, checked
//   ping      200 round trips of 64 bytes (port 7778)
// The Linux side of the comparison is tools/linux-compare/ltcp.c, which does
// the same four parts in the same order.
#include "proxima.h"

#define HOST 0x0A000202
#define BIG  (8L * 1024 * 1024)
#define ECHO (256L * 1024)
static unsigned char buf[65536], in[65536];
static long fails;

static void say(const char* what, long v, const char* unit) {
    char b[128];
    int n = 0;
    px_putstr(b, &n, "TCPB ");
    px_putstr(b, &n, what);
    if (v < 0) { px_putstr(b, &n, "-"); v = -v; }
    px_putnum(b, &n, (unsigned long)v);
    px_putstr(b, &n, unit);
    b[n++] = '\n';
    b[n] = 0;
    px_write(b);
}

static unsigned char pat(unsigned long i) { return (unsigned char)(i * 131 + (i >> 9)); }

// microseconds from the time page
static long now_us(void) {
    const volatile unsigned long* t = (const volatile unsigned long*)0x7FFF00000000UL;
    unsigned long mult = t[1];
    if (!mult) return px_uptime_ms() * 1000;
    unsigned int lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    unsigned long d = (((unsigned long)hi << 32) | lo) - t[0];
    return (long)(((unsigned __int128)d * mult * 1000) >> 64);
}

static void speed(const char* what, long bytes, long us) {
    if (us <= 0) us = 1;
    char b[96];
    int n = 0;
    px_putstr(b, &n, what);
    b[n] = 0;
    say(b, bytes / us, " MB/s");     // bytes per us is about MB/s
    n = 0;
    px_putstr(b, &n, what);
    px_putstr(b, &n, "time ");
    b[n] = 0;
    say(b, us / 1000, " ms");
}

static void upload(void) {
    long h = px_tcp_connect(HOST, 7779, 3000);
    if (h < 0) { say("upload connect failed ", h, ""); fails++; return; }
    for (long i = 0; i < (long)sizeof buf; i++) buf[i] = pat((unsigned long)i);
    long t0 = now_us(), sent = 0;
    while (sent < BIG) {
        long n = px_tcp_send(h, buf, sizeof buf);
        if (n <= 0) { say("upload send failed ", n, ""); fails++; px_tcp_close(h); return; }
        sent += n;
    }
    long n = px_tcp_recv(h, in, 1, 30000);   // the sink answers once it has all
    long us = now_us() - t0;
    if (n != 1) { say("upload no answer ", n, ""); fails++; }
    else speed("upload 8 MB ", BIG, us);
    px_tcp_close(h);
}

static void download(void) {
    long h = px_tcp_connect(HOST, 7780, 3000);
    if (h < 0) { say("download connect failed ", h, ""); fails++; return; }
    long t0 = now_us(), got = 0, bad = 0;
    for (;;) {
        long n = px_tcp_recv(h, in, sizeof in, 30000);
        if (n <= 0) { if (n < 0) { say("download receive ", n, ""); fails++; } break; }
        for (long i = 0; i < n; i++) if (in[i] != pat((unsigned long)(got + i))) bad++;
        got += n;
    }
    long us = now_us() - t0;
    if (got != BIG || bad) { say("download bytes ", got, ""); say("download wrong ", bad, ""); fails++; }
    else speed("download 8 MB ", BIG, us);
    px_tcp_close(h);
}

static void echo(void) {
    long h = px_tcp_connect(HOST, 7778, 3000);
    if (h < 0) { say("echo connect failed ", h, ""); fails++; return; }
    long t0 = now_us();
    long sent = 0, got = 0, bad = 0;
    while (got < ECHO) {
        if (sent < ECHO) {
            for (int i = 0; i < 4096; i++) buf[i] = pat((unsigned long)(sent + i));
            long n = px_tcp_send(h, buf, 4096);
            if (n <= 0) { say("echo send failed ", n, ""); fails++; break; }
            sent += n;
        }
        long n = px_tcp_recv(h, in, sizeof in, sent < ECHO ? 0 : 30000);
        if (n == -110) { if (sent < ECHO) continue; say("echo stopped at ", got, ""); fails++; break; }
        if (n <= 0) { say("echo receive ", n, ""); fails++; break; }
        for (long i = 0; i < n; i++) if (in[i] != pat((unsigned long)(got + i))) bad++;
        got += n;
    }
    long us = now_us() - t0;
    if (bad) { say("echo wrong ", bad, ""); fails++; }
    say("echo 256 KB time ", us / 1000, " ms");
    px_tcp_close(h);
}

static void ping(void) {
    long h = px_tcp_connect(HOST, 7778, 3000);
    if (h < 0) { say("ping connect failed ", h, ""); fails++; return; }
    for (int i = 0; i < 64; i++) buf[i] = (unsigned char)i;
    long t0 = now_us();
    for (int r = 0; r < 200; r++) {
        if (px_tcp_send(h, buf, 64) != 64) { say("ping send failed at ", r, ""); fails++; break; }
        long got = 0;
        while (got < 64) {
            long n = px_tcp_recv(h, in + got, 64 - got, 3000);
            if (n <= 0) { say("ping receive ", n, ""); fails++; r = 200; break; }
            got += n;
        }
    }
    long us = now_us() - t0;
    say("ping 64 B round trip ", us / 200, " us");
    px_tcp_close(h);
}

void _start(void) {
    upload();
    download();
    echo();
    ping();
    say("failures ", fails, "");
    px_exit();
}
