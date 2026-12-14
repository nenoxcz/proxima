// vmtest.c - checks the kernel calls a C library needs:
// memory at chosen addresses, give-back (unmap) and read-only (protect),
// including the middle of a 2 MB page; a thread pointer per thread;
// seek and file info; clocks; console writes of any length.
// The last step reads memory another thread already gave back, on another
// core, so the kernel must end the program there (a stale TLB would let
// the read through and print "VMTEST stale").
#include "proxima.h"

static int fails;
static void check(const char* what, int ok) {
    char s[120];
    int n = 0;
    px_putstr(s, &n, ok ? "VMTEST ok " : "VMTEST FAIL ");
    px_putstr(s, &n, what);
    s[n++] = '\n';
    s[n] = 0;
    px_write(s);
    if (!ok) fails++;
}
static void num(const char* a, unsigned long v) {
    char s[120];
    int n = 0;
    px_putstr(s, &n, a);
    px_putnum(s, &n, v);
    s[n++] = '\n';
    s[n] = 0;
    px_write(s);
}

// --- thread pointers ---
typedef struct tcb { struct tcb* self; long id; } tcb_t;
static tcb_t tcbs[3];
static volatile int tls_bad;
static void tls_thread(void* arg) {
    tcb_t* t = (tcb_t*)arg;
    px_set_fs(t);
    for (int i = 0; i < 20000; i++) {
        tcb_t* me = (tcb_t*)px_get_fs();
        if (me != t || me->id != t->id) tls_bad++;
        if ((i & 1023) == 0) px_yield();
    }
}

// --- unmap seen by another core ---
static volatile int step;
static volatile unsigned long* shared_page;
static void reader(void* arg) {
    (void)arg;
    unsigned long sum = 0;
    while (step == 0) sum += shared_page[0];  // keep the page in this core's TLB
    step = 2;
    while (step != 3) {}
    unsigned long v = shared_page[0];          // gone: this must fault
    num("VMTEST stale read ", v + (sum & 0));
}

void _start(void) {
    // 1. Memory at a chosen address
    unsigned long want = 0x200000000UL;
    long a = px_vm_map(want, 3 * 4096, PX_VM_WRITE | PX_VM_FIXED);
    check("map at a chosen address", a == (long)want);
    unsigned long* p = (unsigned long*)want;
    p[0] = 1; p[512] = 2; p[1024] = 3;
    check("chosen memory keeps data", p[0] + p[512] + p[1024] == 6);
    long b = px_vm_map(want + 4096, 4096, PX_VM_WRITE | PX_VM_FIXED);
    check("fixed map replaces the middle page", b == (long)(want + 4096) && p[512] == 0 && p[0] == 1);
    check("unmap 3 pages", px_vm_unmap(p, 3 * 4096) == 0);
    check("map outside the window refused", px_vm_map(0x1000, 4096, PX_VM_FIXED) < 0);

    // 2. Protect: read-only memory still reads, writable again writes
    unsigned char* q = (unsigned char*)px_vm_map(0, 8192, PX_VM_WRITE);
    q[0] = 7; q[4096] = 9;
    check("protect read-only", px_vm_protect(q, 4096, 0) == 0);
    check("read-only page reads", q[0] == 7);
    check("protect writable", px_vm_protect(q, 4096, PX_VM_WRITE) == 0);
    q[0] = 8;
    check("writable again", q[0] == 8 && q[4096] == 9);
    // A read-only page refuses system calls that write into it
    check("protect read-only again", px_vm_protect(q + 4096, 4096, 0) == 0);
    long rfd = px_open("HELLO.ELF");
    check("read into read-only refused", rfd >= 0 && px_read(rfd, q + 4096, 16) < 0 && q[4096] == 9);
    px_close(rfd);
    px_vm_unmap(q, 8192);

    // 3. Give back the middle of a 2 MB page: the rest stays
    unsigned char* h = (unsigned char*)px_vm_map(0, 2UL << 20, PX_VM_WRITE);
    check("2 MB block 2 MB aligned", h && ((unsigned long)h & 0x1FFFFF) == 0);
    for (unsigned long o = 0; o < (2UL << 20); o += 4096) h[o] = (unsigned char)(o >> 12);
    check("unmap 64 KB from the middle", px_vm_unmap(h + (1UL << 20), 65536) == 0);
    int kept = 1;
    for (unsigned long o = 0; o < (2UL << 20); o += 4096) {
        if (o >= (1UL << 20) && o < (1UL << 20) + 65536) continue;
        if (h[o] != (unsigned char)(o >> 12)) kept = 0;
    }
    check("rest of the 2 MB page kept", kept);
    long back = px_vm_map((unsigned long)h + (1UL << 20), 65536, PX_VM_WRITE | PX_VM_FIXED);
    check("hole mapped again and zeroed", back == (long)(h + (1UL << 20)) && h[(1UL << 20) + 4096] == 0);
    check("unmap the 2 MB block", px_vm_unmap(h, 2UL << 20) == 0);

    // 4. Map and unmap many times: memory must come back
    int churn = 1;
    for (int i = 0; i < 300; i++) {
        unsigned char* m = (unsigned char*)px_vm_map(0, (i & 1) ? (2UL << 20) : 40960, PX_VM_WRITE);
        if (!m || (long)m < 0) { churn = 0; break; }
        if (m[4096] != 0) churn = 0;
        m[4096] = 1;
        px_vm_unmap(m, (i & 1) ? (2UL << 20) : 40960);
    }
    check("300 map/unmap rounds", churn);

    // 5. Thread pointers: each thread sees its own
    tcbs[0].self = &tcbs[0]; tcbs[0].id = 100;
    px_set_fs(&tcbs[0]);
    px_thread_t th[2];
    for (int i = 1; i < 3; i++) {
        tcbs[i].self = &tcbs[i]; tcbs[i].id = 100 + i;
        px_thread_start(&th[i - 1], tls_thread, &tcbs[i], 65536);
    }
    tls_thread(&tcbs[0]);
    px_thread_join(&th[0]);
    px_thread_join(&th[1]);
    check("thread pointer per thread", tls_bad == 0 && px_get_fs() == &tcbs[0]);
    check("thread pointer above user memory refused", px_set_fs((void*)0xFFFF800000000000UL) < 0);

    // 6. Files: size, seek
    long fd = px_open("HELLO.ELF");
    px_stat_t st;
    check("file info", fd >= 0 && px_fstat(fd, &st) == 0 && st.size > 1000);
    unsigned char hdr[4], again[4];
    px_read(fd, hdr, 4);
    check("seek to end", px_seek(fd, 0, 2) == (long)st.size);
    check("seek back to start", px_seek(fd, 0, 0) == 0);
    px_read(fd, again, 4);
    check("same bytes after seek", hdr[0] == again[0] && hdr[1] == again[1] && hdr[0] == 0x7F && hdr[1] == 'E');
    check("seek before start refused", px_seek(fd, -10, 0) < 0);
    check("seek on a closed file refused", px_seek(15, 0, 0) < 0);
    px_close(fd);

    // 7. Clocks
    long m0 = px_clock(1);
    px_sleep(20);
    long m1 = px_clock(1);
    num("VMTEST slept ns ", (unsigned long)(m1 - m0));
    check("time since boot moves about 20 ms", m1 - m0 >= 15000000 && m1 - m0 < 2000000000);
    long rt = px_clock(0);
    num("VMTEST real time s ", (unsigned long)rt / 1000000000UL);
    check("real time after 2020", rt / 1000000000L > 1577836800L);

    // 8. Console write: any length, no NUL needed
    static char big[600];
    for (int i = 0; i < 599; i++) big[i] = (i % 60 == 59) ? '\n' : (char)('a' + i % 26);
    big[599] = '\n';
    check("console write 600 bytes", px_console_write(big, 600) == 600);
    check("console write bad pointer refused", px_console_write((void*)0x10, 5) < 0);

    num("VMTEST failures ", (unsigned long)fails);

    // 9. Give back memory another core is using: the read after must fault
    shared_page = (volatile unsigned long*)px_vm_map(0, 4096, PX_VM_WRITE);
    shared_page[0] = 42;
    px_thread_t rt_th;
    px_thread_start(&rt_th, reader, 0, 65536);
    for (volatile int i = 0; i < 2000000; i++) {}
    step = 1;
    while (step != 2) {}
    px_vm_unmap((void*)shared_page, 4096);
    px_write("VMTEST unmapped, reader should fault next\n");
    step = 3;
    px_thread_join(&rt_th);
    px_write("VMTEST stale: reader finished without a fault\n");
    px_exit();
}
