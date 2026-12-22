// cdev.c - checks Dev Hop (stage 49) device handles from a program's side.
// Start it from the console as `run +keys +mouse +screen cdev.elf`: its
// start handles are then the keyboard, the pointer and the screen, in that
// order. It reads a line typed on the keyboard (the console must not see
// it), one pointer move, captures a corner of the screen, and checks that
// the handles can't be handed on and that F12 takes the keys back.
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "../proxima.h"

static int failures;
static void check(int ok, const char* what, long v) {
    printf("CDEV %s %s (%ld)\n", ok ? "ok  " : "FAIL", what, v);
    fflush(stdout);
    if (!ok) failures++;
}

static long io(long h, unsigned op, void* buf, unsigned len, unsigned timeout, px_devio_t* d) {
    memset(d, 0, sizeof *d);
    d->op = op;
    d->buf = (unsigned long)buf;
    d->len = len;
    d->timeout_ms = timeout;
    return px_h_devio(h, d);
}

int main(void) {
    long keys = px_h_start(0), ptr = px_h_start(1), scr = px_h_start(2);
    px_hinfo_t in;
    px_devio_t d;
    check(keys > 0 && ptr > 0 && scr > 0, "three start handles from the console", scr);
    check(px_h_info(keys, &in) == 0 && in.kind == PX_KO_DEV && in.rights == (PX_H_READ | PX_H_DUP), "device handles: read and copy, no transfer", (long)in.rights);
    check(io(keys, PX_DIO_INFO, 0, 0, 0, &d) == 0 && d.kind == PX_DEV_KEYS, "keys", d.kind);
    check(io(ptr, PX_DIO_INFO, 0, 0, 0, &d) == 0 && d.kind == PX_DEV_POINTER, "pointer", d.kind);
    long si = io(scr, PX_DIO_INFO, 0, 0, 0, &d);
    check(si == 0 && d.kind == PX_DEV_SCREEN && d.w > 0 && d.h > 0, "screen and its size", (long)d.w * 10000 + d.h);

    // the screen: capture a corner
    static unsigned pix[16 * 16];
    memset(&d, 0, sizeof d);
    d.op = PX_DIO_CAPTURE; d.x = 0; d.y = 0; d.w = 16; d.h = 16;
    d.buf = (unsigned long)pix; d.len = sizeof pix;
    long got = px_h_devio(scr, &d);
    int lit = 0;
    for (int i = 0; i < 16 * 16; i++) if (pix[i]) lit++;
    check(got == (long)sizeof pix && lit > 0, "captured 16x16 pixels of what the screen shows", lit);
    d.len = 16;
    check(px_h_devio(scr, &d) == -22, "not enough room: refused", 0);
    long blind = px_h_restrict(scr, PX_H_DUP, 0);
    d.len = sizeof pix;
    check(px_h_devio(blind, &d) == PX_EPERM, "a copy without the read right can't capture", 0);
    check(px_h_restrict(keys, PX_H_READ | PX_H_TRANSFER, 0) > 0 && px_h_info(px_h_restrict(keys, PX_H_READ | PX_H_TRANSFER, 0), &in) == 0 && !(in.rights & PX_H_TRANSFER), "restrict can't add the transfer right", (long)in.rights);
    int ends[2];
    px_chan_create(ends);
    int hv[1] = { (int)keys };
    px_msg_t m = { (unsigned long)"k", 1, 1, (unsigned long)hv };
    check(px_chan_send(ends[0], &m) == PX_EPERM, "the keys can't be sent to another program", 0);
    check(px_h_dev(PX_DEV_KEYS, PX_H_READ) == PX_EPERM && px_h_dev(PX_DEV_MIC, PX_H_READ) == PX_EPERM, "nor can it make device handles itself", 0);

    // the keys: one typed line, which the console doesn't get
    char line[64];
    long n = 0;
    printf("CDEV type a line now\n");
    fflush(stdout);
    for (int tries = 0; tries < 40 && (n == 0 || line[n - 1] != '\n'); tries++) {
        long k = io(keys, PX_DIO_READ, line + n, sizeof line - 1 - n, 500, &d);
        if (k > 0) n += k;
        else if (k != PX_ETIMEDOUT) { check(0, "reading keys", k); break; }
    }
    line[n] = 0;
    check(n == 6 && !strcmp(line, "hello\n"), "read the typed line through the keys handle", n);
    check(io(ptr, PX_DIO_RELEASE, 0, 0, 0, &d) == 0, "pointer: nothing held yet, release is fine", 0);

    // the pointer: one move
    printf("CDEV move the mouse now\n");
    fflush(stdout);
    px_ptr_ev_t ev[8];
    long pk = io(ptr, PX_DIO_READ, ev, sizeof ev, 8000, &d);
    check(pk >= (long)sizeof ev[0] && pk % (long)sizeof ev[0] == 0 && (ev[0].dx || ev[0].dy), "a pointer move came through its handle", pk > 0 ? ev[0].dx : pk);
    check(io(ptr, PX_DIO_RELEASE, 0, 0, 0, &d) == 0, "gave the pointer back", 0);

    // F12: the keys go back to the console, this handle ends
    printf("CDEV press F12 now\n");
    fflush(stdout);
    long k = 0;
    for (int tries = 0; tries < 40; tries++) {
        k = io(keys, PX_DIO_READ, line, sizeof line, 500, &d);
        if (k != PX_ETIMEDOUT && k <= 0) break;
    }
    check(k == PX_EBADF, "after F12 the keys handle is dead", k);
    check(io(keys, PX_DIO_INFO, 0, 0, 0, &d) == PX_EBADF, "every copy of it", 0);
    check(io(scr, PX_DIO_INFO, 0, 0, 0, &d) == 0, "the screen handle is not touched", 0);
    printf("CDEV done, failures %d\n", failures);
    return failures ? 1 : 0;
}
