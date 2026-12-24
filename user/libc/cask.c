// cask.c - checks Ask Hop (stage 55) from an app's side. tools/apps.txt signs
// it as proxima.test.cask with fs-read fs-write net keys screen (no mouse),
// not a system tool: it lives in its own folder and asks the person at the
// console for the network, devices and folders outside it.
//
// It counts its runs in its folder (RUN.TXT), and each run expects the
// answers the test types (/tmp/p55/ut.sh):
//   run 1: network y (first connect asks), /DOCS read+write a (always),
//          screen n, keys d (never)
//   run 2: network n (asked once a run), /DOCS kept (no question), keys
//          kept no, screen y (the screen is never kept)
//   run 3 (after a restart): /DOCS and keys kept; network asked: y
//   run 4 (after `consent forget all`): /DOCS asked again: n
//   as a user (uid >= 1000): a folder in that user's home y; other homes
//          and folders outside it refused with no question
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../proxima.h"
#include "px_crypto.h"

static int failures;
static void check(int ok, const char* what, long v) {
    printf("CASK %s %s (%ld)\n", ok ? "ok  " : "FAIL", what, v);
    fflush(stdout);
    if (!ok) failures++;
}

static long caps_now(void) { return (px_whoami() >> 32) & 0x3F; }

static int read_at(long dir, const char* rel, char* buf, int cap) {
    long fd = px_h_at(dir, rel, PX_HAT_OPEN, 0, 0);
    if (fd < 0) return (int)fd;
    long n = px_read(fd, buf, cap - 1);        // a kernel fd: not one of libc's
    px_close(fd);
    if (n < 0) return (int)n;
    buf[n] = 0;
    return (int)n;
}

static long connect_host(void) {
    long s = px_tcp_connect(0x0A000202, 47100, 2000);   // the host's echo server
    if (s >= 0) px_tcp_close(s);
    return s;
}

static int next_run(void) {
    int n = 0;
    FILE* f = fopen("RUN.TXT", "r");
    if (f) { if (fscanf(f, "%d", &n) != 1) n = 0; fclose(f); }
    n++;
    f = fopen("RUN.TXT", "w");
    if (f) { fprintf(f, "%d\n", n); fclose(f); }
    return n;
}

int main(void) {
    px_appinfo_t in;
    check(px_app_info(&in) == 0 && in.is_signed, "signed", 0);
    long uid = px_whoami() & 0xFFFFFFFF;
    int run = next_run();
    printf("CASK run %d uid %ld\n", run, uid);
    px_hinfo_t hi;
    char buf[128];

    // always the same: what it may not even ask for
    check(px_ask(PX_ASK_DEV, 0, PX_DEV_POINTER) == PX_EPERM, "mouse: not entitled, no question", 0);
    check(px_ask(PX_ASK_DEV, 0, PX_DEV_MIC) == PX_ENODEV, "microphone: no driver", 0);
    check(px_ask(PX_ASK_DIR, "/", PX_H_READ) == PX_EPERM, "the whole disk: refused", 0);
    check(px_ask(PX_ASK_DIR, "/SYSTEM", PX_H_READ) == PX_EPERM, "/SYSTEM: refused", 0);
    check(px_ask(PX_ASK_DIR, "/apps", PX_H_READ) == PX_EPERM, "other apps' folders: refused (any case)", 0);
    check(px_ask(PX_ASK_DIR, "/EFI/BOOT", PX_H_READ) == PX_EPERM, "boot files: refused", 0);
    check(px_ask(99, 0, 0) == -22, "unknown kind", 0);

    if (uid >= 1000) {
        char mine[64], other[64];
        snprintf(mine, sizeof mine, "/HOME/alice/DOCS");
        snprintf(other, sizeof other, "/HOME/bob");
        check(px_ask(PX_ASK_DIR, "/DOCS", PX_H_READ) == PX_EPERM, "user: a folder outside the home refused", 0);
        check(px_ask(PX_ASK_DIR, other, PX_H_READ) == PX_EPERM, "user: another user's home refused", 0);
        check(px_ask(PX_ASK_DIR, "/HOME/alice/APPS", PX_H_READ) == PX_EPERM, "user: the home's app folders refused", 0);
        long d = px_ask(PX_ASK_DIR, mine, PX_H_READ);
        int n = d > 0 ? read_at(d, "note.txt", buf, sizeof buf) : -1;
        check(d > 0 && n > 0 && !strncmp(buf, "alice-docs-55", 13), "user: own home folder after a yes, file read (decrypted)", n);
        printf("CASK done %d failures\n", failures);
        return failures != 0;
    }

    if (run == 1) {
        check(!(caps_now() & 8), "starts without the network", caps_now());
        long s = connect_host();
        check(s != PX_EPERM && s >= 0, "first connect asked, yes: connected", s);
        check(caps_now() & 8, "the network is its own now", caps_now());
        long d = px_ask(PX_ASK_DIR, "/DOCS", PX_H_READ | PX_H_WRITE);
        check(d > 0, "/DOCS after always", d);
        check(px_h_info(d, &hi) == 0 && hi.rights == (PX_H_READ | PX_H_WRITE | PX_H_DUP), "read, write, copy: no transfer", hi.rights);
        int n = read_at(d, "a.txt", buf, sizeof buf);
        check(n > 0 && !strncmp(buf, "docs-file-55", 12), "reads a file there", n);
        long fd = px_h_at(d, "b.txt", PX_HAT_CREATE, 0, 0);
        if (fd >= 0) { px_fwrite(fd, "from-cask", 9); px_close(fd); }
        check(fd >= 0, "writes a file there", fd);
        check(px_h_at(d, "../SYSTEM/USERS", PX_HAT_OPEN, 0, 0) == PX_EPERM, "can't climb out of it", 0);
        FILE* f = fopen("/DOCS/a.txt", "r");
        check(!f, "still no path access outside its folder", 0);
        if (f) fclose(f);
        check(px_ask(PX_ASK_DEV, 0, PX_DEV_SCREEN) == PX_EPERM, "screen: no", 0);
        check(px_ask(PX_ASK_DEV, 0, PX_DEV_KEYS) == PX_EPERM, "keys: never", 0);
    } else if (run == 2) {
        check(!(caps_now() & 8), "network again not its own (yes was for one run)", caps_now());
        check(connect_host() == PX_EPERM, "connect asked, no: refused", 0);
        long t0 = px_uptime_ms();
        check(connect_host() == PX_EPERM && px_uptime_ms() - t0 < 500, "asked once a run: refused at once", px_uptime_ms() - t0);
        t0 = px_uptime_ms();
        long d = px_ask(PX_ASK_DIR, "/DOCS", PX_H_READ);
        check(d > 0 && px_uptime_ms() - t0 < 500, "/DOCS: kept yes, no question", px_uptime_ms() - t0);
        long d2 = px_ask(PX_ASK_DIR, "/docs/sub", PX_H_READ | PX_H_WRITE);
        check(d2 > 0, "a folder inside it: kept yes covers it", d2);
        int n = d > 0 ? read_at(d, "b.txt", buf, sizeof buf) : -1;
        check(n == 9 && !strncmp(buf, "from-cask", 9), "the file it wrote last run", n);
        t0 = px_uptime_ms();
        check(px_ask(PX_ASK_DEV, 0, PX_DEV_KEYS) == PX_EPERM && px_uptime_ms() - t0 < 500, "keys: kept no, no question", 0);
        long sc = px_ask(PX_ASK_DEV, 0, PX_DEV_SCREEN);
        check(sc > 0, "screen asked again (never kept): yes", sc);
        if (sc > 0) {
            static unsigned pix[8 * 8];
            px_devio_t dv;
            memset(&dv, 0, sizeof dv);
            dv.op = PX_DIO_CAPTURE; dv.w = 8; dv.h = 8;
            dv.buf = (unsigned long)pix; dv.len = sizeof pix;
            check(px_h_devio(sc, &dv) == (long)sizeof pix, "captured 8x8 of the screen", 0);
            check(px_h_info(sc, &hi) == 0 && !(hi.rights & PX_H_TRANSFER), "screen handle can't be handed on", hi.rights);
        }
    } else if (run == 3) {
        long t0 = px_uptime_ms();
        long d = px_ask(PX_ASK_DIR, "/DOCS", PX_H_READ | PX_H_WRITE);
        check(d > 0 && px_uptime_ms() - t0 < 500, "after a restart: /DOCS still kept", px_uptime_ms() - t0);
        check(px_ask(PX_ASK_DEV, 0, PX_DEV_KEYS) == PX_EPERM, "after a restart: keys still never", 0);
        check(px_ask(PX_ASK_NET, 0, 0) == 0 && (caps_now() & 8), "network asked up front: yes", caps_now());
        check(px_ask(PX_ASK_NET, 0, 0) == 0, "asking again when it has it: fine", 0);
    } else {
        check(px_ask(PX_ASK_DIR, "/DOCS", PX_H_READ) == PX_EPERM, "forgotten: asked again, no", 0);
    }
    printf("CASK done %d failures\n", failures);
    return failures != 0;
}
