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
