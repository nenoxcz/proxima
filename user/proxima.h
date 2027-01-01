// Tiny system call wrappers for Proxima OS user programs
#ifndef PROXIMA_USER_H
#define PROXIMA_USER_H

static inline long px_syscall1(long n, long a) {
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a) : "rcx", "r11", "memory");
    return ret;
}

static inline long px_syscall3(long n, long a, long b, long c) {
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory");
    return ret;
}

static inline void px_write(const char* s) { px_syscall1(1, (long)s); }
static inline void px_exit(void) { px_syscall1(2, 0); for (;;) {} }
static inline void px_sleep(long ms) { px_syscall1(6, ms); }
static inline long px_getcpu(void) { return px_syscall1(7, 0); }
static inline long px_uptime_ms(void) { return px_syscall1(8, 0); }
// Uptime in ms straight from the shared time page, with no system call
static inline long px_uptime_fast(void) {
    const volatile unsigned long* t = (const volatile unsigned long*)0x7FFF00000000UL;
    unsigned long mult = t[1];
    if (!mult) return px_uptime_ms();
    unsigned int lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    unsigned long d = (((unsigned long)hi << 32) | lo) - t[0];
    return (long)(((unsigned __int128)d * mult) >> 64);
}
static inline long px_getpid(void) { return px_syscall1(9, 0); }
static inline long px_open(const char* path) { return px_syscall1(3, (long)path); }
static inline long px_read(long fd, void* buf, long n) { return px_syscall3(4, fd, (long)buf, n); }
static inline long px_close(long fd) { return px_syscall1(5, fd); }
static inline void px_yield(void) { px_syscall1(10, 0); }
// Map an open file read-only into this program; returns its address or 0
static inline const unsigned char* px_map_file(long fd) { return (const unsigned char*)px_syscall1(11, fd); }
// Run up to 64 system calls in one trip; each entry gets its result in ret
typedef struct { unsigned long nr, a, b, c, ret; } px_batch_t;
static inline long px_batch(px_batch_t* e, long n) { return px_syscall3(12, (long)e, n, 0); }

// Call ring: post calls into a page of your own; they run on px_ring_enter,
// px_yield or px_sleep, and each result appears in its slot's ret once
// tail has passed it. Declare it 4096-aligned.
#define PX_RING_SLOTS 64
typedef struct {
    volatile unsigned int head, tail;
    unsigned long pad;
    px_batch_t slot[PX_RING_SLOTS];
} px_ring_t;
static inline long px_ring_setup(px_ring_t* r) { return px_syscall1(21, (long)r); }
static inline long px_ring_enter(void) { return px_syscall1(22, 0); }
// Post one call; its slot number, or -1 when the ring is full
static inline long px_ring_post(px_ring_t* r, long nr, long a, long b, long c) {
    unsigned int h = r->head;
    if (h - r->tail >= PX_RING_SLOTS) return -1;
    px_batch_t* e = &r->slot[h & (PX_RING_SLOTS - 1)];
    e->nr = nr; e->a = a; e->b = b; e->c = c;
    __atomic_store_n(&r->head, h + 1, __ATOMIC_RELEASE);
    return h & (PX_RING_SLOTS - 1);
}

// Files for writing: nothing reaches the disk until px_close (or exit)
static inline long px_create(const char* path, long append) { return px_syscall3(13, (long)path, append, 0); }
static inline long px_fwrite(long fd, const void* buf, long n) { return px_syscall3(14, fd, (long)buf, n); }
static inline long px_unlink(const char* path) { return px_syscall1(15, (long)path); }

// Permissions: who am I, and give abilities up for good
#define PX_CAP_READ  0x01
#define PX_CAP_WRITE 0x02
#define PX_CAP_SPAWN 0x04
#define PX_CAP_NET   0x08
#define PX_CAP_KILL  0x10
#define PX_CAP_ADMIN 0x20
#define PX_EPERM     (-13)
static inline long px_whoami(void) { return px_syscall1(16, 0); }   // uid | caps << 32
static inline long px_dropcap(long caps) { return px_syscall1(17, caps); }

// Network (addresses in host order: 10.0.2.2 is 0x0A000202)
static inline long px_ping(unsigned long ip, long timeout_ms) { return px_syscall3(20, (long)ip, timeout_ms, 0); }
static inline long px_udp_send(unsigned long ip, unsigned dport, unsigned sport, const void* buf, long n) {
    return px_syscall3(18, (long)(ip | ((unsigned long)dport << 32) | ((unsigned long)sport << 48)), (long)buf, n);
}
// One datagram for port, or a negative number after timeout_ms; *from gets
// the sender (ip | port << 32)
static inline long px_udp_recv(unsigned port, void* buf, long max, long timeout_ms, unsigned long* from) {
    long ret;
    register long r8 __asm__("r8");
    __asm__ volatile("syscall" : "=a"(ret), "=r"(r8)
                     : "a"(19L), "D"((long)port), "S"((long)buf), "d"(max | (timeout_ms << 32))
                     : "rcx", "r11", "memory");
    if (from) *from = (unsigned long)r8;
    return ret;
}

// TCP: handles from connect/listen/accept; errors are negative
// (-110 timed out, -111 refused, -104 reset)
static inline long px_tcp_connect(unsigned long ip, unsigned port, long timeout_ms) {
    return px_syscall3(23, (long)(ip | ((unsigned long)port << 32)), timeout_ms, 0);
}
static inline long px_tcp_listen(unsigned port) { return px_syscall3(24, port, 0, 0); }
// A connection that came to the listener; *from gets the peer (ip | port << 32)
static inline long px_tcp_accept(long lh, long timeout_ms, unsigned long* from) {
    long ret;
    register long r8 __asm__("r8");
    __asm__ volatile("syscall" : "=a"(ret), "=r"(r8)
                     : "a"(25L), "D"(lh), "S"(timeout_ms), "d"(0L)
                     : "rcx", "r11", "memory");
    if (from && ret >= 0) *from = (unsigned long)r8;
    return ret;
}
// Queues all of buf, waiting for room: the bytes queued
static inline long px_tcp_send(long h, const void* buf, long n) { return px_syscall3(26, h, (long)buf, n); }
// Up to max bytes; 0 once the other side closed and all was read
static inline long px_tcp_recv(long h, void* buf, long max, long timeout_ms) {
    return px_syscall3(27, h, (long)buf, max | (timeout_ms << 32));
}
static inline long px_tcp_close(long h) { return px_syscall3(28, h, 0, 0); }

// Append a number to buf at *pos
static inline void px_putnum(char* buf, int* pos, unsigned long v) {
    char tmp[24];
    int i = 0;
    if (v == 0) tmp[i++] = '0';
    while (v > 0) { tmp[i++] = (char)('0' + v % 10); v /= 10; }
    while (i > 0) buf[(*pos)++] = tmp[--i];
}

static inline void px_putstr(char* buf, int* pos, const char* s) {
    while (*s) buf[(*pos)++] = *s++;
}


// Memory: a block of zeroed bytes (whole pages), never given back before exit.
// Returns 0 when there is not enough.
static inline void* px_mem_map(unsigned long bytes) {
    long a = px_syscall1(29, (long)bytes);
    return a < 0 ? (void*)0 : (void*)a;
}
static inline long px_ncpu(void) { return px_syscall1(34, 0); }

// Memory with addresses and rights you choose (what mmap/munmap/mprotect
// need). prot: PX_VM_WRITE, PX_VM_FIXED (addr must then be page-aligned and
// inside the program's memory window; whatever was there goes).
#define PX_VM_WRITE 0x1
#define PX_VM_FIXED 0x2
#define PX_VM_SMALL 0x4
#define PX_VM_EXEC  0x8   /* runnable code; refused together with PX_VM_WRITE (W^X) */
static inline long px_vm_map(unsigned long addr, unsigned long len, int prot) {
    return px_syscall3(36, (long)addr, (long)len, prot);
}
static inline long px_vm_unmap(void* addr, unsigned long len) { return px_syscall3(37, (long)addr, (long)len, 0); }
static inline long px_vm_protect(void* addr, unsigned long len, int prot) {
    return px_syscall3(38, (long)addr, (long)len, prot);
}
// Thread pointer (FS base) of the calling thread
static inline long px_set_fs(const void* p) { return px_syscall1(35, (long)p); }
// The usual x86-64 rule: the first word at the thread pointer points to
// itself, so %fs:0 gives the thread pointer back without a system call
static inline void* px_get_fs(void) {
    void* p;
    __asm__ volatile("mov %%fs:0, %0" : "=r"(p));
    return p;
}
// whence: 0 from start, 1 from here, 2 from end. Returns the new offset.
static inline long px_seek(long fd, long off, int whence) { return px_syscall3(39, fd, off, whence); }
// 0: real time, 1: time since boot. Nanoseconds.
static inline long px_clock(int id) { return px_syscall1(40, id); }
typedef struct { unsigned long size; unsigned int kind, attr; } px_stat_t;
static inline long px_fstat(long fd, px_stat_t* st) { return px_syscall3(41, fd, (long)st, 0); }
static inline long px_console_write(const void* buf, unsigned long len) {
    return px_syscall3(42, (long)buf, (long)len, 0);
}

// Futex: sleep while *addr == expected (timeout_ms 0: no limit); wake up to n
static inline long px_futex_wait(volatile int* addr, int expected, long timeout_ms) {
    return px_syscall3(32, (long)addr, (long)(unsigned)expected, timeout_ms);
}
static inline long px_futex_wake(volatile int* addr, long n) { return px_syscall3(33, (long)addr, n, 0); }

// Threads. A thread shares this program's memory and files; when the first
// thread exits, the whole program ends. px_thread_t must stay alive until
// px_thread_join returns.
typedef struct px_thread { volatile int done; void (*fn)(void*); void* arg; } px_thread_t;
__attribute__((noreturn)) static void px__thread_entry(px_thread_t* t) {
    t->fn(t->arg);
    __atomic_store_n(&t->done, 1, __ATOMIC_RELEASE);
    px_futex_wake(&t->done, 1);
    px_syscall1(31, 0);
    for (;;) {}
}
// 0 on success, negative on error
static inline long px_thread_start(px_thread_t* t, void (*fn)(void*), void* arg, unsigned long stack_bytes) {
    t->done = 0; t->fn = fn; t->arg = arg;
    unsigned char* st = (unsigned char*)px_mem_map(stack_bytes);
    if (!st) return -12;
    long id = px_syscall3(30, (long)px__thread_entry, (long)(st + stack_bytes), (long)t);
    return id < 0 ? id : 0;
}
static inline void px_thread_join(px_thread_t* t) {
    while (!__atomic_load_n(&t->done, __ATOMIC_ACQUIRE)) px_futex_wait(&t->done, 0, 0);
}


// Key Hop (stage 42): handles. A handle names a kernel object (a folder,
// a process, one end of a channel) with the rights its holder has on it.
// Values mean nothing in another process; closed or revoked handles never
// come back. Errors are negative.
static inline long px_hcall(long n, long a, long b, long c, long d) {
    long ret;
    register long r10 __asm__("r10") = d;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10) : "rcx", "r11", "memory");
    return ret;
}
#define PX_H_READ     0x001
#define PX_H_WRITE    0x002
#define PX_H_EXEC     0x004
#define PX_H_TRANSFER 0x008
#define PX_H_DUP      0x010
#define PX_H_REVOKE   0x020
#define PX_H_WAIT     0x040
#define PX_H_KILL     0x080
#define PX_KO_DIR  1
#define PX_KO_PROC 2
#define PX_KO_CHAN 3
#define PX_HAT_OPEN   1
#define PX_HAT_CREATE 2
#define PX_HAT_STAT   3
#define PX_HAT_UNLINK 4
#define PX_HAT_MKDIR  5
#define PX_HAT_RMDIR  6
#define PX_SPAWN_JAIL 0x1
typedef struct { unsigned kind, rights; unsigned long ms_left; } px_hinfo_t;
typedef struct { unsigned flags, caps; int jail; unsigned nh; int handles[8]; unsigned rights[8]; } px_spawn_t;
#define PX_SPAWN_ARGS 0x2   /* stage 72: px_spawn_args_t, a Windows program's command line */
typedef struct { px_spawn_t o; unsigned long args; } px_spawn_args_t;
typedef struct { unsigned long buf; unsigned len, nh; unsigned long handles; } px_msg_t;
static inline long px_h_dir(const char* path, long rights) { return px_hcall(64, (long)path, rights, 0, 0); }
static inline long px_h_restrict(long h, long rights, long ttl_ms) { return px_hcall(65, h, rights, ttl_ms, 0); }
static inline long px_h_close(long h) { return px_hcall(66, h, 0, 0, 0); }
static inline long px_h_info(long h, px_hinfo_t* out) { return px_hcall(67, h, (long)out, 0, 0); }
static inline long px_h_revoke(long h) { return px_hcall(68, h, 0, 0, 0); }
static inline long px_h_at(long dir, const char* rel, long op, long arg, void* extra) {
    return px_hcall(69, dir, (long)rel, op | (arg << 8), (long)extra);
}
static inline long px_h_spawn(const char* path, const px_spawn_t* o) { return px_hcall(70, (long)path, (long)o, 0, 0); }
static inline long px_h_start(long i) { return px_hcall(71, i, 0, 0, 0); }
static inline long px_h_wait(long proc, long timeout_ms) { return px_hcall(72, proc, timeout_ms, 0, 0); }
static inline long px_h_kill(long proc) { return px_hcall(73, proc, 0, 0, 0); }
static inline long px_chan_create(int ends[2]) { return px_hcall(74, (long)ends, 0, 0, 0); }
static inline long px_chan_send(long h, const px_msg_t* m) { return px_hcall(75, h, (long)m, 0, 0); }
static inline long px_chan_recv(long h, px_msg_t* m, long timeout_ms) { return px_hcall(76, h, (long)m, timeout_ms, 0); }

// Pass Hop (stage 47): files and TCP connections as handles.
// A file handle names one file (a picker hands over one file, not a
// folder); px_h_fopen opens it as an fd, as often as the rights allow. An
// open fd or a TCP socket can also leave this process inside a handle
// (px_h_fdmove, px_h_tcpmove: the fd or socket is gone here) and be taken,
// once, by whoever holds the handle (px_h_fdtake, px_h_tcptake). Revoking
// such a handle, or dropping it untaken, closes the file or connection
// (bytes written to a file nobody took are not saved).
#define PX_KO_FILE 4
#define PX_KO_FD   5
#define PX_KO_TCP  6
#define PX_HF_READ    0
#define PX_HF_REPLACE 1
#define PX_HF_APPEND  2
static inline long px_h_file(long dir, const char* path, long rights) { return px_hcall(80, dir, (long)path, rights, 0); }
static inline long px_h_fopen(long h, long mode) { return px_hcall(81, h, mode, 0, 0); }
static inline long px_h_fdmove(long fd, long rights) { return px_hcall(82, fd, rights, 0, 0); }
static inline long px_h_fdtake(long h) { return px_hcall(83, h, 0, 0, 0); }
static inline long px_h_tcpmove(long sock, long rights) { return px_hcall(84, sock, rights, 0, 0); }
static inline long px_h_tcptake(long h) { return px_hcall(85, h, 0, 0, 0); }

// Dev Hop (stage 49): abilities and devices as handles. px_h_cap makes a
// handle that lends some of this program's abilities (files, network);
// whoever holds it (read right) may use them until it is closed, revoked or
// expires, within its own entitlements, and never one it gave up. Programs
// reach the keys, the pointer and the screen only through device handles,
// which the console hands out (`run +keys +mouse +screen prog`); the keys and
// pointer follow the input focus, which F12 takes back for the console.
#define PX_KO_CAP 7
#define PX_KO_DEV 8
#define PX_CAP_LENDABLE 0x1F         /* files read, write, network; stage 51: start, stop */
#define PX_DEV_KEYS    1
#define PX_DEV_POINTER 2
#define PX_DEV_SCREEN  3
#define PX_DEV_CAMERA  4
#define PX_DEV_MIC     5
#define PX_DIO_INFO    1
#define PX_DIO_READ    2
#define PX_DIO_CAPTURE 3
#define PX_DIO_RELEASE 4
#define PX_EBADF   (-9)
#define PX_EBUSY   (-16)
#define PX_ENODEV  (-19)
#define PX_ETIMEDOUT (-110)
typedef struct { unsigned op, kind; int x, y, w, h; unsigned long buf; unsigned len, timeout_ms; } px_devio_t;
typedef struct { short dx, dy; unsigned short buttons, pad; } px_ptr_ev_t;
static inline long px_h_cap(long caps, long rights) { return px_hcall(86, caps, rights, 0, 0); }
static inline long px_h_dev(long kind, long rights) { return px_hcall(87, kind, rights, 0, 0); }
static inline long px_h_devio(long h, px_devio_t* d) { return px_hcall(88, h, (long)d, 0, 0); }
// Stage 51: a handle (wait, stop) to a program already running, by its
// number; needs the stop ability (CAP_KILL), its own or lent
static inline long px_h_proc(long pid, long rights) { return px_hcall(89, pid, rights, 0, 0); }

// Ask Hop (stage 55): ask the person at the console. PX_ASK_NET: the network
// (an app entitled to it starts without it; its first network call also
// asks); PX_ASK_DIR: a folder outside its own (path, PX_H_READ and/or
// PX_H_WRITE): a folder handle on a yes; PX_ASK_DEV: a device it is entitled
// to (PX_DEV_KEYS, _POINTER, _SCREEN): a device handle on a yes. A no is
// PX_EPERM; a kept "always" or "never" answers at once.
#define PX_ASK_NET 1
#define PX_ASK_DIR 2
#define PX_ASK_DEV 3
static inline long px_ask(long kind, const char* path, long arg) { return px_hcall(90, kind, (long)path, arg, 0); }

#endif
