// Stage 67: WS2_32.DLL, Windows sockets (Winsock 2) on Proxima's TCP (kernel/net/tcp.c).
// IPv4 TCP: socket, bind, listen, accept, connect, send, recv, select, WSAPoll,
// non-blocking mode, receive timeouts. Names: numbers and "localhost" only (no DNS
// yet). UDP and IPv6 sockets are refused with the usual Winsock errors. The
// kernel asks the user before a program first uses the network (stage 55).
#include "pxw.h"

typedef uint64_t SOCKET;
#define INVALID_SOCKET ((SOCKET)~0ULL)
#define SOCKET_ERROR (-1)
enum {
    PX_TCP_CONNECT = 23, PX_TCP_LISTEN = 24, PX_TCP_ACCEPT = 25, PX_TCP_SEND = 26,
    PX_TCP_RECV = 27, PX_TCP_CLOSE = 28,
};
// Winsock error numbers
#define WSAEINTR 10004
#define WSAEBADF 10009
#define WSAEFAULT 10014
#define WSAEINVAL 10022
#define WSAEMFILE 10024
#define WSAEWOULDBLOCK 10035
#define WSAENOTSOCK 10038
#define WSAEPROTONOSUPPORT 10043
#define WSAESOCKTNOSUPPORT 10044
#define WSAEOPNOTSUPP 10045
#define WSAEAFNOSUPPORT 10047
#define WSAEADDRINUSE 10048
#define WSAENETDOWN 10050
#define WSAECONNRESET 10054
#define WSAENOBUFS 10055
#define WSAEISCONN 10056
#define WSAENOTCONN 10057
#define WSAESHUTDOWN 10058
#define WSAETIMEDOUT 10060
#define WSAECONNREFUSED 10061
#define WSAHOST_NOT_FOUND 11001
#define WSANOTINITIALISED 10093
#define EAI_NONAME 11001
#define EAI_FAMILY 10047

static inline void set_err(int e) { int v = e; pxw_memcpy(pxw_teb() + TEB_LAST_ERROR, &v, 4); }
static inline int get_err(void) { int v; pxw_memcpy(&v, pxw_teb() + TEB_LAST_ERROR, 4); return v; }

// The kernel's TCP errors (kernel/include/net.h) as Winsock ones
static int wsa_of(int64_t r) {
    switch ((int)-r) {
    case 24: return WSAENOBUFS;
    case 98: return WSAEADDRINUSE;
    case 110: return WSAETIMEDOUT;
    case 111: return WSAECONNREFUSED;
    case 104: return WSAECONNRESET;
    case 32: return WSAESHUTDOWN;
    case 13: case 1: return WSAENETDOWN;        // the user said no to the network
    default: return WSAEINVAL;
    }
}

// accept also hands back the peer (in r8)
static inline int64_t q2r8(int64_t n, int64_t a, int64_t b, uint64_t* r8) {
    int64_t r; uint64_t x;
    __asm__ volatile("syscall\n\tmov %%r8, %1" : "=a"(r), "=r"(x) : "a"(n), "D"(a), "S"(b) : "rcx", "r11", "r8", "memory");
    *r8 = x;
    return r;
}

// --- Sockets ---
#define NSOCK 256
#define PREF 4096
typedef struct {
    uint8_t used, kind, nonblock, closed;   // kind: 1 TCP (new), 2 connected, 3 listening
    uint8_t shut_rd, shut_wr;
    int64_t h;                             // the kernel's handle
    int64_t pend;                          // a connection select() took from a listener
    uint64_t pend_peer;
    uint32_t my_ip, peer_ip;
    uint16_t my_port, peer_port;
    uint32_t rcvtimeo;                     // ms, 0: none
    uint32_t blen, boff;                   // bytes select() read ahead
    uint8_t buf[PREF];
} sock_t;
static sock_t* socks[NSOCK];
static int lock;
static void lk(void) { while (__atomic_exchange_n(&lock, 1, __ATOMIC_ACQUIRE)) q0(PX_YIELD); }
static void ulk(void) { __atomic_store_n(&lock, 0, __ATOMIC_RELEASE); }

static sock_t* sk(SOCKET s) {
    if (s < 0x100 || s >= 0x100 + NSOCK * 4 || (s & 3)) { set_err(WSAENOTSOCK); return NULL; }
    sock_t* p = socks[(s - 0x100) / 4];
    if (!p || !p->used) { set_err(WSAENOTSOCK); return NULL; }
    return p;
}
static SOCKET new_sock(int kind) {
    sock_t* p = (sock_t*)PxHeapAlloc(sizeof(sock_t), 1);
    if (!p) { set_err(WSAENOBUFS); return INVALID_SOCKET; }
    p->used = 1; p->kind = (uint8_t)kind; p->h = -1; p->pend = -1;
    lk();
    for (int i = 0; i < NSOCK; i++) if (!socks[i]) { socks[i] = p; ulk(); return 0x100 + (SOCKET)i * 4; }
    ulk();
    PxHeapFree(p);
    set_err(WSAEMFILE);
    return INVALID_SOCKET;
}

typedef struct { uint16_t family; uint16_t port; uint32_t addr; uint8_t zero[8]; } sockaddr_in_t;
static uint16_t bs16(uint16_t v) { return (uint16_t)(v >> 8 | v << 8); }
static uint32_t bs32(uint32_t v) { return __builtin_bswap32(v); }
// Proxima's TCP takes and gives IPv4 addresses as numbers (10.0.2.15 = 0x0a00020f);
// Winsock keeps them in network byte order
static uint32_t kip(uint32_t net) { return bs32(net); }

typedef struct { WORD wVersion, wHighVersion; uint16_t iMaxSockets, iMaxUdpDg; char* lpVendorInfo; char szDescription[257]; char szSystemStatus[129]; } WSADATA;

EXPORT int WSAStartup(WORD ver, WSADATA* d) {
    if (!d) return WSAEFAULT;
    pxw_memset(d, 0, sizeof *d);
    d->wVersion = ver < 0x0202 ? ver : 0x0202;
    d->wHighVersion = 0x0202;
    d->iMaxSockets = NSOCK;
    pxw_memcpy(d->szDescription, "Proxima Winsock 2.2", 20);
    pxw_memcpy(d->szSystemStatus, "Running", 8);
    return 0;
}
EXPORT int WSACleanup(void) { return 0; }
EXPORT int WSAGetLastError(void) { return get_err(); }
EXPORT void WSASetLastError(int e) { set_err(e); }

EXPORT SOCKET socket(int af, int type, int proto) {
    (void)proto;
    if (af != 2) { set_err(WSAEAFNOSUPPORT); return INVALID_SOCKET; }
    if ((type & 0xff) != 1) { set_err(WSAESOCKTNOSUPPORT); return INVALID_SOCKET; }
    return new_sock(1);
}
EXPORT SOCKET WSASocketW(int af, int type, int proto, void* info, unsigned g, DWORD flags) {
    (void)info; (void)g; (void)flags;
    return socket(af, type, proto);
}
EXPORT SOCKET WSASocketA(int af, int type, int proto, void* info, unsigned g, DWORD flags) {
    return WSASocketW(af, type, proto, info, g, flags);
}

EXPORT int closesocket(SOCKET s) {
    sock_t* p = sk(s);
    if (!p) return SOCKET_ERROR;
    if (p->h >= 0) q1(PX_TCP_CLOSE, p->h);
    if (p->pend >= 0) q1(PX_TCP_CLOSE, p->pend);
    lk(); socks[(s - 0x100) / 4] = NULL; ulk();
    PxHeapFree(p);
    return 0;
}

EXPORT int bind(SOCKET s, const sockaddr_in_t* a, int len) {
    sock_t* p = sk(s);
    if (!p) return SOCKET_ERROR;
    if (!a || len < 16) { set_err(WSAEFAULT); return SOCKET_ERROR; }
    if (a->family != 2) { set_err(WSAEAFNOSUPPORT); return SOCKET_ERROR; }
    p->my_port = bs16(a->port);
    p->my_ip = a->addr;
    return 0;
}

EXPORT int listen(SOCKET s, int backlog) {
    (void)backlog;
    sock_t* p = sk(s);
    if (!p) return SOCKET_ERROR;
    if (p->kind == 3) return 0;
    if (p->kind != 1 || !p->my_port) { set_err(WSAEINVAL); return SOCKET_ERROR; }
    int64_t h = q1(PX_TCP_LISTEN, p->my_port);
    if (h < 0) { set_err(wsa_of(h)); return SOCKET_ERROR; }
    p->h = h; p->kind = 3;
    return 0;
}

static void fill_addr(sockaddr_in_t* a, int* len, uint32_t ip, uint16_t port) {
    if (!a || !len || *len < 16) return;
    pxw_memset(a, 0, 16);
    a->family = 2; a->port = bs16(port); a->addr = ip;
    *len = 16;
}

EXPORT SOCKET accept(SOCKET s, sockaddr_in_t* a, int* len) {
    sock_t* p = sk(s);
    if (!p) return INVALID_SOCKET;
    if (p->kind != 3) { set_err(WSAEINVAL); return INVALID_SOCKET; }
    int64_t h; uint64_t peer;
    if (p->pend >= 0) { h = p->pend; peer = p->pend_peer; p->pend = -1; }
    else {
        for (;;) {
            h = q2r8(PX_TCP_ACCEPT, p->h, p->nonblock ? 0 : 600000, &peer);
            if (h >= 0 || p->nonblock || -h != 110) break;
        }
        if (h < 0) { set_err(-h == 110 ? WSAEWOULDBLOCK : wsa_of(h)); return INVALID_SOCKET; }
    }
    SOCKET n = new_sock(2);
    if (n == INVALID_SOCKET) { q1(PX_TCP_CLOSE, h); return INVALID_SOCKET; }
    sock_t* c = sk(n);
    c->h = h; c->peer_ip = bs32((uint32_t)peer); c->peer_port = (uint16_t)(peer >> 32);
    c->my_ip = p->my_ip; c->my_port = p->my_port;
    fill_addr(a, len, c->peer_ip, c->peer_port);
    return n;
}
EXPORT SOCKET WSAAccept(SOCKET s, sockaddr_in_t* a, int* len, void* cond, uintptr_t data) {
    (void)cond; (void)data;
    return accept(s, a, len);
}

EXPORT int connect(SOCKET s, const sockaddr_in_t* a, int len) {
    sock_t* p = sk(s);
    if (!p) return SOCKET_ERROR;
    if (!a || len < 16) { set_err(WSAEFAULT); return SOCKET_ERROR; }
    if (a->family != 2) { set_err(WSAEAFNOSUPPORT); return SOCKET_ERROR; }
    if (p->kind != 1) { set_err(WSAEISCONN); return SOCKET_ERROR; }
    uint16_t port = bs16(a->port);
    int64_t h = q2(PX_TCP_CONNECT, (int64_t)kip(a->addr) | (int64_t)port << 32, 30000);
    if (h < 0) { set_err(wsa_of(h)); return SOCKET_ERROR; }
    p->h = h; p->kind = 2; p->peer_ip = a->addr; p->peer_port = port;
    return 0;
}

EXPORT int send(SOCKET s, const char* b, int n, int flags) {
    (void)flags;
    sock_t* p = sk(s);
    if (!p) return SOCKET_ERROR;
    if (p->kind != 2) { set_err(WSAENOTCONN); return SOCKET_ERROR; }
    if (p->shut_wr) { set_err(WSAESHUTDOWN); return SOCKET_ERROR; }
    if (n <= 0) return 0;
    int64_t r = q3(PX_TCP_SEND, p->h, (int64_t)b, n);
    if (r < 0) { set_err(wsa_of(r)); return SOCKET_ERROR; }
    return (int)r;
}
EXPORT int sendto(SOCKET s, const char* b, int n, int flags, const void* to, int tolen) {
    (void)to; (void)tolen;
    return send(s, b, n, flags);
}

// Read what is waiting (up to max) without blocking: >0 bytes, 0 peer closed, -1 nothing yet
static int64_t take_now(sock_t* p, void* b, uint32_t max, uint32_t wait_ms) {
    int64_t r = q3(PX_TCP_RECV, p->h, (int64_t)b, (int64_t)max | (int64_t)wait_ms << 32);
    if (r == -110) return -1;
    return r;
}
// select()/WSAPoll: is there something to read (data, end, or a connection)?
static int readable(sock_t* p) {
    if (p->kind == 3) {
        if (p->pend >= 0) return 1;
        uint64_t peer;
        int64_t h = q2r8(PX_TCP_ACCEPT, p->h, 0, &peer);
        if (h >= 0) { p->pend = h; p->pend_peer = peer; return 1; }
        return 0;
    }
    if (p->kind != 2) return 0;
    if (p->blen || p->closed) return 1;
    int64_t r = take_now(p, p->buf, PREF, 0);
    if (r > 0) { p->blen = (uint32_t)r; p->boff = 0; return 1; }
    if (r == 0 || r < -1) { p->closed = 1; return 1; }
    return 0;
}

EXPORT int recv(SOCKET s, char* b, int n, int flags) {
    sock_t* p = sk(s);
    if (!p) return SOCKET_ERROR;
    if (p->kind != 2) { set_err(WSAENOTCONN); return SOCKET_ERROR; }
    if (n <= 0) return 0;
    int peek = flags & 2;                        // MSG_PEEK
    if (p->blen) {
        uint32_t k = (uint32_t)n < p->blen ? (uint32_t)n : p->blen;
        pxw_memcpy(b, p->buf + p->boff, k);
        if (!peek) { p->boff += k; p->blen -= k; }
        return (int)k;
    }
    if (p->closed) return 0;
    if (peek) {
        if (!readable(p)) { set_err(WSAEWOULDBLOCK); return SOCKET_ERROR; }
        return recv(s, b, n, flags);
    }
    uint32_t wait = p->nonblock ? 0 : (p->rcvtimeo ? p->rcvtimeo : 600000);
    for (;;) {
        int64_t r = take_now(p, b, (uint32_t)n, wait);
        if (r >= 0) { if (r == 0) p->closed = 1; return (int)r; }
        if (r == -1) {
            if (p->nonblock) { set_err(WSAEWOULDBLOCK); return SOCKET_ERROR; }
            if (p->rcvtimeo) { set_err(WSAETIMEDOUT); return SOCKET_ERROR; }
            continue;                            // no time limit: wait on
        }
        set_err(wsa_of(r));
        return SOCKET_ERROR;
    }
}
EXPORT int recvfrom(SOCKET s, char* b, int n, int flags, sockaddr_in_t* from, int* fl) {
    int r = recv(s, b, n, flags);
    sock_t* p = r >= 0 ? sk(s) : NULL;
    if (p) fill_addr(from, fl, p->peer_ip, p->peer_port);
    return r;
}

typedef struct { DWORD len; char* buf; } WSABUF;
EXPORT int WSASend(SOCKET s, WSABUF* bufs, DWORD n, DWORD* sent, DWORD flags, void* ov, void* cr) {
    if (ov || cr) { set_err(WSAEOPNOTSUPP); return SOCKET_ERROR; }
    DWORD total = 0;
    for (DWORD i = 0; i < n; i++) {
        int r = send(s, bufs[i].buf, (int)bufs[i].len, (int)flags);
        if (r < 0) { if (!total) return SOCKET_ERROR; break; }
        total += (DWORD)r;
        if ((DWORD)r < bufs[i].len) break;
    }
    if (sent) *sent = total;
    return 0;
}
EXPORT int WSARecv(SOCKET s, WSABUF* bufs, DWORD n, DWORD* got, DWORD* flags, void* ov, void* cr) {
    if (ov || cr || !n) { set_err(WSAEOPNOTSUPP); return SOCKET_ERROR; }
    int r = recv(s, bufs[0].buf, (int)bufs[0].len, flags ? (int)*flags : 0);
    if (r < 0) return SOCKET_ERROR;
    if (got) *got = (DWORD)r;
    return 0;
}

EXPORT int shutdown(SOCKET s, int how) {
    sock_t* p = sk(s);
    if (!p) return SOCKET_ERROR;
    if (how == 0 || how == 2) p->shut_rd = 1;
    if (how == 1 || how == 2) p->shut_wr = 1;
    return 0;
}

#define SOL_SOCKET 0xffff
EXPORT int setsockopt(SOCKET s, int level, int opt, const char* v, int len) {
    sock_t* p = sk(s);
    if (!p) return SOCKET_ERROR;
    if (level == SOL_SOCKET && opt == 0x1006 && v && len >= 4) {      // SO_RCVTIMEO
        DWORD t; pxw_memcpy(&t, v, 4); p->rcvtimeo = t;
    }
    return 0;                                    // the rest (TCP_NODELAY, SO_REUSEADDR, ...) need nothing here
}
EXPORT int getsockopt(SOCKET s, int level, int opt, char* v, int* len) {
    sock_t* p = sk(s);
    if (!p) return SOCKET_ERROR;
    if (!v || !len || *len < 4) { set_err(WSAEFAULT); return SOCKET_ERROR; }
    int x = 0;
    if (level == SOL_SOCKET && opt == 0x1008) x = 1;               // SO_TYPE: stream
    if (level == SOL_SOCKET && opt == 0x1006) x = (int)p->rcvtimeo;
    if (level == SOL_SOCKET && (opt == 0x1001 || opt == 0x1002)) x = 256 * 1024;   // buffer sizes
    pxw_memcpy(v, &x, 4);
    *len = 4;
    return 0;
}

EXPORT int ioctlsocket(SOCKET s, long cmd, DWORD* arg) {
    sock_t* p = sk(s);
    if (!p) return SOCKET_ERROR;
    if ((uint32_t)cmd == 0x8004667E) { p->nonblock = arg && *arg; return 0; }      // FIONBIO
    if ((uint32_t)cmd == 0x4004667F) {                                            // FIONREAD
        if (arg) { readable(p); *arg = p->blen; }
        return 0;
    }
    set_err(WSAEINVAL);
    return SOCKET_ERROR;
}
EXPORT int WSAIoctl(SOCKET s, DWORD code, void* in, DWORD inl, void* out, DWORD outl, DWORD* ret, void* ov, void* cr) {
    (void)s; (void)code; (void)in; (void)inl; (void)out; (void)outl; (void)ret; (void)ov; (void)cr;
    set_err(WSAEOPNOTSUPP);
    return SOCKET_ERROR;
}

EXPORT int getsockname(SOCKET s, sockaddr_in_t* a, int* len) {
    sock_t* p = sk(s);
    if (!p) return SOCKET_ERROR;
    if (!a || !len || *len < 16) { set_err(WSAEFAULT); return SOCKET_ERROR; }
    fill_addr(a, len, p->my_ip, p->my_port);
    return 0;
}
EXPORT int getpeername(SOCKET s, sockaddr_in_t* a, int* len) {
    sock_t* p = sk(s);
    if (!p) return SOCKET_ERROR;
    if (p->kind != 2) { set_err(WSAENOTCONN); return SOCKET_ERROR; }
    if (!a || !len || *len < 16) { set_err(WSAEFAULT); return SOCKET_ERROR; }
    fill_addr(a, len, p->peer_ip, p->peer_port);
    return 0;
}

// --- Waiting on several sockets ---
typedef struct { unsigned int fd_count; SOCKET fd_array[64]; } fd_set_t;
typedef struct { long tv_sec, tv_usec; } timeval_t;
EXPORT int __WSAFDIsSet(SOCKET s, fd_set_t* set) {
    if (!set) return 0;
    for (unsigned i = 0; i < set->fd_count && i < 64; i++) if (set->fd_array[i] == s) return 1;
    return 0;
}
static uint64_t now_ms(void) { return (uint64_t)q1(PX_CLOCK, 1) / 1000000; }

EXPORT int select(int nfds, fd_set_t* r, fd_set_t* w, fd_set_t* e, const timeval_t* tv) {
    (void)nfds;
    uint64_t end = tv ? now_ms() + (uint64_t)tv->tv_sec * 1000 + (uint64_t)tv->tv_usec / 1000 : ~0ULL;
    SOCKET rs[64], ws[64];
    unsigned nr = r ? (r->fd_count < 64 ? r->fd_count : 64) : 0, nw = w ? (w->fd_count < 64 ? w->fd_count : 64) : 0;
    for (unsigned i = 0; i < nr; i++) { rs[i] = r->fd_array[i]; if (!sk(rs[i])) return SOCKET_ERROR; }
    for (unsigned i = 0; i < nw; i++) { ws[i] = w->fd_array[i]; if (!sk(ws[i])) return SOCKET_ERROR; }
    for (;;) {
        unsigned kr = 0, kw = 0;
        for (unsigned i = 0; i < nr; i++) if (readable(sk(rs[i]))) r->fd_array[kr++] = rs[i];
        for (unsigned i = 0; i < nw; i++) {
            sock_t* p = sk(ws[i]);
            if (p->kind == 2) w->fd_array[kw++] = ws[i];     // the kernel queues what we send
        }
        if (kr || kw || now_ms() >= end) {
            if (r) r->fd_count = kr;
            if (w) w->fd_count = kw;
            if (e) e->fd_count = 0;
            return (int)(kr + kw);
        }
        q1(PX_SLEEP, 1);
    }
}

typedef struct { SOCKET fd; short events, revents; } pollfd_t;
#define POLLRDNORM 0x0100
#define POLLRDBAND 0x0200
#define POLLWRNORM 0x0010
#define POLLHUP 0x0002
#define POLLNVAL 0x0004
EXPORT int WSAPoll(pollfd_t* fds, DWORD n, int timeout) {
    uint64_t end = timeout < 0 ? ~0ULL : now_ms() + (uint64_t)timeout;
    for (;;) {
        int k = 0;
        for (DWORD i = 0; i < n; i++) {
            fds[i].revents = 0;
            sock_t* p = sk(fds[i].fd);
            if (!p) { fds[i].revents = POLLNVAL; k++; continue; }
            if ((fds[i].events & (POLLRDNORM | POLLRDBAND)) && readable(p))
                fds[i].revents |= p->closed && !p->blen ? POLLHUP | POLLRDNORM : POLLRDNORM;
            if ((fds[i].events & POLLWRNORM) && p->kind == 2) fds[i].revents |= POLLWRNORM;
            if (fds[i].revents) k++;
        }
        if (k || now_ms() >= end) { set_err(0); return k; }
        q1(PX_SLEEP, 1);
    }
}

// --- Byte order and addresses ---
EXPORT uint32_t htonl(uint32_t v) { return bs32(v); }
EXPORT uint16_t htons(uint16_t v) { return bs16(v); }
EXPORT uint32_t ntohl(uint32_t v) { return bs32(v); }
EXPORT uint16_t ntohs(uint16_t v) { return bs16(v); }

// "a.b.c.d" in network order; 0 and the end in *e
static int parse4(const char* s, uint32_t* out) {
    uint32_t v = 0;
    for (int part = 0; part < 4; part++) {
        if (*s < '0' || *s > '9') return 0;
        uint32_t x = 0; int digits = 0;
        while (*s >= '0' && *s <= '9') { x = x * 10 + (uint32_t)(*s++ - '0'); if (++digits > 3) return 0; }
        if (x > 255) return 0;
        v |= x << (part * 8);
        if (part < 3) { if (*s != '.') return 0; s++; }
    }
    if (*s) return 0;
    *out = v;
    return 1;
}
EXPORT uint32_t inet_addr(const char* s) { uint32_t v; return s && parse4(s, &v) ? v : 0xffffffffu; }
static char* put4(char* o, uint32_t a) {
    for (int i = 0; i < 4; i++) {
        unsigned x = (a >> (i * 8)) & 255;
        if (x >= 100) *o++ = (char)('0' + x / 100);
        if (x >= 10) *o++ = (char)('0' + x / 10 % 10);
        *o++ = (char)('0' + x % 10);
        if (i < 3) *o++ = '.';
    }
    *o = 0;
    return o;
}
static char ntoa_buf[16];
EXPORT char* inet_ntoa(uint32_t a) { put4(ntoa_buf, a); return ntoa_buf; }
EXPORT int inet_pton(int af, const char* s, void* dst) {
    if (af != 2) { set_err(WSAEAFNOSUPPORT); return -1; }
    uint32_t v;
    if (!parse4(s, &v)) return 0;
    pxw_memcpy(dst, &v, 4);
    return 1;
}
EXPORT const char* inet_ntop(int af, const void* src, char* dst, size_t n) {
    if (af != 2) { set_err(WSAEAFNOSUPPORT); return NULL; }
    if (n < 16) { set_err(WSAEINVAL); return NULL; }
    uint32_t v; pxw_memcpy(&v, src, 4);
    put4(dst, v);
    return dst;
}

static int same_ci(const char* a, const char* b) {
    while (*a && pxw_up(*a) == pxw_up(*b)) { a++; b++; }
    return *a == *b;
}
// Names: numbers, "localhost" and this machine's name (DNS comes later)
static int resolve(const char* name, uint32_t* ip) {
    if (!name) { *ip = 0; return 1; }
    if (parse4(name, ip)) return 1;
    if (same_ci(name, "localhost") || same_ci(name, "proxima")) { *ip = 0x0100007f; return 1; }
    return 0;
}

typedef struct addrinfo_s {
    int ai_flags, ai_family, ai_socktype, ai_protocol;
    size_t ai_addrlen;
    char* ai_canonname;
    sockaddr_in_t* ai_addr;
    struct addrinfo_s* ai_next;
} addrinfo_t;
static int port_of(const char* sv, uint16_t* port) {
    if (!sv) { *port = 0; return 1; }
    uint32_t v = 0;
    if (!*sv) return 0;
    for (const char* p = sv; *p; p++) { if (*p < '0' || *p > '9') return 0; v = v * 10 + (uint32_t)(*p - '0'); if (v > 65535) return 0; }
    *port = (uint16_t)v;
    return 1;
}
EXPORT int getaddrinfo(const char* node, const char* service, const addrinfo_t* hints, addrinfo_t** res) {
    if (!res) return WSAEINVAL;
    *res = NULL;
    if (hints && hints->ai_family != 0 && hints->ai_family != 2) { set_err(EAI_FAMILY); return EAI_FAMILY; }
    if (hints && hints->ai_socktype == 2) { set_err(WSAESOCKTNOSUPPORT); return WSAESOCKTNOSUPPORT; }
    uint32_t ip; uint16_t port;
    if (!resolve(node, &ip)) { set_err(EAI_NONAME); return EAI_NONAME; }
    if (!node && !(hints && (hints->ai_flags & 1))) ip = 0x0100007f;     // no AI_PASSIVE: loopback
    if (!port_of(service, &port)) { set_err(EAI_NONAME); return EAI_NONAME; }
    addrinfo_t* a = (addrinfo_t*)PxHeapAlloc(sizeof(addrinfo_t) + sizeof(sockaddr_in_t), 1);
    if (!a) return WSAENOBUFS;
    sockaddr_in_t* sa = (sockaddr_in_t*)(a + 1);
    sa->family = 2; sa->port = bs16(port); sa->addr = ip;
    a->ai_family = 2; a->ai_socktype = 1; a->ai_protocol = 6;
    a->ai_addrlen = sizeof *sa; a->ai_addr = sa;
    *res = a;
    return 0;
}
EXPORT void freeaddrinfo(addrinfo_t* a) {
    while (a) { addrinfo_t* n = a->ai_next; PxHeapFree(a); a = n; }
}
EXPORT int GetAddrInfoW(const WCHAR* node, const WCHAR* service, const void* hints, void** res) {
    char n[256], s[32];
    size_t i = 0;
    if (node) { for (; node[i] && i < 255; i++) n[i] = (char)node[i]; n[i] = 0; }
    if (service) { for (i = 0; service[i] && i < 31; i++) s[i] = (char)service[i]; s[i] = 0; }
    // (ADDRINFOW has the same layout; ai_canonname stays NULL)
    return getaddrinfo(node ? n : NULL, service ? s : NULL, (const addrinfo_t*)hints, (addrinfo_t**)res);
}
EXPORT void FreeAddrInfoW(void* a) { freeaddrinfo((addrinfo_t*)a); }
EXPORT int getnameinfo(const sockaddr_in_t* sa, int salen, char* host, DWORD hl, char* serv, DWORD sl, int flags) {
    (void)flags;
    if (!sa || salen < 16 || sa->family != 2) return EAI_FAMILY;
    if (host && hl) { char t[16]; put4(t, sa->addr); size_t k = pxw_strlen(t); if (k >= hl) return WSAEFAULT; pxw_memcpy(host, t, k + 1); }
    if (serv && sl) {
        char t[8]; int k = 0; unsigned p = bs16(sa->port); char d[6]; int nd = 0;
        do { d[nd++] = (char)('0' + p % 10); p /= 10; } while (p);
        while (nd) t[k++] = d[--nd];
        t[k] = 0;
        if ((DWORD)k >= sl) return WSAEFAULT;
        pxw_memcpy(serv, t, (size_t)k + 1);
    }
    return 0;
}

typedef struct { char* h_name; char** h_aliases; short h_addrtype, h_length; char** h_addr_list; } hostent_t;
static hostent_t he;
static uint32_t he_ip;
static char* he_list[2];
static char* he_alias[1];
static char he_name[64];
EXPORT hostent_t* gethostbyname(const char* name) {
    uint32_t ip;
    if (!name || !resolve(name, &ip)) { set_err(WSAHOST_NOT_FOUND); return NULL; }
    size_t k = pxw_strlen(name); if (k > 63) k = 63;
    pxw_memcpy(he_name, name, k); he_name[k] = 0;
    he_ip = ip; he_list[0] = (char*)&he_ip; he_list[1] = NULL; he_alias[0] = NULL;
    he.h_name = he_name; he.h_aliases = he_alias; he.h_addrtype = 2; he.h_length = 4; he.h_addr_list = he_list;
    return &he;
}
EXPORT int gethostname(char* name, int len) {
    if (!name || len < 8) { set_err(WSAEFAULT); return SOCKET_ERROR; }
    pxw_memcpy(name, "proxima", 8);
    return 0;
}

int __stdcall DllMain(void* h, DWORD reason, void* r) { (void)h; (void)reason; (void)r; return 1; }
