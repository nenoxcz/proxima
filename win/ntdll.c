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

static int same_dll(const char* a, const char* b) {
    int i = 0;
    for (; a[i] && b[i]; i++) if (pxw_up(a[i]) != pxw_up(b[i])) return 0;
    const char* rest = a[i] ? a + i : b + i;
    if (!*rest) return 1;
    return rest[0] == '.' && pxw_up(rest[1]) == 'D' && pxw_up(rest[2]) == 'L' && pxw_up(rest[3]) == 'L' && !rest[4];
}

EXPORT const pxwin_mod_t* PxModule(const char* name) {
    const pxwin_boot_t* b = pxw_boot();
    for (uint32_t i = 0; i < b->nmods; i++) {
        if (!name ? b->mod[i].is_exe : same_dll(b->mod[i].name, name)) return &b->mod[i];
    }
    return NULL;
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
        for (uint32_t i = 0; i < nname; i++) {
            const char* s = (const char*)img + rd32(aname + i * 4);
            int k = 0;
            while (s[k] && s[k] == name[k]) k++;
            if (s[k] == name[k]) { idx = rd16(aord + i * 2); break; }
        }
    } else if (ordinal >= obase) idx = ordinal - obase;
    if (idx >= nfun) return NULL;
    uint32_t f = rd32(afun + idx * 4);
    if (!f) return NULL;
    if (f >= rva && f < rva + sz) {                  // forwarder "DLL.Name"
        const char* fw = (const char*)img + f;
        char dll[32];
        int i = 0;
        while (fw[i] && fw[i] != '.' && i < 31) { dll[i] = fw[i]; i++; }
        dll[i] = 0;
        const pxwin_mod_t* m = PxModule(dll);
        return m && fw[i] == '.' ? PxExport(m->base, fw + i + 1, 0) : NULL;
    }
    return (void*)(base + f);
}

// --- TLS --------------------------------------------------------------------------
// Each module with a TLS directory gets an index; every thread gets a copy of
// its template, reached through TEB->ThreadLocalStoragePointer[index]

typedef struct {
    uint64_t start, end, index_at, callbacks;
    uint32_t zero_fill, flags;
} tls_dir_t;

typedef void (*tls_cb_t)(void* base, DWORD reason, void* reserved);

static void tls_blocks(uint8_t* teb) {
    const pxwin_boot_t* b = pxw_boot();
    void** slots = (void**)PxHeapAlloc(sizeof(void*) * PXWIN_MAX_MOD, 1);
    if (!slots) return;
    uint32_t idx = 0;
    for (uint32_t i = 0; i < b->nmods; i++) {
        if (!b->mod[i].tls_dir) continue;
        const tls_dir_t* t = (const tls_dir_t*)b->mod[i].tls_dir;
        size_t data = t->end > t->start ? (size_t)(t->end - t->start) : 0;
        uint8_t* blk = (uint8_t*)PxHeapAlloc(data + t->zero_fill + 16, 1);
        if (blk) {
            if (data) pxw_memcpy(blk, (const void*)t->start, data);
            slots[idx] = blk;
        }
        if (t->index_at) *(uint32_t*)t->index_at = idx;
        idx++;
    }
    *(void***)(teb + TEB_TLS_PTR) = slots;
}

static void tls_callbacks(DWORD reason, int exe_only) {
    const pxwin_boot_t* b = pxw_boot();
    for (uint32_t i = 0; i < b->nmods; i++) {
        if (!b->mod[i].tls_dir || (exe_only && !b->mod[i].is_exe)) continue;
        const tls_dir_t* t = (const tls_dir_t*)b->mod[i].tls_dir;
        if (!t->callbacks) continue;
        for (const uint64_t* cb = (const uint64_t*)t->callbacks; *cb; cb++)
            ((tls_cb_t)*cb)((void*)b->mod[i].base, reason, NULL);
    }
}

typedef BOOL (*dllmain_t)(void* inst, DWORD reason, void* reserved);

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
    tls_blocks(teb);
    const pxwin_boot_t* b = pxw_boot();
    for (uint32_t i = 0; i < b->nmods; i++)
        if (!b->mod[i].is_exe && b->mod[i].entry && !same_dll(b->mod[i].name, "NTDLL"))
            ((dllmain_t)b->mod[i].entry)((void*)b->mod[i].base, 2, NULL);   // DLL_THREAD_ATTACH
    tls_callbacks(2, 0);
    return teb;
}

EXPORT void PxThreadGone(uint8_t* teb) {
    tls_callbacks(3, 0);                      // DLL_THREAD_DETACH
    (void)teb;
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
    tls_blocks(teb);
    // Libraries in order (ntdll is this one), then the program
    for (uint32_t i = 0; i < b->nmods; i++) {
        const pxwin_mod_t* m = &b->mod[i];
        if (m->is_exe || !m->entry || same_dll(m->name, "NTDLL")) continue;
        if (!((dllmain_t)m->entry)((void*)m->base, 1, NULL)) {      // DLL_PROCESS_ATTACH
            PxSay("\n[ntdll] a library failed to start: ");
            PxSay(m->name);
            PxSay("\n");
            PxExit(0xC0000142);            // STATUS_DLL_INIT_FAILED
        }
    }
    tls_callbacks(1, 1);                   // the program's own (DLL_PROCESS_ATTACH)
    const pxwin_mod_t* exe = PxModule(NULL);
    if (!exe || !exe->entry) PxExit(0xC000007B);
    int code = ((exe_entry_t)exe->entry)(peb);
    PxExit((uint32_t)code);
}

// The DLL itself has no DllMain: PxStart is its entry point
