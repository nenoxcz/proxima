// perm.c - checks the Rabbit Gate's permission checks and file writing
// from a program. Each line says what was tried, what the kernel answered
// and whether that is what it should answer for this program's abilities.
#include "proxima.h"

static int pass, fail;

static void line(const char* what, long got, int ok) {
    char b[128];
    int n = 0;
    px_putstr(b, &n, ok ? "PERM ok   " : "PERM FAIL ");
    px_putstr(b, &n, what);
    px_putstr(b, &n, " -> ");
    if (got < 0) { b[n++] = '-'; got = -got; }
    px_putnum(b, &n, (unsigned long)got);
    b[n++] = '\n';
    b[n] = 0;
    px_write(b);
    if (ok) pass++; else fail++;
}

static int same(const char* a, const char* b, long n) {
    for (long i = 0; i < n; i++) if (a[i] != b[i]) return 0;
    return 1;
}

void _start(void) {
    long who = px_whoami();
    long uid = who & 0xFFFFFFFF, caps = who >> 32;
    int admin = (caps & PX_CAP_ADMIN) != 0;
    line("uid", uid, 1);
    line("abilities", caps, 1);

    // Write a file, read it back
    const char text[] = "written by perm.elf through the copy-on-write path\n";
    long n = sizeof text - 1;
    long fd = px_create("PERMTEST.TXT", 0);
    line("create PERMTEST.TXT", fd, fd >= 0);
    if (fd >= 0) {
        line("write", px_fwrite(fd, text, n), 1);
        line("close (saves it)", px_close(fd), 1);
    }
    char back[128];
    fd = px_open("PERMTEST.TXT");
    long got = fd >= 0 ? px_read(fd, back, sizeof back) : fd;
    if (fd >= 0) px_close(fd);
    line("read it back", got, got == n && same(back, text, n));

    // Append, then the file must hold both parts
    fd = px_create("PERMTEST.TXT", 1);
    if (fd >= 0) { px_fwrite(fd, "more\n", 5); px_close(fd); }
    fd = px_open("PERMTEST.TXT");
    got = fd >= 0 ? px_read(fd, back, sizeof back) : fd;
    if (fd >= 0) px_close(fd);
    line("append", got, got == n + 5 && same(back + n, "more\n", 5));

    // The kernel file is read-only and system: only admin may touch it
    fd = px_open("KERNEL.ELF");
    line(admin ? "open KERNEL.ELF (admin: allowed)" : "open KERNEL.ELF (refused)",
         fd, admin ? fd >= 0 : fd == PX_EPERM);
    if (fd >= 0) px_close(fd);
    if (!admin) {
        long w = px_create("KERNEL.ELF", 0);
        line("overwrite KERNEL.ELF (refused)", w, w == PX_EPERM);
        if (w >= 0) px_close(w);
        long u = px_unlink("KERNEL.ELF");
        line("delete KERNEL.ELF (refused)", u, u == PX_EPERM);
    }

    // Delete what we made
    line("delete PERMTEST.TXT", px_unlink("PERMTEST.TXT"), 1);
    fd = px_open("PERMTEST.TXT");
    line("gone", fd, fd < 0);

    // Give writing up: the gate refuses before the kernel looks at the name
    px_dropcap(PX_CAP_WRITE);
    fd = px_create("NOPE.TXT", 0);
    line("create after giving up write (refused)", fd, fd == PX_EPERM);

    // Network, then give it up
    long rtt = px_ping(0x0A000202, 1000);
    line("ping 10.0.2.2 (us)", rtt, rtt >= 0 || !(caps & PX_CAP_NET) ? 1 : 0);
    px_dropcap(PX_CAP_NET);
    rtt = px_ping(0x0A000202, 1000);
    line("ping after giving up net (refused)", rtt, rtt == PX_EPERM);

    char b[64];
    int k = 0;
    px_putstr(b, &k, "PERM done: ");
    px_putnum(b, &k, (unsigned long)pass);
    px_putstr(b, &k, " ok, ");
    px_putnum(b, &k, (unsigned long)fail);
    px_putstr(b, &k, " failed\n");
    b[k] = 0;
    px_write(b);
    px_exit();
}
