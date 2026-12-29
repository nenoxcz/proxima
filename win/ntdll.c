// Stage 66 (Win Hop): Proxima's ntdll.dll. The kernel maps the program and
// the libraries and binds their imports (kernel/sched/pe.c); the first
// thread starts here (PxStart) with the boot block. ntdll then sets up the
// process (heap, process parameters, TLS), starts the libraries (DllMain),
// runs the program's TLS callbacks and calls its entry point.
//
// It also keeps the process heap (Rtl*Heap, used by kernel32 and msvcrt)
// and the stub that names an import no library exports.
#define PXW_NTDLL
#include "pxw.h"

// --- Output ------------------------------------------------------------------

EXPORT void PxSay(const char* s) { q2(PX_CONSOLE_WRITE, (int64_t)s, (int64_t)pxw_strlen(s)); }

EXPORT __attribute__((noreturn)) void PxExit(uint32_t code) {
    q2(SYS_WIN, PXWIN_EXIT, code);
    for (;;) q1(PX_EXIT, code);
}

static void say_hex(uint64_t v) {
    char b[19];
    b[0] = '0'; b[1] = 'x';
    for (int i = 0; i < 16; i++) b[2 + i] = "0123456789abcdef"[(v >> (60 - 4 * i)) & 15];
    b[18] = 0;
    PxSay(b);
}

// A program called an import that no library exports (pe.c bound it to a stub)
__attribute__((used)) void PxMissingReport(const char* what) {
    PxSay("\nThis Windows program called ");
    PxSay(what);
    PxSay(", which Proxima does not have yet.\n");
    PxExit(0xC0000139);                    // STATUS_ENTRYPOINT_NOT_FOUND
}
// The stub jumps here with the name in RAX (and the caller's arguments untouched)
EXPORT __attribute__((naked)) void PxMissingImport(void) {
    __asm__ volatile("movq %rax, %rcx\n\tsubq $40, %rsp\n\tcall PxMissingReport\n\tud2\n\t");
}

// --- Lock -----------------------------------------------------------------------

typedef struct { volatile int v; } spin_t;
static void lock(spin_t* l) {
    for (int n = 0; __atomic_exchange_n(&l->v, 1, __ATOMIC_ACQUIRE); n++) {
        while (__atomic_load_n(&l->v, __ATOMIC_RELAXED)) {
            __builtin_ia32_pause();
            if (++n > 200) { q0(PX_YIELD); n = 0; }
        }
    }
}
static void unlock(spin_t* l) { __atomic_store_n(&l->v, 0, __ATOMIC_RELEASE); }

// --- Heap ---------------------------------------------------------------------------
// Blocks up to 4 KB come from size classes of 16 bytes (free lists, carved
// from 1 MB regions); larger ones are mapped on their own. Each block has a
// 16-byte header: its usable size and a mark.

#define H_MARK  0x50584850u          // "PHXP"
#define H_BIG   0x50584842u          // "BHXP": mapped on its own
#define H_SMALL_MAX 4096
#define H_REGION (1u << 20)

typedef struct hdr { uint64_t size; uint32_t mark; uint32_t cls; } hdr_t;
typedef struct fnode { struct fnode* next; } fnode_t;

static spin_t heap_lock;
static fnode_t* free_list[H_SMALL_MAX / 16 + 1];
static uint8_t* region_at;
static uint8_t* region_end;

static void* vmap(size_t n) {
    int64_t r = q3(PX_VM_MAP, 0, (int64_t)n, PXV_WRITE);
    return r < 0 ? NULL : (void*)r;
}

EXPORT void* PxHeapAlloc(size_t n, int zero) {
    if (n == 0) n = 1;
    if (n > H_SMALL_MAX) {
        if (n > ((uint64_t)1 << 40)) return NULL;
        size_t total = (n + sizeof(hdr_t) + 4095) & ~(size_t)4095;
        hdr_t* h = (hdr_t*)vmap(total);
        if (!h) return NULL;
        h->size = total - sizeof(hdr_t);
        h->mark = H_BIG;
        h->cls = 0;
        return h + 1;                      // (fresh pages are zero)
    }
    uint32_t cls = (uint32_t)((n + 15) / 16);
    size_t sz = (size_t)cls * 16;
    lock(&heap_lock);
    fnode_t* f = free_list[cls];
    hdr_t* h;
    if (f) {
        free_list[cls] = f->next;
        h = (hdr_t*)f - 1;
        unlock(&heap_lock);
        if (zero) pxw_memset(h + 1, 0, sz);
    } else {
        if ((size_t)(region_end - region_at) < sz + sizeof(hdr_t)) {
            uint8_t* r = (uint8_t*)vmap(H_REGION);
            if (!r) { unlock(&heap_lock); return NULL; }
            region_at = r;
            region_end = r + H_REGION;
        }
        h = (hdr_t*)region_at;
        region_at += sz + sizeof(hdr_t);
        unlock(&heap_lock);
    }
    h->size = sz;
    h->mark = H_MARK;
    h->cls = cls;
    return h + 1;
}

EXPORT void PxHeapFree(void* p) {
    if (!p) return;
    hdr_t* h = (hdr_t*)p - 1;
    if (h->mark == H_BIG) {
        q2(PX_VM_UNMAP, (int64_t)h, (int64_t)(h->size + sizeof(hdr_t)));
        return;
    }
    if (h->mark != H_MARK || h->cls > H_SMALL_MAX / 16) {
        PxSay("\n[ntdll] heap: freeing a block that isn't one (");
        say_hex((uint64_t)p);
        PxSay(")\n");
        PxExit(0xC0000374);                // STATUS_HEAP_CORRUPTION
    }
    fnode_t* f = (fnode_t*)p;
    lock(&heap_lock);
    f->next = free_list[h->cls];
    free_list[h->cls] = f;
    unlock(&heap_lock);
}

EXPORT size_t PxHeapSize(const void* p) {
    if (!p) return 0;
    const hdr_t* h = (const hdr_t*)p - 1;
    return h->size;
}

EXPORT void* PxHeapReAlloc(void* p, size_t n) {
    if (!p) return PxHeapAlloc(n, 0);
    size_t have = PxHeapSize(p);
    if (n <= have) return p;
    void* q = PxHeapAlloc(n, 0);
    if (!q) return NULL;
    pxw_memcpy(q, p, have);
    PxHeapFree(p);
    return q;
}

// Windows names for it (programs call these straight, at times)
EXPORT void* RtlAllocateHeap(void* heap, uint32_t flags, size_t n) { (void)heap; return PxHeapAlloc(n, (flags & 8) != 0); }
EXPORT BOOL RtlFreeHeap(void* heap, uint32_t flags, void* p) { (void)heap; (void)flags; PxHeapFree(p); return TRUE; }
EXPORT size_t RtlSizeHeap(void* heap, uint32_t flags, const void* p) { (void)heap; (void)flags; return PxHeapSize(p); }

// --- Modules ------------------------------------------------------------------------
// The kernel's list at start (the boot block), then libraries loaded while the
// program runs (stage 67: LoadLibrary). Readers see a prefix of mods[] that
// never changes under them; loading holds ldr (a lock the same thread may
// take again: a DllMain may load another library).

#define MAX_MODS 128
#define TLS_MAX  128
static pxwin_mod_t mods[MAX_MODS];
static int tls_of[MAX_MODS];             // its TLS index, -1: none
static uint8_t no_thread_calls[MAX_MODS];
static volatile uint32_t nmods;
static uint32_t tls_next;

static spin_t ldr_spin;
static volatile uint64_t ldr_owner;      // the TEB holding it
static int ldr_depth;
static void ldr_lock(void) {
    uint64_t me = (uint64_t)pxw_teb();
    if (__atomic_load_n(&ldr_owner, __ATOMIC_ACQUIRE) == me) { ldr_depth++; return; }
    lock(&ldr_spin);
    __atomic_store_n(&ldr_owner, me, __ATOMIC_RELEASE);
    ldr_depth = 1;
}
static void ldr_unlock(void) {
    if (--ldr_depth) return;
    __atomic_store_n(&ldr_owner, 0, __ATOMIC_RELEASE);
    unlock(&ldr_spin);
}

static int same_dll(const char* a, const char* b) {
    int i = 0;
    for (; a[i] && b[i]; i++) if (pxw_up(a[i]) != pxw_up(b[i])) return 0;
    const char* rest = a[i] ? a + i : b + i;
    if (!*rest) return 1;
    return rest[0] == '.' && pxw_up(rest[1]) == 'D' && pxw_up(rest[2]) == 'L' && pxw_up(rest[3]) == 'L' && !rest[4];
}

EXPORT const pxwin_mod_t* PxModule(const char* name) {
    uint32_t n = __atomic_load_n(&nmods, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < n; i++) {
        if (!name ? mods[i].is_exe : same_dll(mods[i].name, name)) return &mods[i];
    }
    return NULL;
}
// The module an address is in
EXPORT const pxwin_mod_t* PxModuleOf(uint64_t a) {
    uint32_t n = __atomic_load_n(&nmods, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < n; i++)
        if (a >= mods[i].base && a < mods[i].base + mods[i].size) return &mods[i];
    return NULL;
}
// DisableThreadLibraryCalls
EXPORT void PxNoThreadCalls(uint64_t base) {
    uint32_t n = __atomic_load_n(&nmods, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < n; i++) if (mods[i].base == base) no_thread_calls[i] = 1;
}

static uint32_t rd32(const uint8_t* p) { uint32_t v; pxw_memcpy(&v, p, 4); return v; }
static uint16_t rd16(const uint8_t* p) { uint16_t v; pxw_memcpy(&v, p, 2); return v; }

EXPORT void* PxExport(uint64_t base, const char* name, uint32_t ordinal) {
    const uint8_t* img = (const uint8_t*)base;
    uint32_t nt = rd32(img + 0x3C);
    const uint8_t* oh = img + nt + 24;
    uint32_t rva = rd32(oh + 112), sz = rd32(oh + 116);
    if (!rva) return NULL;
    const uint8_t* d = img + rva;
    uint32_t obase = rd32(d + 16), nfun = rd32(d + 20), nname = rd32(d + 24);
    const uint8_t* afun = img + rd32(d + 28);
    const uint8_t* aname = img + rd32(d + 32);
    const uint8_t* aord = img + rd32(d + 36);
    uint32_t idx = 0xFFFFFFFFu;
    if (name) {
        uint32_t lo = 0, hi = nname;                     // names are sorted
        while (lo < hi) {
            uint32_t mid = (lo + hi) / 2;
            const uint8_t* s = img + rd32(aname + mid * 4);
            int k = 0;
            while (s[k] && s[k] == (uint8_t)name[k]) k++;
            if (s[k] == (uint8_t)name[k]) { idx = rd16(aord + mid * 2); break; }
            if (s[k] < (uint8_t)name[k]) lo = mid + 1; else hi = mid;
        }
    } else if (ordinal >= obase) idx = ordinal - obase;
    if (idx >= nfun) return NULL;
    uint32_t f = rd32(afun + idx * 4);
    if (!f) return NULL;
    if (f >= rva && f < rva + sz) {                  // forwarder "DLL.Name"
        const char* fw = (const char*)img + f;
        char dll[48];
        int i = 0;
        while (fw[i] && fw[i] != '.' && i < 47) { dll[i] = fw[i]; i++; }
        dll[i] = 0;
        const pxwin_mod_t* m = PxModule(dll);
        return m && fw[i] == '.' ? PxExport(m->base, fw + i + 1, 0) : NULL;
    }
    return (void*)(base + f);
}

// --- TLS --------------------------------------------------------------------------
// Each module with a TLS directory gets an index; every thread gets a copy of
// its template, reached through TEB->ThreadLocalStoragePointer[index]. A
// library loaded later gets the next index, and a block in every live thread.

typedef struct {
    uint64_t start, end, index_at, callbacks;
    uint32_t zero_fill, flags;
} tls_dir_t;

typedef void (*tls_cb_t)(void* base, DWORD reason, void* reserved);

static spin_t thr_lock;
static uint8_t* threads[1024];           // TEBs of the live threads

static void* tls_block(const tls_dir_t* t) {
    size_t data = t->end > t->start ? (size_t)(t->end - t->start) : 0;
    uint8_t* blk = (uint8_t*)PxHeapAlloc(data + t->zero_fill + 16, 1);
    if (blk && data) pxw_memcpy(blk, (const void*)t->start, data);
    return blk;
}

static void tls_blocks(uint8_t* teb) {
    void** slots = (void**)PxHeapAlloc(sizeof(void*) * TLS_MAX, 1);
    if (!slots) return;
    uint32_t n = __atomic_load_n(&nmods, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < n; i++)
        if (tls_of[i] >= 0) slots[tls_of[i]] = tls_block((const tls_dir_t*)mods[i].tls_dir);
    *(void***)(teb + TEB_TLS_PTR) = slots;
}

static void thread_add(uint8_t* teb) {
    lock(&thr_lock);
    for (int i = 0; i < 1024; i++) if (!threads[i]) { threads[i] = teb; break; }
    unlock(&thr_lock);
}
static void thread_del(uint8_t* teb) {
    lock(&thr_lock);
    for (int i = 0; i < 1024; i++) if (threads[i] == teb) { threads[i] = NULL; break; }
    unlock(&thr_lock);
}

// Module i's index (it has a TLS directory); blocks in every live thread when late
static void tls_assign(uint32_t i, int late) {
    tls_of[i] = -1;
    if (!mods[i].tls_dir || tls_next >= TLS_MAX) return;
    const tls_dir_t* t = (const tls_dir_t*)mods[i].tls_dir;
    int idx = (int)tls_next++;
    if (t->index_at) *(uint32_t*)t->index_at = (uint32_t)idx;
    tls_of[i] = idx;
    if (!late) return;
    lock(&thr_lock);
    for (int k = 0; k < 1024; k++) {
        if (!threads[k]) continue;
        void** slots = *(void***)(threads[k] + TEB_TLS_PTR);
        if (slots) slots[idx] = tls_block(t);
    }
    unlock(&thr_lock);
}

static void tls_callbacks_of(uint32_t i, DWORD reason) {
    if (!mods[i].tls_dir) return;
    const tls_dir_t* t = (const tls_dir_t*)mods[i].tls_dir;
    if (!t->callbacks) return;
    for (const uint64_t* cb = (const uint64_t*)t->callbacks; *cb; cb++)
        ((tls_cb_t)*cb)((void*)mods[i].base, reason, NULL);
}

typedef BOOL (*dllmain_t)(void* inst, DWORD reason, void* reserved);

// A library's start: TLS callbacks, then its entry point
static BOOL mod_start(uint32_t i) {
    tls_callbacks_of(i, 1);
    if (mods[i].is_exe || !mods[i].entry || same_dll(mods[i].name, "NTDLL")) return TRUE;
    return ((dllmain_t)mods[i].entry)((void*)mods[i].base, 1, NULL);      // DLL_PROCESS_ATTACH
}

// A new thread (kernel32 CreateThread): its TEB, then TLS (returns the TEB)
EXPORT uint8_t* PxThreadSetup(void) {
    int64_t r = q3(PX_VM_MAP, 0, TEB_SIZE, PXV_WRITE);
    if (r < 0) return NULL;
    uint8_t* teb = (uint8_t*)r;
    uint8_t* parent = (uint8_t*)(uintptr_t)pxw_boot()->teb;   // the first thread's (GS is not set yet here)
    uint64_t v = (uint64_t)teb;
    pxw_memcpy(teb + TEB_SELF, &v, 8);
    pxw_memcpy(teb + TEB_PEB, parent + TEB_PEB, 8);
    pxw_memcpy(teb + TEB_PID, parent + TEB_PID, 8);
    if (q2(SYS_WIN, PXWIN_SET_TEB, (int64_t)teb) < 0) return NULL;
    ldr_lock();                                      // no library half-loaded under it
    tls_blocks(teb);
    thread_add(teb);
    uint32_t n = nmods;
    ldr_unlock();
    for (uint32_t i = 0; i < n; i++) {
        tls_callbacks_of(i, 2);                      // DLL_THREAD_ATTACH
        if (!mods[i].is_exe && mods[i].entry && !no_thread_calls[i] && !same_dll(mods[i].name, "NTDLL"))
            ((dllmain_t)mods[i].entry)((void*)mods[i].base, 2, NULL);
    }
    return teb;
}

EXPORT void PxThreadGone(uint8_t* teb) {
    uint32_t n = __atomic_load_n(&nmods, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < n; i++) {
        tls_callbacks_of(i, 3);                      // DLL_THREAD_DETACH
        if (!mods[i].is_exe && mods[i].entry && !no_thread_calls[i] && !same_dll(mods[i].name, "NTDLL"))
            ((dllmain_t)mods[i].entry)((void*)mods[i].base, 3, NULL);
    }
    thread_del(teb ? teb : pxw_teb());
}

// --- Loading a library while the program runs (LoadLibrary) -------------------------
// The kernel finds the file (Proxima's own in /EFI/WIN first, then the program's
// folder), checks its signature, lays it out and maps it (PXWIN_MAP); here its
// imports are bound (loading what they need first), the read-only pages are
// sealed (PXWIN_SEAL), and it is started.

static int by_name(const char* d) {
    static const char* pre[] = { "api-ms-win-", "ext-ms-", "ucrtbase", "vcruntime", "msvcr", "kernelbase" };
    for (int i = 0; i < 6; i++) {
        const char* p = pre[i];
        int k = 0;
        while (p[k] && pxw_up(d[k]) == pxw_up(p[k])) k++;
        if (!p[k]) return 1;
    }
    return 0;
}

static void* any_export(const char* dll, const char* fn) {
    int crt = 0;                                                   // C runtime names: msvcrt first
    static const char* cp[] = { "api-ms-win-crt-", "ucrtbase", "vcruntime", "msvcr" };
    for (int i = 0; i < 4 && !crt; i++) {
        const char* p = cp[i];
        int k = 0;
        while (p[k] && pxw_up(dll[k]) == pxw_up(p[k])) k++;
        crt = !p[k];
    }
    const char* order[3] = { crt ? "MSVCRT" : "KERNEL32", crt ? "KERNEL32" : "MSVCRT", "NTDLL" };
    for (int i = 0; i < 3; i++) {
        const pxwin_mod_t* m = PxModule(order[i]);
        void* a = m ? PxExport(m->base, fn, 0) : NULL;
        if (a) return a;
    }
    return NULL;
}

// Stubs for imports nobody exports (as the kernel makes them at start)
static uint8_t* stub_page;
static uint32_t stub_used;
static void* late_stub(const char* dll, const char* fn, uint32_t ord) {
    if (!stub_page || stub_used + 24 > 4096) {
        stub_page = (uint8_t*)vmap(4096);
        stub_used = 0;
        if (!stub_page) return NULL;
    }
    char* nm = (char*)PxHeapAlloc(pxw_strlen(dll) + (fn ? pxw_strlen(fn) : 12) + 4, 0);
    if (!nm) return NULL;
    size_t k = 0;
    for (const char* q = dll; *q; q++) nm[k++] = *q;
    nm[k++] = '!';
    if (fn) for (const char* q = fn; *q; q++) nm[k++] = *q;
    else { nm[k++] = '#'; char t[12]; int j = 0; do { t[j++] = (char)('0' + ord % 10); ord /= 10; } while (ord); while (j) nm[k++] = t[--j]; }
    nm[k] = 0;
    uint8_t* t = stub_page + stub_used;
    uint64_t a = (uint64_t)nm, f = (uint64_t)&PxMissingImport;
    t[0] = 0x48; t[1] = 0xB8; pxw_memcpy(t + 2, &a, 8);
    t[10] = 0xFF; t[11] = 0x25; pxw_memset(t + 12, 0, 4);
    pxw_memcpy(t + 16, &f, 8);
    stub_used += 24;
    return t;
}
static void stubs_seal(void) {
    if (stub_page && stub_used) {
        q3(PX_VM_PROTECT, (int64_t)stub_page, 4096, PXV_EXEC);
        stub_page = NULL;                            // the next ones on a new page
    }
}

static uint64_t load(const char* name, int depth);

static int bind(uint32_t mi, int depth) {
    uint8_t* img = (uint8_t*)mods[mi].base;
    uint32_t nt = rd32(img + 0x3C);
    uint32_t rva = rd32(img + nt + 24 + 120);
    if (!rva) return 1;
    for (uint8_t* d = img + rva; ; d += 20) {
        uint32_t oft = rd32(d), nm = rd32(d + 12), ft = rd32(d + 16);
        if (!nm && !ft) break;
        const char* dll = (const char*)img + nm;
        const pxwin_mod_t* from = PxModule(dll);
        if (!from && !by_name(dll)) {
            if (load(dll, depth + 1)) from = PxModule(dll);
        }
        uint64_t* lt = (uint64_t*)(img + (oft ? oft : ft));
        uint64_t* iat = (uint64_t*)(img + ft);
        for (uint32_t i = 0; lt[i]; i++) {
            uint64_t e = lt[i];
            const char* fn = NULL;
            uint32_t ord = 0;
            if (e >> 63) ord = (uint32_t)(e & 0xFFFF);
            else fn = (const char*)img + (uint32_t)e + 2;
            void* a = from ? PxExport(from->base, fn, ord) : NULL;
            if (!a && fn) a = any_export(dll, fn);
            if (!a) a = late_stub(dll, fn, ord);
            if (!a) return 0;
            iat[i] = (uint64_t)a;
        }
    }
    stubs_seal();
    return 1;
}

static uint64_t load(const char* name, int depth) {
    const char* file = name;
    for (const char* q = name; *q; q++) if (*q == '/') file = q + 1;
    const pxwin_mod_t* have = PxModule(file);
    if (have) return have->base;
    if (depth > 16 || nmods >= MAX_MODS) return 0;
    pxwin_mod_t info;
    pxw_memset(&info, 0, sizeof info);
    if (q3(SYS_WIN, PXWIN_MAP, (int64_t)name, (int64_t)&info) < 0) return 0;
    uint32_t i = nmods;
    pxw_memcpy(&mods[i], &info, sizeof info);
    tls_of[i] = -1;
    __atomic_store_n(&nmods, i + 1, __ATOMIC_RELEASE);
    if (!bind(i, depth)) return 0;
    q2(SYS_WIN, PXWIN_SEAL, (int64_t)info.base);
    tls_assign(i, 1);
    if (!mod_start(i)) {
        PxSay("\n[ntdll] a library failed to start: ");
        PxSay(info.name);
        PxSay("\n");
        return 0;
    }
    return info.base;
}

// LoadLibrary: a bare file name, or a full Proxima path (kernel32 turns C:\ paths into those)
EXPORT void* PxLoad(const char* name) {
    ldr_lock();
    uint64_t b = load(name, 0);
    ldr_unlock();
    return (void*)b;
}

// --- Process start -------------------------------------------------------------------

// RTL_USER_PROCESS_PARAMETERS: the fields programs look at
static void process_params(const pxwin_boot_t* b, uint8_t* peb) {
    uint8_t* p = (uint8_t*)PxHeapAlloc(0x400 + 2 * sizeof b->cmdline + 2 * sizeof b->exe_path, 1);
    if (!p) return;
    WCHAR* cmd = (WCHAR*)(p + 0x400);
    WCHAR* img = cmd + sizeof b->cmdline;
    size_t n = 0;
    for (; b->cmdline[n]; n++) cmd[n] = (uint8_t)b->cmdline[n];
    size_t m = 0;
    for (; b->exe_path[m]; m++) img[m] = b->exe_path[m] == '/' ? '\\' : (uint8_t)b->exe_path[m];
    uint32_t v32 = 0x400; pxw_memcpy(p + 0x00, &v32, 4);           // MaximumLength
    pxw_memcpy(p + 0x04, &v32, 4);                                  // Length
    // ImagePathName (+0x60) and CommandLine (+0x70): UNICODE_STRING
    uint16_t len = (uint16_t)(m * 2), max = (uint16_t)(len + 2);
    pxw_memcpy(p + 0x60, &len, 2); pxw_memcpy(p + 0x62, &max, 2);
    uint64_t a = (uint64_t)img; pxw_memcpy(p + 0x68, &a, 8);
    len = (uint16_t)(n * 2); max = (uint16_t)(len + 2);
    pxw_memcpy(p + 0x70, &len, 2); pxw_memcpy(p + 0x72, &max, 2);
    a = (uint64_t)cmd; pxw_memcpy(p + 0x78, &a, 8);
    a = (uint64_t)p; pxw_memcpy(peb + PEB_PARAMS, &a, 8);
}

typedef int (*exe_entry_t)(void* peb);

EXPORT __attribute__((noreturn)) void PxStart(const pxwin_boot_t* b) {
    if (b->magic != PXWIN_MAGIC) PxExit(0xC0000005);
    uint8_t* teb = (uint8_t*)b->teb;
    uint8_t* peb = (uint8_t*)b->peb;
    static int heap_handle;
    uint64_t hh = (uint64_t)&heap_handle;
    pxw_memcpy(peb + PEB_HEAP, &hh, 8);
    process_params(b, peb);
    uint32_t n = b->nmods < MAX_MODS ? b->nmods : MAX_MODS;
    for (uint32_t i = 0; i < n; i++) { pxw_memcpy(&mods[i], &b->mod[i], sizeof mods[i]); tls_assign(i, 0); }
    __atomic_store_n(&nmods, n, __ATOMIC_RELEASE);
    tls_blocks(teb);
    thread_add(teb);
    // Libraries in order (each after what it imports; ntdll is this one), then the program
    for (uint32_t i = 0; i < n; i++) {
        if (mods[i].is_exe) continue;
        if (!mod_start(i)) {
            PxSay("\n[ntdll] a library failed to start: ");
            PxSay(mods[i].name);
            PxSay("\n");
            PxExit(0xC0000142);            // STATUS_DLL_INIT_FAILED
        }
    }
    const pxwin_mod_t* exe = PxModule(NULL);
    if (!exe || !exe->entry) PxExit(0xC000007B);
    for (uint32_t i = 0; i < n; i++) if (mods[i].is_exe) tls_callbacks_of(i, 1);   // the program's own
    int code = ((exe_entry_t)exe->entry)(peb);
    PxExit((uint32_t)code);
}

// The DLL itself has no DllMain: PxStart is its entry point
