// chandle.c - checks Key Hop (stage 42) handles from a program's side.
// The parent makes folder handles, narrows them, lets them expire, sends
// handles over a channel, and starts copies of itself: one kept inside the
// folder HBOX (a jail), one that only sleeps and is stopped through its
// process handle. A child knows it is one because it has start handles.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include "../proxima.h"

static int failures;
static const char* who = "HANDLE";
static void check(int ok, const char* what, long v) {
    printf("%s %s %s (%ld)\n", who, ok ? "ok  " : "FAIL", what, v);
    if (!ok) failures++;
}

static long put_file(const char* path, const char* text) {
    FILE* f = fopen(path, "w");
    if (!f) return -1;
    fputs(text, f);
    return fclose(f);
}

// Read a file through a folder handle into buf
static long read_at(long dir, const char* rel, char* buf, long cap) {
    long fd = px_h_at(dir, rel, PX_HAT_OPEN, 0, 0);
    if (fd < 0) return fd;
    long n = px_read(fd, buf, cap - 1);
    if (n >= 0) buf[n] = 0;
    px_syscall3(5, fd, 0, 0);          // close
    return n;
}

static long send_text(long ch, const char* text, int* hs, unsigned nh) {
    px_msg_t m = { (unsigned long)text, (unsigned)strlen(text), nh, (unsigned long)hs };
    return px_chan_send(ch, &m);
}

static long recv_text(long ch, char* buf, unsigned cap, int* hs, unsigned* nh, long timeout) {
    px_msg_t m = { (unsigned long)buf, cap - 1, nh ? *nh : 0, (unsigned long)hs };
    long n = px_chan_recv(ch, &m, timeout);
    if (n >= 0) buf[n] = 0;
    if (nh) *nh = n >= 0 ? m.nh : 0;
    return n;
}

static int child(long ch) {
    who = "HCHILD";
    char buf[256];
    int hs[8];
    unsigned nh = 8;
    long n = recv_text(ch, buf, sizeof buf, hs, &nh, 5000);
    if (n >= 0 && !strcmp(buf, "sleep")) {
        for (;;) usleep(20000);          // until the parent stops it
    }
    check(n >= 0 && !strncmp(buf, "test ", 5) && nh == 1, "got the test message and one handle", n);
    long stolen = strtol(buf + 5, 0, 10);
    long gift = nh ? hs[0] : -1;
    long jail = px_h_start(1);

    // the jail
    check(open("/HOUT.TXT", O_RDONLY) < 0, "outside file refused", 0);
    int fd = open("IN.TXT", O_RDONLY);
    check(fd >= 0, "file in its folder opens (working folder is the jail)", fd);
    if (fd >= 0) { long r = read(fd, buf, 6); buf[r > 0 ? r : 0] = 0; close(fd); check(!strcmp(buf, "inside"), "and reads", r); }
    fd = open("/HBOX/IN.TXT", O_RDONLY);
    check(fd >= 0, "full path inside the jail opens", fd);
    if (fd >= 0) close(fd);
    check(chdir("..") == 0 || 1, "chdir up", 0);
    check(open("HOUT.TXT", O_RDONLY) < 0 && open("../HOUT.TXT", O_RDONLY) < 0, "still kept in after cd ..", 0);
    check(px_h_dir("/", PX_H_READ) < 0, "no handle to the root", px_h_dir("/", PX_H_READ));
    check(put_file("NEW.TXT", "x") == 0, "writes in its folder", 0);
    struct stat st;
    check(stat("/KERNEL.ELF", &st) < 0, "stat outside refused", 0);

    // handles from elsewhere
    px_hinfo_t in;
    check(px_h_info(stolen, &in) < 0, "the parent's handle value means nothing here", stolen);
    check(px_h_info(jail, &in) == 0 && in.kind == PX_KO_DIR && in.rights == (PX_H_READ | PX_H_WRITE), "its jail handle, read+write only", (long)in.rights);
    check(read_at(gift, "G.TXT", buf, sizeof buf) == 4 && !strcmp(buf, "gift"), "gift folder readable through its handle", 0);
    check(px_h_at(gift, "X.TXT", PX_HAT_CREATE, 0, 0) < 0, "gift handle can't write", 0);
    long c2 = px_h_restrict(gift, PX_H_READ | PX_H_WRITE, 0);
    check(c2 > 0, "copy of the gift", c2);
    check(px_h_revoke(gift) == PX_EPERM, "gift came without the revoke right", 0);
    check(px_h_info(c2, &in) == 0 && !(in.rights & PX_H_WRITE), "no write right appeared", (long)in.rights);

    send_text(ch, failures ? "child failed" : "child ok", 0, 0);
    nh = 0;
    n = recv_text(ch, buf, sizeof buf, 0, &nh, 5000);
    check(n >= 0 && !strcmp(buf, "revoked"), "parent says it revoked the gift", n);
    check(read_at(gift, "G.TXT", buf, sizeof buf) < 0, "gift handle dead after revoke", 0);
    check(px_h_info(c2, &in) < 0, "and so is its copy", 0);
    printf("HCHILD done, failures %d\n", failures);
    send_text(ch, failures ? "child failed" : "child ok", 0, 0);
    return failures ? 1 : 0;
}

int main(void) {
    long start = px_h_start(0);
    if (start > 0) return child(start);

    char buf[256];
    px_hinfo_t in;
    mkdir("/HBOX", 0755);
    mkdir("/HGIFT", 0755);
    check(put_file("/HBOX/IN.TXT", "inside") == 0, "made HBOX/IN.TXT", 0);
    check(put_file("/HOUT.TXT", "outside") == 0, "made HOUT.TXT", 0);
    check(put_file("/HGIFT/G.TXT", "gift") == 0, "made HGIFT/G.TXT", 0);

    long all = PX_H_READ | PX_H_WRITE | PX_H_TRANSFER | PX_H_DUP | PX_H_REVOKE;
    long d = px_h_dir("/HBOX", all);
    check(d > 0, "folder handle", d);
    check(px_h_info(d, &in) == 0 && in.kind == PX_KO_DIR && in.rights == (unsigned)all && in.ms_left == ~0UL, "info", (long)in.rights);
    check(px_h_dir("/HOUT.TXT", PX_H_READ) < 0, "a file is not a folder", 0);
    check(read_at(d, "IN.TXT", buf, sizeof buf) == 6 && !strcmp(buf, "inside"), "read through the handle", 0);

    long r = px_h_restrict(d, PX_H_READ | PX_H_DUP, 0);
    check(r > 0 && r != d, "read-only copy", r);
    check(px_h_at(r, "W.TXT", PX_HAT_CREATE, 0, 0) == PX_EPERM, "read-only copy can't create", 0);
    check(px_h_at(r, "IN.TXT", PX_HAT_UNLINK, 0, 0) == PX_EPERM, "read-only copy can't delete", 0);
    check(read_at(r, "IN.TXT", buf, sizeof buf) == 6, "but reads", 0);
    long r2 = px_h_restrict(r, PX_H_READ | PX_H_WRITE | PX_H_DUP, 0);
    check(px_h_info(r2, &in) == 0 && in.rights == (PX_H_READ | PX_H_DUP), "restrict never adds rights", (long)in.rights);
    check(read_at(d, "../HOUT.TXT", buf, sizeof buf) == PX_EPERM, "\"..\" can't leave the folder", 0);
    check(read_at(d, "/HOUT.TXT", buf, sizeof buf) < 0, "absolute path refused", 0);
    check(px_h_at(d, "SUB", PX_HAT_MKDIR, 0, 0) == 0 && px_h_at(d, "SUB", PX_HAT_RMDIR, 0, 0) == 0, "mkdir and rmdir through the handle", 0);
    struct { unsigned long size; unsigned kind, attr; } st;
    check(px_h_at(d, "IN.TXT", PX_HAT_STAT, 0, &st) == 0 && st.size == 6, "stat through the handle", (long)st.size);

    check(px_h_close(r) == 0, "close", 0);
    check(px_h_info(r, &in) == -9, "closed handle is gone", px_h_info(r, &in));
    long r3 = px_h_restrict(d, PX_H_READ, 0);
    check(r3 != r && px_h_info(r, &in) < 0, "reused slot gets a new value; the old one stays dead", r3);
    int bad = 0;
    for (long v = 1; v < 20000; v += 7) if (v != d && v != r2 && v != r3 && px_h_info(v, &in) == 0) bad++;
    check(bad == 0, "guessed values find nothing", bad);
    check(px_h_info(d ^ 1, &in) < 0 && px_h_info(d ^ 64, &in) < 0 && px_h_info(0, &in) < 0 && px_h_info(-5, &in) < 0, "near values find nothing", 0);

    long e = px_h_restrict(d, PX_H_READ, 300);
    check(read_at(e, "IN.TXT", buf, sizeof buf) == 6, "expiring copy works at first", 0);
    usleep(400000);
    check(read_at(e, "IN.TXT", buf, sizeof buf) == -110, "and stops after 300 ms", read_at(e, "IN.TXT", buf, sizeof buf));
    check(px_h_close(e) == 0, "expired handle can still be closed", 0);

    int ends[2];
    check(px_chan_create(ends) == 0 && ends[0] > 0 && ends[1] > 0, "channel", ends[0]);
    unsigned nh = 0;
    check(send_text(ends[0], "hello", 0, 0) == 5 && recv_text(ends[1], buf, sizeof buf, 0, &nh, 1000) == 5 && !strcmp(buf, "hello"), "message across", 0);
    check(recv_text(ends[1], buf, sizeof buf, 0, &nh, 50) == -110, "empty channel times out", 0);
    int hv[1] = { (int)r3 };
    long noxfer = px_h_restrict(d, PX_H_READ, 0);
    hv[0] = (int)noxfer;
    check(send_text(ends[0], "x", hv, 1) == PX_EPERM, "handle without transfer right can't be sent", 0);
    check(px_h_info(noxfer, &in) == 0, "and stays", 0);
    hv[0] = ends[0];
    check(send_text(ends[0], "x", hv, 1) < 0, "a channel end can't be sent through itself", 0);

    // A jailed child: HBOX is its folder; it gets one channel end and the jail
    long jail = px_h_dir("/HBOX", PX_H_READ | PX_H_WRITE | PX_H_TRANSFER | PX_H_DUP);
    px_spawn_t so = { PX_SPAWN_JAIL, 0xFFFF, 1, 2, { ends[1], (int)jail }, { PX_H_READ | PX_H_WRITE, PX_H_READ | PX_H_WRITE } };
    long kid = px_h_spawn("/chandle.elf", &so);
    check(kid > 0, "jailed child started", kid);
    px_h_close(ends[1]);
    long g0 = px_h_dir("/HGIFT", PX_H_READ | PX_H_TRANSFER | PX_H_DUP | PX_H_REVOKE);
    long gift = px_h_restrict(g0, PX_H_READ | PX_H_TRANSFER | PX_H_DUP, 0);
    char msg[64];
    snprintf(msg, sizeof msg, "test %ld", d);
    hv[0] = (int)gift;
    check(send_text(ends[0], msg, hv, 1) > 0, "sent the child a gift handle and our own handle's value", 0);
    check(px_h_info(gift, &in) < 0, "sending moved the gift: we don't have it now", 0);
    nh = 0;
    long n = recv_text(ends[0], buf, sizeof buf, 0, &nh, 10000);
    check(n > 0 && !strcmp(buf, "child ok"), "child checks passed", n);
    check(px_h_revoke(g0) == 0, "revoke the gift folder", 0);
    check(px_h_info(g0, &in) < 0, "our own handle to it went too", 0);
    send_text(ends[0], "revoked", 0, 0);
    n = recv_text(ends[0], buf, sizeof buf, 0, &nh, 10000);
    check(n > 0 && !strcmp(buf, "child ok"), "child saw the revoke", n);
    long w = px_h_wait(kid, 10000);
    check(w == 0, "child exited by itself", w);
    check(recv_text(ends[0], buf, sizeof buf, 0, &nh, 2000) == -32, "its end closed with it", 0);

    // A child that only sleeps, stopped through its handle
    int e2[2];
    px_chan_create(e2);
    px_spawn_t s2 = { 0, 0xFFFF, -1, 1, { e2[1] }, { PX_H_READ | PX_H_WRITE } };
    long k2 = px_h_spawn("/chandle.elf", &s2);
    check(k2 > 0, "second child started", k2);
    send_text(e2[0], "sleep", 0, 0);
    long weak = px_h_restrict(k2, PX_H_WAIT, 0);
    check(weak > 0 && px_h_kill(weak) == PX_EPERM, "wait-only copy can't stop it", weak);
    check(px_h_wait(k2, 200) == -110, "it keeps running", 0);
    check(px_h_kill(k2) == 0, "stop it through its handle", 0);
    w = px_h_wait(k2, 5000);
    check(w == 1, "wait says it was stopped", w);

    unlink("/HBOX/NEW.TXT");
    check(px_h_at(d, "IN.TXT", PX_HAT_UNLINK, 0, 0) == 0, "delete through the handle", 0);
    unlink("/HOUT.TXT");
    unlink("/HGIFT/G.TXT");
    rmdir("/HBOX");
    rmdir("/HGIFT");
    printf("HANDLE done, failures %d\n", failures);
    return failures ? 1 : 0;
}
