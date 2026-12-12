// storm.c - leans on the scheduler and the memory allocator as hard as it
// can, so several copies at once show how much cores get in each other's
// way. Prints how many yields, file reads and 1 ms sleeps it got done per
// second. Run a few copies, then `locks` to see who waited on what.
#include "proxima.h"

static void say(const char* what, unsigned long count, unsigned long ms) {
    char line[96];
    int n = 0;
    px_putstr(line, &n, "STORM pid ");
    px_putnum(line, &n, (unsigned long)px_getpid());
    px_putstr(line, &n, " core ");
    px_putnum(line, &n, (unsigned long)px_getcpu());
    px_putstr(line, &n, ": ");
    px_putstr(line, &n, what);
    px_putstr(line, &n, " ");
    px_putnum(line, &n, ms ? count * 1000 / ms : 0);
    px_putstr(line, &n, "/s\n");
    line[n] = 0;
    px_write(line);
}

void _start(void) {
    // Copies started a few seconds apart all begin at the next 10 s mark of
    // uptime, so they really run at the same time
    long start = (px_uptime_ms() / 10000 + 1) * 10000;
    while (px_uptime_ms() < start) px_sleep(20);

    // First check that every way of reading gives the same bytes
    {
        static unsigned char whole[8192];
        long fd = px_open("HELLO.ELF");
        long got = 0, n;
        while ((n = px_read(fd, whole + got, 512)) > 0) got += n;
        const unsigned char* m = px_map_file(fd);
        px_close(fd);
        int same = got > 0 && m != 0;
        for (long i = 0; same && i < got; i++) if (whole[i] != m[i]) same = 0;
        same = same && whole[0] == 0x7F && whole[1] == 'E';
        px_write(same ? "STORM read and map give the same bytes: ok\n"
                      : "STORM read and map give the same bytes: FAILED\n");
    }

    // SSE state must survive switches (the kernel saves it only when a
    // program used it): the same sums with and without yields in between
    // must match to the last bit, while other copies do their own sums
    {
        double seed = 1.0 + (double)px_getpid() * 0.001;
        volatile double a = seed, b = seed;
        for (int i = 0; i < 4000; i++) {
            a = a * 1.0000003 + 0.25 / (i + 1);
            if (i % 50 == 0) px_yield();
        }
        for (int i = 0; i < 4000; i++) b = b * 1.0000003 + 0.25 / (i + 1);
        px_write(a == b ? "STORM SSE state kept across switches: ok\n"
                        : "STORM SSE state kept across switches: FAILED\n");
    }

    // Yield as fast as possible: a trip through the scheduler every time
    unsigned long count = 0;
    long t0 = px_uptime_ms();
    while (px_uptime_ms() - t0 < 2000) {
        for (int i = 0; i < 64; i++) px_yield();
        count += 64;
    }
    say("yields", count, (unsigned long)(px_uptime_ms() - t0));

    // Read a file in small pieces: open, kernel memory and the disk
    char buf[512];
    count = 0;
    t0 = px_uptime_ms();
    while (px_uptime_ms() - t0 < 2000) {
        long fd = px_open("HELLO.ELF");
        if (fd < 0) break;
        while (px_read(fd, buf, sizeof buf) > 0) count++;
        px_close(fd);
    }
    say("reads", count, (unsigned long)(px_uptime_ms() - t0));

    // The same reads, 16 to a trip into the kernel (Batch Hop)
    px_batch_t b[16];
    count = 0;
    t0 = px_uptime_ms();
    while (px_uptime_ms() - t0 < 2000) {
        long fd = px_open("HELLO.ELF");
        if (fd < 0) break;
        for (;;) {
            for (int i = 0; i < 16; i++) {
                b[i].nr = 4; b[i].a = (unsigned long)fd;
                b[i].b = (unsigned long)buf; b[i].c = sizeof buf;
            }
            px_batch(b, 16);
            int more = 0;
            for (int i = 0; i < 16; i++) if ((long)b[i].ret > 0) { count++; more = 1; }
            if (!more || (long)b[15].ret <= 0) break;
        }
        px_close(fd);
    }
    say("batched reads", count, (unsigned long)(px_uptime_ms() - t0));

    // Map the file instead of reading it: no copy at all (Zero-copy Hop).
    // Counts open, map, read the whole file, close; compare with reads/s
    // divided by the 11 pieces a read loop takes.
    unsigned long sum = 0;
    count = 0;
    t0 = px_uptime_ms();
    while (px_uptime_ms() - t0 < 2000) {
        long fd = px_open("HELLO.ELF");
        if (fd < 0) break;
        const unsigned char* m = px_map_file(fd);
        px_close(fd);
        if (!m) break;
        for (int i = 0; i < 6000; i += 64) sum += m[i];
        count++;
    }
    say(sum ? "mapped files" : "mapped files (empty?)", count, (unsigned long)(px_uptime_ms() - t0));

    // Ask for 1 ms naps: how soon the kernel really wakes us
    count = 0;
    t0 = px_uptime_ms();
    while (px_uptime_ms() - t0 < 2000) {
        px_sleep(1);
        count++;
    }
    say("1ms sleeps", count, (unsigned long)(px_uptime_ms() - t0));
    px_exit();
}
