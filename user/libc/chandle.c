// chandle.c - checks Key Hop (stage 42) handles from a program's side.
// The parent makes folder handles, narrows them, lets them expire, sends
// handles over a channel, and starts copies of itself: one kept inside the
// folder HBOX (a jail), one that only sleeps and is stopped through its
// process handle. A child knows it is one because it has start handles.
// Stage 47 (Pass Hop): file handles, open files and TCP listeners moved
// between processes, the last part handed to a child kept in PBOX with no
// network ability.
// Stage 49 (Dev Hop): abilities lent as handles to a child with no network
// ability: used, revoked, expired, closed, and never bringing back one the
// child gave up; device handles are the console's to make.
// Stage 51: starting and stopping programs lent too, to a child that has
// neither: it starts a program (which doesn't get the lent abilities) and
// stops a program it found by number, until the parent revokes them.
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

static long read_fd(long fd, char* buf, long cap) {
    long n = px_read(fd, buf, cap - 1);
    buf[n > 0 ? n : 0] = 0;
    return n;
}

// Stage 47: a child kept in /PBOX, without CAP_NET, given a file handle to a
// file outside its folder, an open file half read, and a TCP listener
static int pass_child(long ch, const char* msg, int* hs, unsigned nh) {
    who = "HPASS";
    char buf[256];
    int tcp = !strncmp(msg, "pass tcp", 8);
    int conn = !strcmp(msg, "pass tcp conn");
    check(nh == (conn ? 4u : tcp ? 3u : 2u), "got the handles", nh);
    check(px_open("/PSECRET.TXT") < 0, "file outside its folder refused by path", 0);
    long fd = px_h_fopen(hs[0], PX_HF_READ);
    check(fd >= 0 && read_fd(fd, buf, sizeof buf) == 6 && !strcmp(buf, "secret"), "but opens through the file handle it was given", fd);
    if (fd >= 0) px_close(fd);
    check(px_h_fopen(hs[0], PX_HF_REPLACE) == PX_EPERM, "read-only file handle can't write", 0);
    long fd2 = px_h_fdtake(hs[1]);
    check(fd2 >= 0 && read_fd(fd2, buf, sizeof buf) == 6 && !strcmp(buf, "cument"), "taken open file goes on where the parent stopped", fd2);
    if (fd2 >= 0) px_close(fd2);
    if (tcp) {
        long s = px_h_tcptake(hs[2]);
        check(s >= 0, "took the listener", s);
        check(px_tcp_listen(47013) < 0, "can't open a port of its own (no network ability)", 0);
        check(px_tcp_close(s) == 0, "but closes the one it was given", 0);
    }
    if (conn) {
        long c = px_h_tcptake(hs[3]);
        check(c >= 0, "took the connection", c);
        check(px_tcp_send(c, "moved", 5) == 5, "sends on it", 0);
        long got = 0, k;
        while (got < 5 && (k = px_tcp_recv(c, buf + got, 5 - got, 3000)) > 0) got += k;
        buf[got] = 0;
        check(got == 5 && !strcmp(buf, "moved"), "and gets the echo back", got);
        check(px_tcp_close(c) == 0, "closes it", 0);
    }
    printf("HPASS done, failures %d\n", failures);
    send_text(ch, failures ? "pass failed" : "pass ok", 0, 0);
    return failures ? 1 : 0;
}

// Stage 47 in the parent
static void pass_tests(void) {
    char buf[256];
    px_hinfo_t in;
    long all = PX_H_READ | PX_H_WRITE | PX_H_TRANSFER | PX_H_DUP | PX_H_REVOKE;
    mkdir("/PBOX", 0755);
    check(put_file("/PBOX/DOC.TXT", "document") == 0 && put_file("/PSECRET.TXT", "secret") == 0, "made PBOX/DOC.TXT and PSECRET.TXT", 0);

    // A handle to one file
    long fh = px_h_file(0, "/PBOX/DOC.TXT", all);
    check(fh > 0 && px_h_info(fh, &in) == 0 && in.kind == PX_KO_FILE && in.rights == (unsigned)all, "file handle", fh);
    long fd = px_h_fopen(fh, PX_HF_READ);
    check(fd >= 0 && read_fd(fd, buf, sizeof buf) == 8 && !strcmp(buf, "document"), "opens and reads", fd);
    if (fd >= 0) px_close(fd);
    check(px_h_file(0, "/PBOX", PX_H_READ) < 0, "a folder is not a file", 0);
    check(px_h_file(0, "/PNONE.TXT", PX_H_READ) < 0, "no file, no read handle", 0);
    long nf = px_h_file(0, "/PNEW.TXT", PX_H_WRITE);
    check(nf > 0, "a write handle may name a file to come", nf);
    fd = px_h_fopen(nf, PX_HF_REPLACE);
    check(fd >= 0 && px_fwrite(fd, "new", 3) == 3 && px_close(fd) == 0, "and makes it", fd);
    check(px_h_fopen(nf, PX_HF_READ) == PX_EPERM, "write-only handle can't read", 0);
    long ro = px_h_restrict(fh, PX_H_READ | PX_H_TRANSFER | PX_H_DUP, 0);
    check(px_h_fopen(ro, PX_HF_REPLACE) == PX_EPERM && px_h_fopen(ro, PX_HF_APPEND) == PX_EPERM, "read-only copy can't write", 0);
    long d = px_h_dir("/PBOX", PX_H_READ | PX_H_TRANSFER | PX_H_DUP);
    long df = px_h_file(d, "DOC.TXT", PX_H_READ);
    check(df > 0, "file handle from a folder handle", df);
    check(px_h_file(d, "DOC.TXT", PX_H_READ | PX_H_WRITE) == PX_EPERM, "never more than the folder's rights", 0);
    check(px_h_file(d, "../PSECRET.TXT", PX_H_READ) == PX_EPERM, "nor outside the folder", 0);
    long rv = px_h_restrict(fh, PX_H_READ | PX_H_REVOKE, 0);
    check(px_h_revoke(rv) == 0 && px_h_fopen(fh, PX_HF_READ) < 0, "revoke ends every handle to the file", 0);
    px_h_close(nf); px_h_close(ro); px_h_close(df); px_h_close(d); px_h_close(fh); px_h_close(rv);

    // An open file, moved
    fd = px_open("/PBOX/DOC.TXT");
    check(fd >= 0 && px_read(fd, buf, 2) == 2, "opened and read 2 bytes", fd);
    long mv = px_h_fdmove(fd, all);
    check(mv > 0 && px_h_info(mv, &in) == 0 && in.kind == PX_KO_FD && in.rights == (unsigned)(all & ~PX_H_WRITE), "moved into a handle, read rights only", (long)in.rights);
    check(px_read(fd, buf, 4) < 0, "the fd is gone here", 0);
    long fd2 = px_h_fdtake(mv);
    check(fd2 >= 0 && read_fd(fd2, buf, sizeof buf) == 6 && !strcmp(buf, "cument"), "taken back, it goes on where it was", fd2);
    check(px_h_fdtake(mv) < 0, "only once", 0);
    if (fd2 >= 0) px_close(fd2);
    px_h_close(mv);
    long wfd = px_create("/PBOX/W.TXT", 0);
    check(wfd >= 0 && px_fwrite(wfd, "half ", 5) == 5, "file being written", wfd);
    long wm = px_h_fdmove(wfd, all);
    long wfd2 = px_h_fdtake(wm);
    check(wfd2 >= 0 && px_fwrite(wfd2, "done", 4) == 4 && px_close(wfd2) == 0, "moved with its bytes, finished by the taker", wfd2);
    fd = px_open("/PBOX/W.TXT");
    check(fd >= 0 && read_fd(fd, buf, sizeof buf) == 9 && !strcmp(buf, "half done"), "all of it saved", fd);
    if (fd >= 0) px_close(fd);
    px_h_close(wm);
    long m2 = px_h_fdmove(px_open("/PBOX/DOC.TXT"), all);
    long m2r = px_h_restrict(m2, PX_H_TRANSFER | PX_H_DUP, 0);
    check(px_h_fdtake(m2r) == PX_EPERM, "a copy without the read right can't take it", 0);
    check(px_h_revoke(m2) == 0 && px_h_fdtake(m2) < 0, "revoked: closed, nobody takes it", 0);
    px_h_close(m2); px_h_close(m2r);
    long bm = px_h_fdmove(px_create("/PBOX/DROP.TXT", 0), all);
    check(bm > 0 && px_h_close(bm) == 0 && px_open("/PBOX/DROP.TXT") < 0, "dropped untaken: nothing saved", bm);

    // TCP listeners (no peer needed): moved, dropped, revoked
    long ls = px_tcp_listen(47011);
    int tcp = ls >= 0;
    check(1, tcp ? "network up: TCP checks on" : "no network: TCP checks skipped", ls);
    long th = 0;
    if (tcp) {
        th = px_h_tcpmove(ls, all);
        check(th > 0 && px_h_info(th, &in) == 0 && in.kind == PX_KO_TCP, "listener moved into a handle", th);
        check(px_tcp_close(ls) < 0, "the socket is gone here", 0);
        long l2 = px_tcp_listen(47012);
        long t2 = px_h_tcpmove(l2, all);
        check(t2 > 0 && px_h_close(t2) == 0, "second listener moved, handle dropped", t2);
        long l2b = px_tcp_listen(47012);
        check(l2b >= 0, "dropping it closed it: the port is free", l2b);
        long t3 = px_h_tcpmove(l2b, all);
        check(px_h_revoke(t3) == 0 && px_h_tcptake(t3) < 0, "revoked: nobody takes it", 0);
        long l2c = px_tcp_listen(47012);
        check(l2c >= 0 && px_tcp_close(l2c) == 0, "and the port is free again", l2c);
        px_h_close(t3);
    }

    // To a child kept in PBOX, without network ability
    int ends[2];
    px_chan_create(ends);
    long jail = px_h_dir("/PBOX", PX_H_READ | PX_H_TRANSFER | PX_H_DUP);
    px_spawn_t so = { PX_SPAWN_JAIL, 0xFFFF & ~0x08u, 1, 2, { ends[1], (int)jail }, { PX_H_READ | PX_H_WRITE, PX_H_READ } };
    long kid = px_h_spawn("/chandle.elf", &so);
    check(kid > 0, "child kept in PBOX started", kid);
    px_h_close(ends[1]);
    long sec = px_h_file(0, "/PSECRET.TXT", PX_H_READ | PX_H_TRANSFER);
    long half = px_open("/PBOX/DOC.TXT");
    px_read(half, buf, 2);
    long hm = px_h_fdmove(half, PX_H_READ | PX_H_TRANSFER);
    // a live connection too, when the test machine runs an echo server on
    // port 47100 (QEMU's 10.0.2.2 is the host)
    long cs = tcp ? px_tcp_connect(0x0A000202, 47100, 2000) : -1;
    long ch2 = -1;
    if (cs >= 0) {
        long got = 0, k;
        check(px_tcp_send(cs, "hi", 2) == 2, "connected to the echo server and sent", cs);
        while (got < 2 && (k = px_tcp_recv(cs, buf + got, 2 - got, 3000)) > 0) got += k;
        check(got == 2, "echo came back", got);
        ch2 = px_h_tcpmove(cs, PX_H_READ | PX_H_WRITE | PX_H_TRANSFER);
        check(ch2 > 0 && px_tcp_send(cs, "x", 1) < 0, "connection moved into a handle: no sending here", ch2);
    } else {
        check(1, "no echo server: live connection check skipped", cs);
    }
    int conn = ch2 > 0;
    int hv[4] = { (int)sec, (int)hm, (int)th, (int)ch2 };
    const char* what = conn ? "pass tcp conn" : tcp ? "pass tcp" : "pass";
    px_msg_t m = { (unsigned long)what, (unsigned)strlen(what), conn ? 4u : tcp ? 3u : 2u, (unsigned long)hv };
    check(px_chan_send(ends[0], &m) > 0, "sent it a file handle, an open file and the TCP sockets", 0);
    unsigned nh = 0;
    long n = recv_text(ends[0], buf, sizeof buf, 0, &nh, 10000);
    check(n > 0 && !strcmp(buf, "pass ok"), "its checks passed", n);
    check(px_h_wait(kid, 10000) == 0, "it exited", 0);
    if (tcp) {
        long again = px_tcp_listen(47011);
        check(again >= 0 && px_tcp_close(again) == 0, "it closed the listener: the port is free", again);
    }
    px_h_close(ends[0]);
    px_h_close(jail);
    unlink("/PBOX/DOC.TXT");
    unlink("/PBOX/W.TXT");
    unlink("/PNEW.TXT");
    unlink("/PSECRET.TXT");
    rmdir("/PBOX");
}


// Stage 49: a child started without CAP_NET (and that gave up writing
// files), lent abilities through handles
static int lend_child(long ch, int* hs, unsigned nh) {
    who = "HLEND";
    char buf[64];
    check(nh == 1, "got one handle", nh);
    px_hinfo_t in;
    check(px_h_info(hs[0], &in) == 0 && in.kind == PX_KO_CAP && in.rights == (PX_H_READ | PX_H_TRANSFER), "an ability handle, read and pass-on rights", (long)in.rights);
    long rtt = px_ping(0x0A000202, 1000);
    check(rtt >= 0, "ping works with the lent network ability", rtt);
    long t = px_tcp_listen(47021);
    check(t >= 0 && px_tcp_close(t) == 0, "so does a TCP listener", t);
    send_text(ch, "using", 0, 0);
    unsigned k = 8;
    long n = recv_text(ch, buf, sizeof buf, hs, &k, 5000);
    check(n > 0 && !strcmp(buf, "revoked"), "parent revoked it", n);
    check(px_ping(0x0A000202, 1000) == PX_EPERM, "revoked: no network at once", 0);
    send_text(ch, "next", 0, 0);
    k = 8;
    n = recv_text(ch, buf, sizeof buf, hs, &k, 5000);
    check(n > 0 && !strcmp(buf, "ttl") && k == 1, "one that lasts 300 ms", k);
    check(px_ping(0x0A000202, 1000) >= 0, "the 300 ms one works", 0);
    usleep(400000);
    check(px_ping(0x0A000202, 1000) == PX_EPERM, "and stops when it expires", 0);
    send_text(ch, "expired", 0, 0);
    k = 8;
    n = recv_text(ch, buf, sizeof buf, hs, &k, 5000);
    check(n > 0 && !strcmp(buf, "more") && k == 2, "a network handle and a file-writing one", k);
    check(px_ping(0x0A000202, 1000) >= 0, "network again", 0);
    check(px_h_close(hs[0]) == 0 && px_ping(0x0A000202, 1000) == PX_EPERM, "closing the handle ends it", 0);
    check(px_create("/HLEND.TXT", 0) == PX_EPERM, "it gave writing up: the handle can't give it back", 0);
    printf("HLEND done, failures %d\n", failures);
    send_text(ch, failures ? "lend failed" : "lend ok", 0, 0);
    return failures ? 1 : 0;
}

// Stage 49 in the parent
static void lend_tests(void) {
    char buf[64];
    px_hinfo_t in;
    check(px_h_cap(0x20, PX_H_READ) == -22 && px_h_cap(0, PX_H_READ) == -22, "the admin ability can't be lent", 0);
    long net = px_h_cap(0x08, PX_H_READ | PX_H_TRANSFER | PX_H_DUP | PX_H_REVOKE);
    check(net > 0 && px_h_info(net, &in) == 0 && in.kind == PX_KO_CAP, "network ability as a handle", net);
    check(px_h_dev(PX_DEV_KEYS, PX_H_READ) == PX_EPERM && px_h_dev(PX_DEV_CAMERA, PX_H_READ) == PX_EPERM, "device handles are the console's to make", 0);
    int ends[2];
    px_chan_create(ends);
    // no network ability (0x08) for the child
    px_spawn_t so = { 0, 0xFFFF & ~0x08u, 0, 1, { ends[1] }, { PX_H_READ | PX_H_WRITE } };
    long kid = px_h_spawn("/chandle.elf", &so);
    check(kid > 0, "child without network ability started", kid);
    px_h_close(ends[1]);
    unsigned nh = 0;
    send_text(ends[0], "lend", 0, 0);
    long n = recv_text(ends[0], buf, sizeof buf, 0, &nh, 10000);
    check(n > 0 && !strcmp(buf, "ready"), "child checked it has no network", n);
    long give = px_h_restrict(net, PX_H_READ | PX_H_TRANSFER, 0);
    int hv[2] = { (int)give, 0 };
    check(send_text(ends[0], "go", hv, 1) > 0, "lent it the network ability", 0);
    n = recv_text(ends[0], buf, sizeof buf, 0, &nh, 10000);
    check(n > 0 && !strcmp(buf, "using"), "it uses it", n);
    check(px_h_revoke(net) == 0, "revoked", 0);
    send_text(ends[0], "revoked", 0, 0);
    n = recv_text(ends[0], buf, sizeof buf, 0, &nh, 10000);
    check(n > 0 && !strcmp(buf, "next"), "it saw the network go", n);
    long net2 = px_h_cap(0x08, PX_H_READ | PX_H_TRANSFER | PX_H_DUP);
    hv[0] = (int)px_h_restrict(net2, PX_H_READ | PX_H_TRANSFER, 300);
    send_text(ends[0], "ttl", hv, 1);
    n = recv_text(ends[0], buf, sizeof buf, 0, &nh, 10000);
    check(n > 0 && !strcmp(buf, "expired"), "the 300 ms one ran out there", n);
    hv[0] = (int)px_h_restrict(net2, PX_H_READ | PX_H_TRANSFER, 0);
    hv[1] = (int)px_h_cap(0x02, PX_H_READ | PX_H_TRANSFER);
    send_text(ends[0], "more", hv, 2);
    n = recv_text(ends[0], buf, sizeof buf, 0, &nh, 10000);
    check(n > 0 && !strcmp(buf, "lend ok"), "its checks passed", n);
    check(px_h_wait(kid, 10000) == 0, "it exited", 0);
    px_h_close(net2);
    px_h_close(ends[0]);
}

// Stage 51: a child started without CAP_SPAWN and CAP_KILL
static int run_child(long ch, long vpid) {
    who = "HRUN";
    char buf[64];
    int hs[8];
    unsigned nh;
    px_spawn_t so = { 0, 0xFFFF, -1, 0, { 0 }, { 0 } };
    check(px_h_proc(vpid, PX_H_WAIT | PX_H_KILL) == PX_EPERM, "no stop ability: no handle to another program", 0);
    check(px_h_spawn("/hello.elf", &so) == PX_EPERM, "no start ability: can't start programs", 0);
    check(px_h_cap(0x04, PX_H_READ) == PX_EPERM && px_h_cap(0x10, PX_H_READ) == PX_EPERM, "can't lend what it doesn't have", 0);
    send_text(ch, "ready", 0, 0);
    nh = 8;
    long n = recv_text(ch, buf, sizeof buf, hs, &nh, 5000);
    check(n > 0 && !strcmp(buf, "go") && nh == 2, "got start and stop abilities as handles", nh);
    long h = px_h_spawn("/hello.elf", &so);
    check(h > 0 && px_h_wait(h, 5000) == 0, "starts a program with the lent ability", h);
    // its own child gets only the abilities it has itself
    int e[2];
    px_chan_create(e);
    px_spawn_t sc = { 0, 0xFFFF, -1, 1, { e[1] }, { PX_H_READ | PX_H_WRITE } };
    long g = px_h_spawn("/chandle.elf", &sc);
    px_h_close(e[1]);
    send_text(e[0], "caps", 0, 0);
    unsigned k = 0;
    n = recv_text(e[0], buf, sizeof buf, 0, &k, 5000);
    long gc = n > 0 ? strtol(buf, 0, 10) : -1;
    check(g > 0 && gc >= 0 && !(gc & 0x14), "its child doesn't get the lent abilities", gc);
    px_h_wait(g, 5000);
    px_h_close(e[0]);
    long v = px_h_proc(vpid, PX_H_WAIT | PX_H_KILL | PX_H_TRANSFER);
    px_hinfo_t in;
    check(v > 0 && px_h_info(v, &in) == 0 && in.kind == PX_KO_PROC && in.rights == (PX_H_WAIT | PX_H_KILL | PX_H_TRANSFER), "a handle to the sleeper, by its number", v);
    check(px_h_proc(0x7FFFFFF, PX_H_WAIT) == -2, "no program with that number", 0);
    check(px_h_proc(1, PX_H_WAIT) < 0, "no handle to a kernel task", 0);
    check(px_h_kill(v) == 0 && px_h_wait(v, 5000) == 1, "stops it with the lent ability", 0);
    send_text(ch, "used", 0, 0);
    k = 0;
    n = recv_text(ch, buf, sizeof buf, 0, &k, 5000);
    check(n > 0 && !strcmp(buf, "revoked"), "parent revoked both", n);
    check(px_h_spawn("/hello.elf", &so) == PX_EPERM, "revoked: no starting at once", 0);
    check(px_h_proc(px_getpid(), PX_H_WAIT) == PX_EPERM, "nor handles by number", 0);
    printf("HRUN done, failures %d\n", failures);
    send_text(ch, failures ? "run failed" : "run ok", 0, 0);
    return failures ? 1 : 0;
}

// Stage 51 in the parent
static void run_tests(void) {
    char buf[64];
    unsigned nh = 0;
    // a sleeper that says its number
    int ev[2];
    px_chan_create(ev);
    px_spawn_t sv = { 0, 0xFFFF, -1, 1, { ev[1] }, { PX_H_READ | PX_H_WRITE } };
    long vk = px_h_spawn("/chandle.elf", &sv);
    px_h_close(ev[1]);
    send_text(ev[0], "pid", 0, 0);
    long n = recv_text(ev[0], buf, sizeof buf, 0, &nh, 5000);
    long vpid = n > 0 ? strtol(buf, 0, 10) : -1;
    check(vk > 0 && vpid > 0, "a sleeper that told its number", vpid);
    long own = px_h_proc(vpid, PX_H_WAIT);
    check(own > 0 && px_h_kill(own) == PX_EPERM, "our own stop ability gives a handle; wait-only can't stop", own);
    px_h_close(own);
    int ends[2];
    px_chan_create(ends);
    // no start (0x04) and no stop (0x10) for the worker
    px_spawn_t so = { 0, 0xFFFF & ~0x14u, -1, 1, { ends[1] }, { PX_H_READ | PX_H_WRITE } };
    long kid = px_h_spawn("/chandle.elf", &so);
    check(kid > 0, "child without start and stop abilities started", kid);
    px_h_close(ends[1]);
    snprintf(buf, sizeof buf, "run %ld", vpid);
    send_text(ends[0], buf, 0, 0);
    n = recv_text(ends[0], buf, sizeof buf, 0, &nh, 10000);
    check(n > 0 && !strcmp(buf, "ready"), "child checked it can do neither", n);
    long sp = px_h_cap(0x04, PX_H_READ | PX_H_TRANSFER | PX_H_DUP | PX_H_REVOKE);
    long st = px_h_cap(0x10, PX_H_READ | PX_H_TRANSFER | PX_H_DUP | PX_H_REVOKE);
    int hv[2] = { (int)px_h_restrict(sp, PX_H_READ | PX_H_TRANSFER, 0), (int)px_h_restrict(st, PX_H_READ | PX_H_TRANSFER, 0) };
    check(sp > 0 && st > 0 && send_text(ends[0], "go", hv, 2) > 0, "lent it starting and stopping", 0);
    n = recv_text(ends[0], buf, sizeof buf, 0, &nh, 10000);
    check(n > 0 && !strcmp(buf, "used"), "it used them", n);
    check(px_h_wait(vk, 3000) == 1, "the sleeper was stopped by the child", 0);
    check(px_h_revoke(sp) == 0 && px_h_revoke(st) == 0, "revoked both", 0);
    send_text(ends[0], "revoked", 0, 0);
    n = recv_text(ends[0], buf, sizeof buf, 0, &nh, 10000);
    check(n > 0 && !strcmp(buf, "run ok"), "its checks passed", n);
    check(px_h_wait(kid, 10000) == 0, "it exited", 0);
    px_h_close(ends[0]);
    px_h_close(ev[0]);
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
    if (n >= 0 && !strcmp(buf, "pid")) {   // stage 51: says its number, then sleeps
        char t[24];
        snprintf(t, sizeof t, "%ld", px_getpid());
        send_text(ch, t, 0, 0);
        for (;;) usleep(20000);
    }
    if (n >= 0 && !strcmp(buf, "caps")) {  // stage 51: says its abilities
        char t[24];
        snprintf(t, sizeof t, "%ld", (long)((unsigned long)px_whoami() >> 32));
        send_text(ch, t, 0, 0);
        return 0;
    }
    if (n >= 0 && !strncmp(buf, "run ", 4)) return run_child(ch, strtol(buf + 4, 0, 10));
    if (n >= 0 && !strncmp(buf, "pass", 4)) return pass_child(ch, buf, hs, nh);
    if (n >= 0 && !strcmp(buf, "lend")) {
        px_dropcap(0x02);               // gives writing files up for good
        check(px_ping(0x0A000202, 1000) == PX_EPERM, "no network ability of its own", 0);
        check(px_h_cap(0x08, PX_H_READ) == PX_EPERM, "can't lend what it doesn't have", 0);
        send_text(ch, "ready", 0, 0);
        nh = 8;
        n = recv_text(ch, buf, sizeof buf, hs, &nh, 5000);
        check(n > 0 && !strcmp(buf, "go"), "parent sends the handle", n);
        return lend_child(ch, hs, nh);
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

    pass_tests();
    lend_tests();
    run_tests();

    unlink("/HBOX/NEW.TXT");
    check(px_h_at(d, "IN.TXT", PX_HAT_UNLINK, 0, 0) == 0, "delete through the handle", 0);
    unlink("/HOUT.TXT");
    unlink("/HGIFT/G.TXT");
    rmdir("/HBOX");
    rmdir("/HGIFT");
    printf("HANDLE done, failures %d\n", failures);
    return failures ? 1 : 0;
}
