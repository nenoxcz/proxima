// ltcp.c - the Linux side of user/tcpb.c: runs as init in the same QEMU setup
// (q35, e1000, user network), sets up the network by hand, and does the same
// four TCP tests against tools/linux-compare/tcphost.py on the host.
// Build: gcc -O2 -static -o ltcp ltcp.c (see ltcp.sh).
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <fcntl.h>
#include <net/if.h>
#include <net/route.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define BIG  (8L * 1024 * 1024)
#define ECHO (256L * 1024)
static unsigned char buf[65536], in[65536];
static long fails;

static long now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000L + t.tv_nsec / 1000;
}
static unsigned char pat(unsigned long i) { return (unsigned char)(i * 131 + (i >> 9)); }

static int conn(int port) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port) };
    a.sin_addr.s_addr = htonl(0x0A000202);
    for (int i = 0; i < 50; i++) {
        if (connect(s, (struct sockaddr*)&a, sizeof a) == 0) return s;
        usleep(100000);
    }
    close(s);
    return -1;
}

static void speed(const char* what, long bytes, long us) {
    if (us <= 0) us = 1;
    printf("TCPB %s%ld MB/s\nTCPB %stime %ld ms\n", what, bytes / us, what, us / 1000);
}

static void upload(void) {
    int s = conn(7779);
    if (s < 0) { printf("TCPB upload connect failed\n"); fails++; return; }
    for (long i = 0; i < (long)sizeof buf; i++) buf[i] = pat((unsigned long)i);
    long t0 = now_us(), sent = 0;
    while (sent < BIG) {
        long n = send(s, buf, sizeof buf, 0);
        if (n <= 0) { printf("TCPB upload send failed\n"); fails++; close(s); return; }
        sent += n;
    }
    long n = recv(s, in, 1, 0);
    long us = now_us() - t0;
    if (n != 1) { printf("TCPB upload no answer\n"); fails++; }
    else speed("upload 8 MB ", BIG, us);
    close(s);
}

static void download(void) {
    int s = conn(7780);
    if (s < 0) { printf("TCPB download connect failed\n"); fails++; return; }
    long t0 = now_us(), got = 0, bad = 0;
    for (;;) {
        long n = recv(s, in, sizeof in, 0);
        if (n <= 0) break;
        for (long i = 0; i < n; i++) if (in[i] != pat((unsigned long)(got + i))) bad++;
        got += n;
    }
    long us = now_us() - t0;
    if (got != BIG || bad) { printf("TCPB download bytes %ld wrong %ld\n", got, bad); fails++; }
    else speed("download 8 MB ", BIG, us);
    close(s);
}

static void echo(void) {
    int s = conn(7778);
    if (s < 0) { printf("TCPB echo connect failed\n"); fails++; return; }
    long t0 = now_us(), sent = 0, got = 0, bad = 0;
    while (got < ECHO) {
        if (sent < ECHO) {
            for (int i = 0; i < 4096; i++) buf[i] = pat((unsigned long)(sent + i));
            long n = send(s, buf, 4096, 0);
            if (n <= 0) { fails++; break; }
            sent += n;
        }
        long n = recv(s, in, sizeof in, sent < ECHO ? MSG_DONTWAIT : 0);
        if (n < 0 && sent < ECHO) continue;
        if (n <= 0) { printf("TCPB echo receive ended at %ld\n", got); fails++; break; }
        for (long i = 0; i < n; i++) if (in[i] != pat((unsigned long)(got + i))) bad++;
        got += n;
    }
    long us = now_us() - t0;
    if (bad) { printf("TCPB echo wrong %ld\n", bad); fails++; }
    printf("TCPB echo 256 KB time %ld ms\n", us / 1000);
    close(s);
}

static void ping(void) {
    int s = conn(7778);
    if (s < 0) { printf("TCPB ping connect failed\n"); fails++; return; }
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);   // Proxima has no Nagle
    for (int i = 0; i < 64; i++) buf[i] = (unsigned char)i;
    long t0 = now_us();
    for (int r = 0; r < 200; r++) {
        if (send(s, buf, 64, 0) != 64) { fails++; break; }
        long got = 0;
        while (got < 64) {
            long n = recv(s, in + got, 64 - got, 0);
            if (n <= 0) { fails++; r = 200; break; }
            got += n;
        }
    }
    printf("TCPB ping 64 B round trip %ld us\n", (now_us() - t0) / 200);
    close(s);
}

static void ifup(void) {
    int fd = open("/e1000.ko.zst", O_RDONLY);
    if (fd >= 0) { syscall(SYS_finit_module, fd, "", 4 /* MODULE_INIT_COMPRESSED_FILE */); close(fd); }
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq r;
    for (int tries = 0; tries < 100; tries++) {
        memset(&r, 0, sizeof r);
        strcpy(r.ifr_name, "eth0");
        if (ioctl(s, SIOCGIFFLAGS, &r) == 0) break;
        usleep(50000);
    }
    struct sockaddr_in* a = (struct sockaddr_in*)&r.ifr_addr;
    memset(&r, 0, sizeof r); strcpy(r.ifr_name, "eth0");
    a->sin_family = AF_INET; a->sin_addr.s_addr = htonl(0x0A00020F);
    ioctl(s, SIOCSIFADDR, &r);
    memset(&r, 0, sizeof r); strcpy(r.ifr_name, "eth0");
    a->sin_family = AF_INET; a->sin_addr.s_addr = htonl(0xFFFFFF00);
    ioctl(s, SIOCSIFNETMASK, &r);
    memset(&r, 0, sizeof r); strcpy(r.ifr_name, "eth0");
    ioctl(s, SIOCGIFFLAGS, &r);
    r.ifr_flags |= IFF_UP | IFF_RUNNING;
    ioctl(s, SIOCSIFFLAGS, &r);
    struct rtentry rt;
    memset(&rt, 0, sizeof rt);
    ((struct sockaddr_in*)&rt.rt_dst)->sin_family = AF_INET;
    ((struct sockaddr_in*)&rt.rt_genmask)->sin_family = AF_INET;
    struct sockaddr_in* g = (struct sockaddr_in*)&rt.rt_gateway;
    g->sin_family = AF_INET; g->sin_addr.s_addr = htonl(0x0A000202);
    rt.rt_flags = RTF_UP | RTF_GATEWAY;
    ioctl(s, SIOCADDRT, &rt);
    close(s);
    sleep(2);   // link up
}

int main(void) {
    mkdir("/dev", 0755);
    mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
    mkdir("/proc", 0755);
    mount("proc", "/proc", "proc", 0, NULL);
    ifup();
    printf("TCPB cores %ld\n", sysconf(_SC_NPROCESSORS_ONLN));
    upload();
    download();
    echo();
    ping();
    printf("TCPB failures %ld\n", fails);
    fflush(stdout);
    sync();
    reboot(RB_POWER_OFF);
    return 0;
}
