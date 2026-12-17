// lsrv.c - Linux as the far end for user/tcpb.c, to test Proxima's TCP
// against a full stack (window scaling, SACK) instead of QEMU's user network,
// which offers neither. Runs as init at 10.0.2.2 in a second QEMU joined to
// Proxima's by a socket netdev (see lsrv.sh), and serves what tcphost.py
// serves: 7778 echo, 7779 sink (8 MB, then answers one byte), 7780 source
// (8 MB of the test pattern).
// Build: gcc -O2 -static -o lsrv lsrv.c
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#define BIG (8L * 1024 * 1024)
static unsigned char blk[128 * 1024], in[65536];
static unsigned char pat(unsigned long i) { return (unsigned char)(i * 131 + (i >> 9)); }

static void ifup(void) {
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq r;
    memset(&r, 0, sizeof r);
    strcpy(r.ifr_name, "eth0");
    struct sockaddr_in* a = (struct sockaddr_in*)&r.ifr_addr;
    a->sin_family = AF_INET;
    a->sin_addr.s_addr = htonl(0x0A000202);
    if (ioctl(s, SIOCSIFADDR, &r)) perror("addr");
    a->sin_addr.s_addr = htonl(0xFFFFFF00);
    if (ioctl(s, SIOCSIFNETMASK, &r)) perror("mask");
    ioctl(s, SIOCGIFFLAGS, &r);
    r.ifr_flags |= IFF_UP | IFF_RUNNING;
    if (ioctl(s, SIOCSIFFLAGS, &r)) perror("up");
    close(s);
}

static int listen_on(int port) {
    int s = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port) };
    if (bind(s, (struct sockaddr*)&a, sizeof a) || listen(s, 4)) { perror("listen"); return -1; }
    return s;
}

static void serve(int port) {
    int l = listen_on(port);
    for (;;) {
        int c = accept(l, NULL, NULL);
        if (c < 0) continue;
        int one = 1;
        setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        if (port == 7778) {
            long n;
            while ((n = recv(c, in, sizeof in, 0)) > 0)
                for (long d = 0; d < n;) { long w = send(c, in + d, n - d, 0); if (w <= 0) break; d += w; }
        } else if (port == 7779) {
            long got = 0, n;
            while (got < BIG && (n = recv(c, in, sizeof in, 0)) > 0) got += n;
            send(c, "K", 1, 0);
            printf("LSRV sink got %ld\n", got);
        } else {
            for (long sent = 0; sent < BIG;) {
                long n = send(c, blk + sent % sizeof blk, sizeof blk - sent % sizeof blk, 0);
                if (n <= 0) break;
                sent += n;
            }
        }
        close(c);
    }
}

int main(void) {
    mkdir("/dev", 0755); mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
    mkdir("/proc", 0755); mount("proc", "/proc", "proc", 0, NULL);
    int fd = open("/e1000.ko.zst", O_RDONLY);
    if (fd < 0 || syscall(SYS_finit_module, fd, "", 4)) perror("e1000");
    sleep(1);
    ifup();
    for (long i = 0; i < (long)sizeof blk; i++) blk[i] = pat((unsigned long)i);
    printf("LSRV up\n");
    fflush(stdout);
    if (fork() == 0) serve(7778);
    if (fork() == 0) serve(7779);
    serve(7780);
    return 0;
}
