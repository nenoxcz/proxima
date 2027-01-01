// Stage 66 (Win Hop): Windows programs (PE32+ x86-64 .exe files).
//
// The kernel maps the program and Proxima's own Windows libraries
// (NTDLL.DLL, KERNEL32.DLL, MSVCRT.DLL in the root, built from win/ and
// signed like every program: a library that is not signed by a trusted key
// is refused), applies the program's base relocations (it moves to a random
// 64 KB step in 1-3 GB when it can be moved) and binds every import, all
// before a single page becomes runnable or read-only. An import that no
// library exports is bound to a small stub that names it when it is called
// (ntdll's PxMissingImport ends the program then).
//
// Then the first thread starts in ntdll's entry point with RCX at the boot
// block (abi/pxwin.h): ntdll starts the libraries and the program (TLS, DLL
// entry points, then the program's entry point). GS points at the thread's
// TEB as on Windows: Windows threads have their TEB as their FS base too,
// and schedule's thread pointer switch (fs_switch_late) also sets the user
// GS base for them.
//
// Who it is and where it may go are as for any program: an exe carries no
// Proxima signature, so it runs as unsigned (kept in /APPS/UNSIGNED).
//
// All of it is cold code after stage 65's (.pxl_text3), so nothing that
// runs for ELF programs moved.
#include <stdint.h>
#include <stddef.h>
#include "serial.h"
#include "kstring.h"
#include "mm.h"
#include "syscall.h"
#include "fat32.h"
#include "fcrypt.h"
#include "fatname.h"
#include "idt.h"
#include "sched.h"
#include "smp.h"
#include "cpu.h"
#include "px_cold.h"
#include "terminal.h"
#include "harden.h"
#include "random.h"
#include "kstack.h"
#include "uvm.h"
#include "app.h"
int elf_verify_buf(uint8_t* buf, uint32_t size, appid_t** out);
#include "../../abi/pxwin.h"

#define PE_MAX_IMAGE   (64u << 20)      // SizeOfImage we take
#define PE_MAX_FILE    (64u << 20)
#define PE_STACK       (1u << 20)       // the first thread's stack (Windows' default reserve)
#define PE_PEB_VA      0xBFF20000ULL
#define PE_TEB_VA      0xBFF30000ULL    // two pages (the TEB is 0x1838 bytes)
#define PE_THUNK_MAX   2048             // missing imports we bind to stubs
#define TIME_PAGE_VIRT_PE 0x7FFF00000000ULL

#define SCN_EXEC  0x20000000u
#define SCN_READ  0x40000000u
#define SCN_WRITE 0x80000000u

typedef struct {
    uint8_t* img;          // the image as it will be mapped (kernel copy)
    uint64_t base;         // where it goes
    uint32_t size;         // SizeOfImage (whole pages)
    uint32_t entry;        // AddressOfEntryPoint (rva)
    uint32_t nt;           // offset of the NT headers in img
    uint16_t nsec;
    uint8_t is_exe, has_reloc, local;
    uint8_t* prot;         // per page: 1 read, 2 write, 4 exec
    char name[48];
} pemod_t;

typedef struct {
    pemod_t m[PXWIN_MAX_MOD];
    int n;
    uint8_t* thunks;       // stubs for missing imports (kernel copy of their page(s))
    char* names;           // "DLL!name" strings for them
    uint32_t nthunk, names_len;
    uint64_t missing_fn;   // ntdll's PxMissingImport
    // Stage 67: libraries found beside the program or in /EFI/WIN
    appid_t* app;          // the program's identity (NULL: unsigned)
    uint64_t* pml4;        // set when loading into a running program (PXWIN_MAP)
    char exe_dir[FS_PATH_MAX];
    char miss[64][48];     // names looked for and not found
    int nmiss;
} pectx_t;

PX_LATE4 static uint16_t rd16(const uint8_t* p) { uint16_t v; memcpy(&v, p, 2); return v; }
PX_LATE4 static uint32_t rd32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
PX_LATE4 static uint64_t rd64(const uint8_t* p) { uint64_t v; memcpy(&v, p, 8); return v; }

PX_LATE4 static char pe_up(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }

// Same name, without case, and "X" matching "X.DLL"
PX_LATE4 static int dll_same(const char* a, const char* b) {
    int i = 0;
    for (; a[i] && b[i]; i++) if (pe_up(a[i]) != pe_up(b[i])) return 0;
    const char* rest = a[i] ? a + i : b + i;
    if (!*rest) return 1;
    return pe_up(rest[0]) == '.' && pe_up(rest[1]) == 'D' && pe_up(rest[2]) == 'L' && pe_up(rest[3]) == 'L' && !rest[4];
}

PX_LATE4 static void pe_say(const char* a, const char* b) {
    write_serial(PX_STRL4("[WIN] "));
    write_serial(a);
    if (b) write_serial(b);
    write_serial(PX_STRL4("\n"));
}

// The whole file, read through the file layer (decrypted where it is sealed)
PX_LATE4 static uint8_t* pe_read(const char* full, uint32_t* size_out) {
    uint32_t cluster = 0, size = 0;
    uint8_t attr = 0, gen = 0;
    if (!fat32_stat_gen(full, &cluster, &size, &attr, &gen) || size < 512 || size > PE_MAX_FILE) return NULL;
    uint8_t* buf = (uint8_t*)kmalloc(size);
    if (!buf) return NULL;
    if (fcrypt_read_file(cluster, size, buf) != size) { kfree(buf); return NULL; }
    *size_out = size;
    return buf;
}


// The file laid out as an image: headers and sections at their addresses,
// page protections from the section flags. 0 when it isn't a PE32+ x86-64
// image this loader takes.
PX_LATE4 static int pe_layout(pemod_t* m, const uint8_t* f, uint32_t fsize) {
    if (fsize < 0x200 || f[0] != 'M' || f[1] != 'Z') return 0;
    uint32_t nt = rd32(f + 0x3C);
    if (nt > fsize - 0x108 || rd32(f + nt) != 0x00004550) return 0;       // "PE\0\0"
    const uint8_t* fh = f + nt + 4;
    const uint8_t* oh = fh + 20;
    uint16_t ohsize = rd16(fh + 16);
    if (rd16(fh) != 0x8664 || rd16(oh) != 0x20B || ohsize < 112 + 16 * 8) return 0;
    uint32_t salign = rd32(oh + 32), hsize = rd32(oh + 60);
    uint32_t isize = rd32(oh + 56);
    uint16_t nsec = rd16(fh + 2);
    uint32_t sh = nt + 24 + ohsize;
    // the headers this loader reads later (in the laid-out image) must be inside SizeOfHeaders
    if (salign < 0x200 || (salign & (salign - 1)) || isize == 0 || isize > PE_MAX_IMAGE ||
        hsize > isize || hsize > fsize || (uint64_t)nt + 0x108 > hsize ||
        nsec > 96 || sh + (uint64_t)nsec * 40 > fsize) return 0;
    isize = (isize + 4095) & ~4095u;
    uint8_t* img = (uint8_t*)kmalloc(isize);
    uint8_t* prot = (uint8_t*)kmalloc(isize / 4096);
    if (!img || !prot) { kfree(img); kfree(prot); return 0; }
    memset(img, 0, isize);
    memcpy(img, f, hsize);
    for (uint32_t p = 0; p < isize / 4096; p++) prot[p] = 0;
    for (uint32_t p = 0; p < (hsize + 4095) / 4096; p++) prot[p] = 1;
    for (uint16_t s = 0; s < nsec; s++) {
        const uint8_t* e = f + sh + s * 40u;
        uint32_t vsize = rd32(e + 8), va = rd32(e + 12), rawsz = rd32(e + 16), raw = rd32(e + 20);
        uint32_t ch = rd32(e + 36);
        uint32_t span = vsize ? vsize : rawsz;
        if (va > isize || span > isize - va) { kfree(img); kfree(prot); return 0; }
        uint32_t n = rawsz < span ? rawsz : span;
        if (n) {
            if (raw > fsize || n > fsize - raw) n = raw > fsize ? 0 : fsize - raw;   // (as Windows: what the file has)
            memcpy(img + va, f + raw, n);
        }
        uint8_t pr = (uint8_t)(((ch & SCN_READ) ? 1 : 0) | ((ch & SCN_WRITE) ? 2 : 0) | ((ch & SCN_EXEC) ? 4 : 0));
        if (!pr) pr = 1;
        for (uint32_t p = va / 4096; span && p <= (va + span - 1) / 4096; p++) prot[p] |= pr;
    }
    m->img = img;
    m->prot = prot;
    m->size = isize;
    m->nt = nt;
    m->nsec = nsec;
    m->entry = rd32(oh + 16);
    m->base = rd64(oh + 24);
    m->has_reloc = rd32(oh + 112 + 5 * 8 + 4) != 0 && !(rd16(fh + 18) & 0x0001);   // a .reloc, not stripped
    return 1;
}

// Data directory i of a laid-out module: rva and size (0 when absent)
PX_LATE4 static uint32_t pe_dir(const pemod_t* m, int i, uint32_t* size) {
    const uint8_t* oh = m->img + m->nt + 24;
    if ((uint32_t)i >= rd32(oh + 108)) { *size = 0; return 0; }
    uint32_t rva = rd32(oh + 112 + i * 8), sz = rd32(oh + 112 + i * 8 + 4);
    if (rva >= m->size || sz > m->size - rva) { *size = 0; return 0; }
    *size = sz;
    return rva;
}

// A NUL-ended string inside the image (NULL if it runs off the end)
PX_LATE4 static const char* pe_str(const pemod_t* m, uint32_t rva) {
    if (rva >= m->size) return NULL;
    for (uint32_t i = rva; i < m->size; i++) if (!m->img[i]) return (const char*)m->img + rva;
    return NULL;
}

// Moves the image to m->base from where it was linked (its ImageBase)
PX_LATE4 static int pe_relocate(pemod_t* m, uint64_t linked) {
    int64_t delta = (int64_t)(m->base - linked);
    if (!delta) return 1;
    uint32_t sz, rva = pe_dir(m, 5, &sz);
    uint32_t at = rva, end = rva + sz;
    while (at + 8 <= end) {
        uint32_t page = rd32(m->img + at), bsize = rd32(m->img + at + 4);
        if (bsize < 8 || bsize > end - at) return 0;
        for (uint32_t k = 8; k + 2 <= bsize; k += 2) {
            uint16_t e = rd16(m->img + at + k);
            uint64_t off = (uint64_t)page + (e & 0xFFF);   // 64 bits: a page near 4 GB must not wrap
            int type = e >> 12;
            if (type == 0) continue;                       // padding
            if (type == 10) {                               // DIR64
                if (off + 8 > m->size) return 0;
                uint64_t v = rd64(m->img + off) + (uint64_t)delta;
                memcpy(m->img + off, &v, 8);
            } else if (type == 3) {                         // HIGHLOW
                if (off + 4 > m->size) return 0;
                uint32_t v = rd32(m->img + off) + (uint32_t)delta;
                memcpy(m->img + off, &v, 4);
            } else return 0;
        }
        at += bsize;
    }
    // ImageBase in the mapped headers is where it is now (as on Windows)
    uint64_t nb = m->base;
    memcpy(m->img + m->nt + 24 + 24, &nb, 8);
    return 1;
}

PX_LATE4 static uint64_t pe_export(pectx_t* c, pemod_t* m, const char* name, uint32_t ord, int depth);

// A forwarder "DLL.Name" (or "DLL.#12")
PX_LATE4 static uint64_t pe_forward(pectx_t* c, const char* fw, int depth) {
    char dll[48];
    int i = 0;
    while (fw[i] && fw[i] != '.' && i < 47) { dll[i] = fw[i]; i++; }
    dll[i] = 0;
    if (fw[i] != '.' || depth > 4) return 0;
    const char* nm = fw + i + 1;
    for (int k = 0; k < c->n; k++)
        if (dll_same(c->m[k].name, dll)) {
            if (nm[0] == '#') {
                uint32_t o = 0;
                for (const char* q = nm + 1; *q >= '0' && *q <= '9'; q++) o = o * 10 + (uint32_t)(*q - '0');
                return pe_export(c, &c->m[k], NULL, o, depth + 1);
            }
            return pe_export(c, &c->m[k], nm, 0, depth + 1);
        }
    return 0;
}

// Address of an export by name (or by ordinal when name is NULL), 0 if none
PX_LATE4 static uint64_t pe_export(pectx_t* c, pemod_t* m, const char* name, uint32_t ord, int depth) {
    uint32_t sz, rva = pe_dir(m, 0, &sz);
    if (!rva || sz < 40) return 0;
    const uint8_t* d = m->img + rva;
    uint32_t obase = rd32(d + 16), nfun = rd32(d + 20), nname = rd32(d + 24);
    uint32_t afun = rd32(d + 28), aname = rd32(d + 32), aord = rd32(d + 36);
    if (afun + (uint64_t)nfun * 4 > m->size || aname + (uint64_t)nname * 4 > m->size ||
        aord + (uint64_t)nname * 2 > m->size) return 0;
    uint32_t idx = 0xFFFFFFFFu;
    if (name) {
        uint32_t lo = 0, hi = nname;                       // names are sorted (binary search)
        while (lo < hi) {
            uint32_t mid = (lo + hi) / 2;
            const char* s = pe_str(m, rd32(m->img + aname + mid * 4));
            if (!s) return 0;
            int cmp = 0;
            for (int i = 0;; i++) {
                if ((uint8_t)s[i] != (uint8_t)name[i]) { cmp = (uint8_t)s[i] < (uint8_t)name[i] ? -1 : 1; break; }
                if (!s[i]) break;
            }
            if (!cmp) { idx = rd16(m->img + aord + mid * 2); break; }
            if (cmp < 0) lo = mid + 1; else hi = mid;
        }
    } else if (ord >= obase) idx = ord - obase;
    if (idx >= nfun) return 0;
    uint32_t f = rd32(m->img + afun + idx * 4);
    if (!f) return 0;
    if (f >= rva && f < rva + sz) {                         // forwarded
        const char* fw = pe_str(m, f);
        return fw ? pe_forward(c, fw, depth) : 0;
    }
    return m->base + f;
}

// A stub for an import nobody exports: mov rax, name; jmp [rip+0] -> PxMissingImport
PX_LATE4 static uint64_t pe_stub(pectx_t* c, const char* dll, const char* name, uint32_t ord) {
    if (c->nthunk >= PE_THUNK_MAX) return 0;
    char tmp[160];
    int n = 0;
    for (const char* q = dll; *q && n < 60; q++) tmp[n++] = *q;
    tmp[n++] = '!';
    if (name) for (const char* q = name; *q && n < 150; q++) tmp[n++] = *q;
    else {
        tmp[n++] = '#';
        char d[12]; int k = 0;
        do { d[k++] = (char)('0' + ord % 10); ord /= 10; } while (ord && k < 11);
        while (k) tmp[n++] = d[--k];
    }
    tmp[n++] = 0;
    if (c->names_len + (uint32_t)n > 0x70000) return 0;
    uint64_t name_va = PXWIN_NAMES_VA + c->names_len;
    memcpy(c->names + c->names_len, tmp, (size_t)n);
    c->names_len += (uint32_t)n;
    uint8_t* t = c->thunks + c->nthunk * 24u;
    t[0] = 0x48; t[1] = 0xB8; memcpy(t + 2, &name_va, 8);          // mov rax, imm64
    t[10] = 0xFF; t[11] = 0x25; memset(t + 12, 0, 4);              // jmp [rip+0]
    memcpy(t + 16, &c->missing_fn, 8);
    write_serial(PX_STRL4("[WIN] missing import "));
    write_serial(tmp);
    write_serial(PX_STRL4("\n"));
    return PXWIN_THUNK_VA + (c->nthunk++) * 24u;
}

// A name starts with this (letters in any case)
PX_LATE4 static int pe_starts(const char* s, const char* pre) {
    for (; *pre; s++, pre++) if (pe_up(*s) != pe_up(*pre)) return 0;
    return 1;
}
// An import from a library Proxima does not ship (the C runtime's many names
// api-ms-win-crt-*, ucrtbase, vcruntime140, msvcr*; the api-ms-win-core-* sets;
// advapi32, shlwapi, bcrypt...), or a name its own library lacks: looked up by
// name in Proxima's libraries, the C runtime first for the C runtime's names
PX_LATE4 static uint64_t pe_any_export(pectx_t* c, pemod_t* m, pemod_t* skip, const char* dll, const char* fn) {
    int crt = pe_starts(dll, PX_STRL4("api-ms-win-crt-")) || pe_starts(dll, PX_STRL4("ucrtbase")) ||
              pe_starts(dll, PX_STRL4("vcruntime")) || pe_starts(dll, PX_STRL4("msvcr"));
    for (int i = 0; i < 3; i++) {
        int k = crt ? 2 - i : (i == 0 ? 1 : i == 1 ? 2 : 0);        // msvcrt, kernel32, ntdll or kernel32, msvcrt, ntdll
        if (k >= c->n || &c->m[k] == m || &c->m[k] == skip || c->m[k].is_exe) continue;
        uint64_t a = pe_export(c, &c->m[k], fn, 0, 0);
        if (a) return a;
    }
    return 0;
}

// Fills in every import of m from the modules loaded so far
PX_LATE4 static int pe_bind(pectx_t* c, pemod_t* m) {
    uint32_t sz, rva = pe_dir(m, 1, &sz);
    if (!rva) return 1;
    for (uint32_t at = rva; at + 20 <= m->size; at += 20) {
        const uint8_t* d = m->img + at;
        uint32_t oft = rd32(d), nm = rd32(d + 12), ft = rd32(d + 16);
        if (!nm && !ft) break;
        const char* dll = pe_str(m, nm);
        if (!dll || !ft) return 0;
        pemod_t* from = NULL;
        for (int k = 0; k < c->n; k++) if (&c->m[k] != m && dll_same(c->m[k].name, dll)) { from = &c->m[k]; break; }
        uint32_t lt = oft ? oft : ft;
        for (uint32_t i = 0;; i++) {
            if (lt + i * 8u + 8 > m->size || ft + i * 8u + 8 > m->size) return 0;
            uint64_t e = rd64(m->img + lt + i * 8u);
            if (!e) break;
            uint64_t addr = 0;
            const char* fn = NULL;
            uint32_t ord = 0;
            if (e >> 63) ord = (uint32_t)(e & 0xFFFF);
            else {
                fn = pe_str(m, (uint32_t)e + 2);                  // hint, then the name
                if (!fn) return 0;
            }
            if (from) addr = pe_export(c, from, fn, ord, 0);
            if (!addr && fn) addr = pe_any_export(c, m, from, dll, fn);
            if (!addr) addr = pe_stub(c, dll, fn, ord);
            if (!addr) return 0;
            memcpy(m->img + ft + i * 8u, &addr, 8);
        }
    }
    return 1;
}

// One of Proxima's libraries from the root: signed, laid out at its own base
PX_LATE4 static int pe_load_dll(pectx_t* c, const char* path, const char* name) {
    uint32_t fsize = 0;
    uint8_t* f = pe_read(path, &fsize);
    if (!f) { pe_say(PX_STRL4("library not found: "), path); return 0; }
    appid_t* app = NULL;
    int ok = elf_verify_buf(f, fsize, &app) == 0 && app;
    kfree(app);
    if (!ok) { kfree(f); pe_say(PX_STRL4("library not signed by a trusted key: "), path); return 0; }
    pemod_t* m = &c->m[c->n];
    memset(m, 0, sizeof *m);
    if (!pe_layout(m, f, fsize)) { kfree(f); pe_say(PX_STRL4("not a 64-bit Windows library: "), path); return 0; }
    kfree(f);
    if (m->base < PXWIN_DLL_LOW || m->base > 0x100000000ULL || m->base + m->size > 0x100000000ULL) { pe_say(PX_STRL4("library base out of range: "), path); return 0; }
    int i = 0;
    for (; name[i] && i < 47; i++) m->name[i] = name[i];
    m->name[i] = 0;
    c->n++;
    return 1;
}

PX_LATE4 static void pe_free(pectx_t* c) {
    for (int k = 0; k < c->n; k++) { kfree(c->m[k].img); kfree(c->m[k].prot); }
    kfree(c->thunks);
    kfree(c->names);
    kfree(c);
}

// The pages of a laid-out module into the program's tables
PX_LATE4 static int pe_map(uint64_t* pml4, const pemod_t* m) {
    for (uint32_t p = 0; p < m->size / 4096; p++) {
        uint8_t pr = m->prot[p];
        if (!pr) continue;                                   // a gap between sections: not mapped
        if ((pr & 2) && (pr & 4)) {                         // W^X
            pe_say(PX_STRL4("refused: a page would be both writable and runnable in "), m->name);
            return 0;
        }
        void* phys = pmm_alloc_page();
        if (!phys) return 0;
        memcpy((void*)((uint64_t)phys + HHDM_OFFSET), m->img + (uint64_t)p * 4096, 4096);
        vmm_map_page(pml4, m->base + (uint64_t)p * 4096, (uint64_t)phys,
                     PTE_PRESENT | PTE_USER | ((pr & 2) ? PTE_WRITE : 0) | ((pr & 4) ? 0 : pte_nx));
    }
    return 1;
}

// Kernel copy of fresh zeroed pages mapped at va in the program (n pages)
_Static_assert(sizeof(pxwin_boot_t) <= 8192, "the boot block is two pages");
// n pages at va; their kernel address when they came out contiguous (n = 1 always does)
PX_LATE4 static uint8_t* pe_pages(uint64_t* pml4, uint64_t va, int n, uint64_t flags) {
    uint8_t* first = NULL;
    for (int i = 0; i < n; i++) {
        void* phys = pmm_alloc_zeroed();
        if (!phys) return NULL;
        if (!i) first = (uint8_t*)((uint64_t)phys + HHDM_OFFSET);
        else if ((uint8_t*)((uint64_t)phys + HHDM_OFFSET) != first + (uint64_t)i * 4096) return NULL;
        vmm_map_page(pml4, va + (uint64_t)i * 4096, (uint64_t)phys, flags);
    }
    return first;
}

// A user page's kernel address (in the given tables), or NULL
PX_LATE4 static uint8_t* pe_user_page(uint64_t* pml4, uint64_t va) {
    uint64_t* t = pml4;
    for (int lvl = 3; lvl > 0; lvl--) {
        uint64_t e = t[(va >> (12 + 9 * lvl)) & 0x1FF];
        if (!(e & PTE_PRESENT) || (e & PTE_HUGE)) return NULL;
        t = (uint64_t*)((e & 0x000FFFFFFFFFF000ULL) + HHDM_OFFSET);
    }
    uint64_t e = t[(va >> 12) & 0x1FF];
    if (!(e & PTE_PRESENT)) return NULL;
    return (uint8_t*)((e & 0x000FFFFFFFFFF000ULL) + HHDM_OFFSET);
}

// --- Stage 67: libraries beside the program, and loaded while it runs --------------
//
// A name the program imports that is not loaded yet is looked for as a file:
// first among Proxima's own signed libraries (/EFI/WIN, e.g. MSVCP140.DLL),
// then in the program's folder. A library from the program's folder must be
// signed by the same app as the program when the program is signed (else
// anyone could put code beside a signed app); an unsigned program's
// libraries are as unsigned as it is. The C runtime's many names
// (api-ms-win-*, ucrtbase, vcruntime*, msvcr*) are never files: Proxima's
// three answer them by name, as before.

// The PTE of a user page (in the given tables), or NULL
PX_LATE4 static uint64_t* pe_user_pte(uint64_t* pml4, uint64_t va) {
    uint64_t* t = pml4;
    for (int lvl = 3; lvl > 0; lvl--) {
        uint64_t e = t[(va >> (12 + 9 * lvl)) & 0x1FF];
        if (!(e & PTE_PRESENT) || (e & PTE_HUGE)) return NULL;
        t = (uint64_t*)((e & 0x000FFFFFFFFFF000ULL) + HHDM_OFFSET);
    }
    uint64_t* e = &t[(va >> 12) & 0x1FF];
    return (*e & PTE_PRESENT) ? e : NULL;
}

// Copy to or from the program through the direct map (no SMAP window):
// every page must be a present user page, and writable for a write
PX_LATE4 static int pe_ucopy(uint64_t* pml4, uint64_t va, void* kbuf, uint32_t n, int write) {
    uint8_t* k = (uint8_t*)kbuf;
    while (n) {
        if (va >= 0x00007FFFFFFFF000ULL) return 0;
        uint64_t* e = pe_user_pte(pml4, va);
        if (!e || !(*e & PTE_USER) || (write && !(*e & PTE_WRITE))) return 0;
        uint8_t* p = (uint8_t*)((*e & 0x000FFFFFFFFFF000ULL) + HHDM_OFFSET) + (va & 0xFFF);
        uint32_t chunk = 4096 - (uint32_t)(va & 0xFFF);
        if (chunk > n) chunk = n;
        if (write) memcpy(p, k, chunk); else memcpy(k, p, chunk);
        va += chunk; k += chunk; n -= chunk;
    }
    return 1;
}

PX_LATE4 static int pe_same32(const uint8_t* a, const uint8_t* b) {
    uint8_t d = 0;
    for (int i = 0; i < 32; i++) d |= (uint8_t)(a[i] ^ b[i]);
    return d == 0;
}

// Never a file: answered by name from Proxima's three
PX_LATE4 static int pe_by_name(const char* dll) {
    return pe_starts(dll, PX_STRL4("api-ms-win-")) || pe_starts(dll, PX_STRL4("ext-ms-")) ||
           pe_starts(dll, PX_STRL4("ucrtbase")) || pe_starts(dll, PX_STRL4("vcruntime")) ||
           pe_starts(dll, PX_STRL4("msvcr")) || pe_starts(dll, PX_STRL4("kernelbase"));
}

PX_LATE4 static int pe_exists(const char* path) {
    uint32_t cl = 0, sz = 0;
    uint8_t at = 0, gen = 0;
    return fat32_stat_gen(path, &cl, &sz, &at, &gen) && !(at & 0x10);
}

// dir + "/" + name into out (FS_PATH_MAX); upper: the name in capitals
PX_LATE4 static int pe_join(const char* dir, const char* name, char* out, int upper) {
    int n = 0;
    for (; dir[n]; n++) { if (n >= FS_PATH_MAX - 2) return 0; out[n] = dir[n]; }
    if (!n || out[n - 1] != '/') out[n++] = '/';
    for (int i = 0; name[i]; i++) {
        if (n >= FS_PATH_MAX - 1) return 0;
        out[n++] = upper ? pe_up(name[i]) : name[i];
    }
    out[n] = 0;
    return 1;
}

// [base, base+size) overlaps a module already placed, or (in a running
// program) a page already mapped
PX_LATE4 static int pe_clash(pectx_t* c, uint64_t base, uint32_t size) {
    for (int k = 0; k < c->n; k++)
        if (base < c->m[k].base + c->m[k].size && c->m[k].base < base + size) return 1;
    if (c->pml4)
        for (uint64_t va = base; va < base + size; va += 4096)
            if (pe_user_pte(c->pml4, va)) return 1;
    return 0;
}

// Reads, checks and lays out one library and finds it a place; it is added
// to c->m (name as the importer spelled it). local: from the program's
// folder (or a path the program gave). 0 on any failure (said on serial).
PX_LATE4 static int pe_add(pectx_t* c, const char* path, const char* name, int local) {
    if (c->n >= PXWIN_MAX_MOD) { pe_say(PX_STRL4("too many libraries; not loaded: "), path); return 0; }
    uint32_t fsize = 0;
    uint8_t* f = pe_read(path, &fsize);
    if (!f) { pe_say(PX_STRL4("library not found: "), path); return 0; }
    appid_t* a = NULL;
    int v = elf_verify_buf(f, fsize, &a);
    int ok = local ? v == 0 && (!c->app || (a && pe_same32(a->idh, c->app->idh)))
                   : v == 0 && a;
    kfree(a);
    if (!ok) {
        kfree(f);
        pe_say(local ? PX_STRL4("library not signed by the program's signer: ")
                     : PX_STRL4("library not signed by a trusted key: "), path);
        return 0;
    }
    pemod_t* m = &c->m[c->n];
    memset(m, 0, sizeof *m);
    if (!pe_layout(m, f, fsize)) { kfree(f); pe_say(PX_STRL4("not a 64-bit Windows library: "), path); return 0; }
    kfree(f);
    uint64_t linked = m->base;
    if (!local) {
        // Proxima's own: linked at their place above 3 GB
        if (m->base < PXWIN_DLL_LOW || m->base + m->size > 0x100000000ULL || pe_clash(c, m->base, m->size)) {
            pe_say(PX_STRL4("library base out of range: "), path);
            kfree(m->img); kfree(m->prot); return 0;
        }
    } else if (m->has_reloc) {
        // a random 64 KB step in 1-2.75 GB where nothing is
        uint64_t room = (0xB0000000ULL - 0x40000000ULL - m->size) / 0x10000ULL;
        uint64_t at = 0;
        for (int t = 0; t < 64 && !at; t++) {
            uint64_t b = 0x40000000ULL + (random_u64() % room) * 0x10000ULL;
            if (!pe_clash(c, b, m->size)) at = b;
        }
        for (uint64_t b = 0x40000000ULL; !at && b + m->size <= 0xB0000000ULL; b += 0x10000ULL)
            if (!pe_clash(c, b, m->size)) at = b;
        if (!at) { pe_say(PX_STRL4("no room for library: "), path); kfree(m->img); kfree(m->prot); return 0; }
        m->base = at;
        if (!pe_relocate(m, linked)) { pe_say(PX_STRL4("bad relocations in "), path); kfree(m->img); kfree(m->prot); return 0; }
    } else if (m->base < 0x10000 || m->base + m->size > 0xB0000000ULL || (m->base + m->size > 0x10000000ULL && m->base < 0x40000000ULL) ||
               pe_clash(c, m->base, m->size)) {
        pe_say(PX_STRL4("can't be placed (fixed base, no relocations): "), path);
        kfree(m->img); kfree(m->prot); return 0;
    }
    int i = 0;
    for (; name[i] && i < 47; i++) m->name[i] = name[i];
    m->name[i] = 0;
    m->local = (uint8_t)local;
    c->n++;
    return 1;
}

// An imported name: loaded already (1), found and added (1), not a file (0),
// or found and refused (-1: the program does not start)
PX_LATE4 static int pe_find_add(pectx_t* c, const char* dll) {
    for (int k = 0; k < c->n; k++) if (dll_same(c->m[k].name, dll)) return 1;
    if (pe_by_name(dll)) return 0;
    for (int i = 0; i < c->nmiss; i++) if (dll_same(c->miss[i], dll)) return 0;
    int n = 0;
    for (; dll[n]; n++) if (dll[n] == '/' || dll[n] == '\\' || dll[n] == ':') return 0;
    if (!n || n > 47 || dll[0] == '.') return 0;
    char path[FS_PATH_MAX];
    if (pe_join(PX_STRL4("/EFI/WIN"), dll, path, 1) && pe_exists(path)) return pe_add(c, path, dll, 0) ? 1 : -1;
    if (c->exe_dir[0] && pe_join(c->exe_dir, dll, path, 0) && pe_exists(path)) return pe_add(c, path, dll, 1) ? 1 : -1;
    if (c->nmiss < 64) {
        for (int i = 0; i <= n; i++) c->miss[c->nmiss][i] = dll[i];
        c->nmiss++;
    }
    return 0;
}

// Every library the program needs, and the ones those need (c->n grows)
PX_LATE4 static int pe_closure(pectx_t* c) {
    for (int k = 0; k < c->n; k++) {
        uint32_t sz, rva = pe_dir(&c->m[k], 1, &sz);
        if (!rva) continue;
        for (uint32_t at = rva; at + 20 <= c->m[k].size; at += 20) {
            const uint8_t* d = c->m[k].img + at;
            uint32_t nm = rd32(d + 12), ft = rd32(d + 16);
            if (!nm && !ft) break;
            const char* dll = pe_str(&c->m[k], nm);
            if (!dll) return 0;
            if (pe_find_add(c, dll) < 0) return 0;
        }
    }
    return 1;
}

// Start order: a library after the ones it imports (depth first), the program last
PX_LATE4 static void pe_order_visit(pectx_t* c, int k, uint8_t* seen, uint8_t* out, int* nout, int depth) {
    if (seen[k] || depth > PXWIN_MAX_MOD) return;
    seen[k] = 1;
    uint32_t sz, rva = pe_dir(&c->m[k], 1, &sz);
    for (uint32_t at = rva; rva && at + 20 <= c->m[k].size; at += 20) {
        const uint8_t* d = c->m[k].img + at;
        uint32_t nm = rd32(d + 12), ft = rd32(d + 16);
        if (!nm && !ft) break;
        const char* dll = pe_str(&c->m[k], nm);
        if (!dll) break;
        for (int j = 0; j < c->n; j++)
            if (j != k && dll_same(c->m[j].name, dll)) { pe_order_visit(c, j, seen, out, nout, depth + 1); break; }
    }
    out[(*nout)++] = (uint8_t)k;
}

// The pages of a library loaded into a running program: code runnable and
// read-only; everything else writable until ntdll has bound the imports
// (PXWIN_SEAL then takes the write bit off what is read-only)
PX_LATE4 static int pe_map_late(uint64_t* pml4, const pemod_t* m) {
    for (uint32_t p = 0; p < m->size / 4096; p++) {
        uint8_t pr = m->prot[p];
        if (!pr) continue;
        if ((pr & 2) && (pr & 4)) { pe_say(PX_STRL4("refused: a page would be both writable and runnable in "), m->name); return 0; }
        void* phys = pmm_alloc_page();
        if (!phys) return 0;
        memcpy((void*)((uint64_t)phys + HHDM_OFFSET), m->img + (uint64_t)p * 4096, 4096);
        vmm_map_page(pml4, m->base + (uint64_t)p * 4096, (uint64_t)phys,
                     PTE_PRESENT | PTE_USER | ((pr & 4) ? 0 : (PTE_WRITE | pte_nx)));
    }
    return 1;
}

// PXWIN_MAP: rsi name or full path, rdx the pxwin_mod_t to fill
PX_LATE4 static long pe_sys_map(process_t* g, uint64_t uname, uint64_t uout) {
    uint64_t* pml4 = (uint64_t*)(g->cr3 + HHDM_OFFSET);
    char name[FS_PATH_MAX];
    int n = 0;
    for (;; n++) {
        if (n >= FS_PATH_MAX - 1 || !pe_ucopy(pml4, uname + (uint64_t)n, &name[n], 1, 0)) return -PX_EINVAL;
        if (!name[n]) break;
    }
    if (!n) return -PX_EINVAL;
    pxwin_mod_t out;
    memset(&out, 0, sizeof out);
    if (!pe_ucopy(pml4, uout, &out, sizeof out, 1)) return -PX_EINVAL;     // writable before any work
    pectx_t* c = (pectx_t*)kmalloc(sizeof(pectx_t));
    if (!c) return -PX_ENOMEM;
    memset(c, 0, sizeof *c);
    c->pml4 = pml4;
    c->app = app_of(g);
    // The program's folder, from the boot block
    char exe[256];
    if (pe_ucopy(pml4, PXWIN_BOOT_VA + offsetof(pxwin_boot_t, exe_path), exe, sizeof exe, 0)) {
        exe[255] = 0;
        int last = -1;
        for (int i = 0; exe[i]; i++) if (exe[i] == '/') last = i;
        for (int i = 0; i < last && i < FS_PATH_MAX - 1; i++) c->exe_dir[i] = exe[i];
        if (last == 0) { c->exe_dir[0] = '/'; c->exe_dir[1] = 0; }
    }
    const char* file = name;
    int bare = 1;
    for (int i = 0; name[i]; i++) if (name[i] == '/') { bare = 0; file = name + i + 1; }
    char path[FS_PATH_MAX];
    int ok = 0;
    uvm_lock(g);
    if (bare && !pe_by_name(name) && name[0] != '.' && n <= 47) {
        if (pe_join(PX_STRL4("/EFI/WIN"), name, path, 1) && pe_exists(path)) ok = pe_add(c, path, name, 0);
        else if (c->exe_dir[0] && pe_join(c->exe_dir, name, path, 0) && pe_exists(path)) ok = pe_add(c, path, name, 1);
    } else if (!bare && name[0] == '/' && *file) {
        ok = pe_exists(name) && pe_add(c, name, file, 1);
    }
    if (ok) ok = pe_map_late(pml4, &c->m[0]);
    uvm_unlock(g);
    long rc = -PX_ENOENT;
    if (ok) {
        pemod_t* m = &c->m[0];
        out.base = m->base;
        out.size = m->size;
        out.entry = m->entry ? m->base + m->entry : 0;
        uint32_t tsz, trva = pe_dir(m, 9, &tsz);
        out.tls_dir = trva && tsz >= 40 ? m->base + trva : 0;
        memcpy(out.name, m->name, sizeof out.name);
        out.pad = m->local;
        rc = pe_ucopy(pml4, uout, &out, sizeof out, 1) ? 0 : -PX_EINVAL;
        write_serial(PX_STRL4("[WIN] loaded library "));
        write_serial(m->name);
        write_serial(PX_STRL4(" at "));
        write_serial_hex(m->base);
        write_serial(PX_STRL4("\n"));
    }
    if (c->n) { kfree(c->m[0].img); kfree(c->m[0].prot); }
    kfree(c);
    return rc;
}

// PXWIN_SEAL: the write bit off the pages of read-only sections of the
// library at base (only ever takes rights away)
PX_LATE4 static long pe_sys_seal(process_t* g, uint64_t base) {
    if ((base & 0xFFFF) || base < 0x40000000ULL || base >= 0x100000000ULL) return -PX_EINVAL;
    uint64_t* pml4 = (uint64_t*)(g->cr3 + HHDM_OFFSET);
    uint8_t* h = (uint8_t*)kmalloc(4096);
    if (!h) return -PX_ENOMEM;
    long rc = -PX_EINVAL;
    if (!pe_ucopy(pml4, base, h, 4096, 0) || h[0] != 'M' || h[1] != 'Z') goto out;
    uint32_t nt = rd32(h + 0x3C);
    if (nt > 4096 - 0x108 || rd32(h + nt) != 0x00004550) goto out;
    uint16_t nsec = rd16(h + nt + 6), ohsize = rd16(h + nt + 20);
    uint32_t sh = nt + 24 + ohsize, isize = rd32(h + nt + 24 + 56);
    if (nsec > 96 || sh + (uint32_t)nsec * 40 > 4096 || !isize || isize > PE_MAX_IMAGE || base + isize > 0x100000000ULL) goto out;
    isize = (isize + 4095) & ~4095u;
    uvm_lock(g);
    for (uint32_t p = 1; p < isize / 4096; p++) {
        uint64_t va = base + (uint64_t)p * 4096;
        uint32_t pr = 0, any = 0;
        for (uint16_t s = 0; s < nsec; s++) {
            const uint8_t* e = h + sh + s * 40u;
            uint32_t vsize = rd32(e + 8), sva = rd32(e + 12), span = vsize ? vsize : rd32(e + 16);
            if (span && va - base >= (sva & ~4095u) && va - base <= ((sva + span - 1) & ~4095u)) {
                any = 1;
                pr |= rd32(e + 36);
            }
        }
        uint64_t* pte = pe_user_pte(pml4, va);
        if (!pte || !any || (pr & SCN_WRITE) || !(*pte & PTE_WRITE)) continue;
        *pte &= ~(uint64_t)PTE_WRITE;
    }
    // the header page too
    uint64_t* pte0 = pe_user_pte(pml4, base);
    if (pte0) *pte0 &= ~(uint64_t)PTE_WRITE;
    uvm_unlock(g);
    smp_tlb_shootdown(g->cr3);
    rc = 0;
out:
    kfree(h);
    return rc;
}

PX_LATE4 process_t* spawn_pe_process(const char* path, const char* cwd) { return spawn_pe_args(path, cwd, NULL); }

// args: the rest of the command line after the program's name (or NULL)
PX_LATE4 process_t* spawn_pe_args(const char* path, const char* cwd, const char* args) {
    const char* name = path;
    for (const char* q = path; *q; q++) if (*q == '/' || *q == '\\') name = q + 1;
    char full[FS_PATH_MAX];
    if (fs_path_join(cwd, path, full, sizeof full) < 0) return NULL;
    uint32_t fsize = 0;
    uint8_t* f = pe_read(full, &fsize);
    if (!f) { pe_say(PX_STRL4("program not found: "), full); return NULL; }

    // Who it is: a Proxima signature (exes have none: unsigned)
    appid_t* app = NULL;
    if (elf_verify_buf(f, fsize, &app) < 0) { pe_say(PX_STRL4("could not start (step 1): "), full); kfree(f); return NULL; }

    pectx_t* c = (pectx_t*)kmalloc(sizeof(pectx_t));
    if (!c) { pe_say(PX_STRL4("could not start (step 2): "), full); kfree(f); kfree(app); return NULL; }
    memset(c, 0, sizeof *c);
    c->thunks = (uint8_t*)kmalloc(PE_THUNK_MAX * 24);
    c->names = (char*)kmalloc(0x70000);
    if (!c->thunks || !c->names) { pe_say(PX_STRL4("could not start (step 3): "), full); kfree(f); kfree(app); pe_free(c); return NULL; }
    memset(c->thunks, 0xCC, PE_THUNK_MAX * 24);

    // Proxima's libraries, then the program
    int ok = pe_load_dll(c, PX_STRL4("/EFI/WIN/NTDLL.DLL"), PX_STRL4("NTDLL.DLL")) &&
             pe_load_dll(c, PX_STRL4("/EFI/WIN/KERNEL32.DLL"), PX_STRL4("KERNEL32.DLL")) &&
             pe_load_dll(c, PX_STRL4("/EFI/WIN/MSVCRT.DLL"), PX_STRL4("MSVCRT.DLL"));
    pemod_t* exe = &c->m[c->n];
    if (ok) {
        memset(exe, 0, sizeof *exe);
        ok = pe_layout(exe, f, fsize);
        if (!ok) pe_say(PX_STRL4("not a 64-bit Windows program: "), full);
    }
    kfree(f);
    if (!ok) { pe_say(PX_STRL4("could not start (step 4): "), full); kfree(app); pe_free(c); return NULL; }
    exe->is_exe = 1;
    int nl = 0;
    for (; name[nl] && nl < 47; nl++) exe->name[nl] = name[nl];
    exe->name[nl] = 0;
    c->n++;
    uint64_t linked = exe->base;
    if (exe->has_reloc) {
        exe->base = 0x40000000ULL + (random_u64() % ((0xB0000000ULL - 0x40000000ULL - exe->size) / 0x10000ULL)) * 0x10000ULL;
        if (!pe_relocate(exe, linked)) { pe_say(PX_STRL4("bad relocations in "), full); kfree(app); pe_free(c); return NULL; }
    } else if (exe->base < 0x10000 || exe->base > 0x10000000ULL || exe->base + exe->size > 0x10000000ULL) {
        // Fixed (no relocations) and outside the 64 KB-256 MB room: it can't go where it wants
        pe_say(PX_STRL4("can't be placed (fixed base, no relocations): "), full);
        kfree(app); pe_free(c); return NULL;
    }
    // Stage 67: the libraries it needs beyond Proxima's three (its folder, /EFI/WIN)
    c->app = app;
    {
        int last = -1;
        for (int i = 0; full[i]; i++) if (full[i] == '/') last = i;
        for (int i = 0; i < last; i++) c->exe_dir[i] = full[i];
        if (last == 0) { c->exe_dir[0] = '/'; c->exe_dir[1] = 0; }
    }
    if (!pe_closure(c)) { pe_say(PX_STRL4("could not start (a library was refused): "), full); kfree(app); pe_free(c); return NULL; }
    // ntdll's stub for missing imports, then every module bound (libraries too)
    c->missing_fn = pe_export(c, &c->m[0], PX_STRL4("PxMissingImport"), 0, 0);
    for (int k = 0; k < c->n; k++)
        if (!pe_bind(c, &c->m[k])) { pe_say(PX_STRL4("bad import table in "), c->m[k].name); kfree(app); pe_free(c); return NULL; }

    uint64_t pml4_phys = create_process_pml4();
    if (!pml4_phys) { pe_say(PX_STRL4("could not start (step 5): "), full); kfree(app); pe_free(c); return NULL; }
    uint64_t* pml4 = (uint64_t*)(pml4_phys + HHDM_OFFSET);
    for (int k = 0; k < c->n; k++)
        if (!pe_map(pml4, &c->m[k])) { pe_say(PX_STRL4("could not start (step 6): "), full); kfree(app); pe_free(c); return NULL; }

    // Stubs (runnable), their names, the boot block, PEB and TEB
    uint64_t ro = PTE_PRESENT | PTE_USER | pte_nx, rw = ro | PTE_WRITE;
    if (c->nthunk) {
        int tp = (int)((c->nthunk * 24u + 4095) / 4096), np = (int)((c->names_len + 4095) / 4096);
        for (int i = 0; i < tp; i++) {
            void* phys = pmm_alloc_page();
            if (!phys) { pe_say(PX_STRL4("could not start (step 7): "), full); kfree(app); pe_free(c); return NULL; }
            memcpy((void*)((uint64_t)phys + HHDM_OFFSET), c->thunks + i * 4096, 4096);
            vmm_map_page(pml4, PXWIN_THUNK_VA + (uint64_t)i * 4096, (uint64_t)phys, PTE_PRESENT | PTE_USER);
        }
        for (int i = 0; i < np; i++) {
            void* phys = pmm_alloc_zeroed();
            if (!phys) { pe_say(PX_STRL4("could not start (step 8): "), full); kfree(app); pe_free(c); return NULL; }
            uint32_t n = c->names_len - (uint32_t)i * 4096;
            memcpy((void*)((uint64_t)phys + HHDM_OFFSET), c->names + i * 4096, n > 4096 ? 4096 : n);
            vmm_map_page(pml4, PXWIN_NAMES_VA + (uint64_t)i * 4096, (uint64_t)phys, ro);
        }
    }
    uint8_t* peb = pe_pages(pml4, PE_PEB_VA, 1, rw);
    uint8_t* teb0 = pe_pages(pml4, PE_TEB_VA, 1, rw);
    uint8_t* teb1 = pe_pages(pml4, PE_TEB_VA + 4096, 1, rw);
    uint8_t* boot0 = pe_pages(pml4, PXWIN_BOOT_VA, 1, ro);   // two pages (stage 67): filled from bootp below
    uint8_t* boot1 = pe_pages(pml4, PXWIN_BOOT_VA + 4096, 1, ro);
    uint8_t* bootp = (uint8_t*)kmalloc(8192);
    if (!peb || !teb0 || !teb1 || !boot0 || !boot1 || !bootp) { pe_say(PX_STRL4("could not start (step 9): "), full); kfree(bootp); kfree(app); pe_free(c); return NULL; }
    memset(bootp, 0, 8192);
    (void)teb1;
    uint64_t tpp = __atomic_load_n(&time_page_phys, __ATOMIC_ACQUIRE);
    if (tpp) vmm_map_page(pml4, TIME_PAGE_VIRT_PE, tpp, PTE_PRESENT | PTE_USER | PTE_SHARED | pte_nx);

    // The process
    process_t* proc = (process_t*)kmalloc(sizeof(process_t));
    if (!proc) { pe_say(PX_STRL4("could not start (step 10): "), full); kfree(bootp); kfree(app); pe_free(c); return NULL; }
    char pname[13];
    int pn = 0;
    for (int i = 0; name[i] && name[i] != '.' && pn < 12; i++) pname[pn++] = name[i];
    pname[pn] = 0;
    sched_init_process(proc, pname);
    int cl = 0;
    if (cwd) for (; cwd[cl] && cl < FS_PATH_MAX - 1; cl++) proc->cwd[cl] = cwd[cl];
    proc->cwd[cl] = 0;
    proc->cr3 = pml4_phys;
    proc->exe_fc = NULL;
    proc->win = 1;
    proc->anon_next = UVM_BASE + (random_u64() & 0x3FFFFULL) * 0x200000ULL;
    proc->map_next = 0x10000000ULL + (random_u64() & 0xFFFFULL) * 4096;
    proc->fs_base = PE_TEB_VA;

    // Its first thread's stack (anonymous memory, filled on first touch)
    uvm_lock(proc);
    long stk = uvm_map(proc, 0, PE_STACK, UVM_WRITE | UVM_SMALL);
    uvm_unlock(proc);
    if (stk < 0) { pe_say(PX_STRL4("could not start (step 11): "), full); kfree(bootp); kfree(proc); kfree(app); pe_free(c); return NULL; }
    uint64_t stack_top = (uint64_t)stk + PE_STACK;

    // TEB: NT_TIB (stack base and limit, Self), client id, PEB.
    // PEB: ImageBaseAddress. ntdll fills in the rest.
    uint64_t v;
    v = stack_top;               memcpy(teb0 + 0x08, &v, 8);
    v = (uint64_t)stk;           memcpy(teb0 + 0x10, &v, 8);
    v = PE_TEB_VA;               memcpy(teb0 + 0x30, &v, 8);
    v = (uint64_t)proc->id;      memcpy(teb0 + 0x40, &v, 8);
    memcpy(teb0 + 0x48, &v, 8);
    v = PE_PEB_VA;               memcpy(teb0 + 0x60, &v, 8);
    v = exe->base;               memcpy(peb + 0x10, &v, 8);

    pxwin_boot_t* b = (pxwin_boot_t*)bootp;
    b->magic = PXWIN_MAGIC;
    b->peb = PE_PEB_VA;
    b->teb = PE_TEB_VA;
    b->stack_base = stack_top;
    b->stack_limit = (uint64_t)stk;
    b->missing = c->nthunk;
    // Libraries first, each after the ones it imports, the program last
    uint8_t seen[PXWIN_MAX_MOD], order[PXWIN_MAX_MOD];
    int nord = 0;
    memset(seen, 0, sizeof seen);
    for (int k = 0; k < c->n; k++) pe_order_visit(c, k, seen, order, &nord, 0);
    for (int oi = 0; oi < nord; oi++) {
        pemod_t* m = &c->m[order[oi]];
        pxwin_mod_t* o = &b->mod[b->nmods++];
        o->base = m->base;
        o->size = m->size;
        o->entry = m->entry ? m->base + m->entry : 0;
        uint32_t tsz, trva = pe_dir(m, 9, &tsz);
        o->tls_dir = trva && tsz >= 40 ? m->base + trva : 0;
        o->is_exe = m->is_exe;
        o->pad = m->local;                     // 1: from the program's folder
        memcpy(o->name, m->name, sizeof o->name);
    }
    int k = 0;
    for (const char* q = name; *q && k < (int)sizeof b->cmdline - 1; q++) b->cmdline[k++] = *q;
    if (args && *args && k < (int)sizeof b->cmdline - 2) {
        b->cmdline[k++] = ' ';
        for (const char* q = args; *q && k < (int)sizeof b->cmdline - 1; q++) b->cmdline[k++] = *q;
    }
    b->cmdline[k] = 0;
    for (k = 0; full[k] && k < (int)sizeof b->exe_path - 1; k++) b->exe_path[k] = full[k];
    b->exe_path[k] = 0;
    uint64_t ntdll_entry = c->m[0].entry ? c->m[0].base + c->m[0].entry : 0;
    uint64_t exe_base = b->nmods ? b->mod[b->nmods - 1].base : 0;
    memcpy(boot0, bootp, 4096);
    memcpy(boot1, bootp + 4096, 4096);
    kfree(bootp);
    pe_free(c);
    if (!ntdll_entry) { pe_say(PX_STRL4("could not start (step 12): "), full); kfree(proc); kfree(app); return NULL; }

    proc->kernel_stack = kstack_alloc();
    if (!proc->kernel_stack) { pe_say(PX_STRL4("could not start (step 13): "), full); kfree(proc); kfree(app); return NULL; }
    if (app) {
        if (app_attach(proc, app) < 0) { pe_say(PX_STRL4("could not start (step 14): "), full); kstack_free(proc->kernel_stack); kfree(proc); return NULL; }
        kstack_set_owner(proc->kernel_stack, proc);
    }
    uint8_t* kstack_top = (uint8_t*)proc->kernel_stack + KERNEL_STACK_SIZE;
    struct regs* r = (struct regs*)(kstack_top - sizeof(struct regs));
    memset(r, 0, sizeof(struct regs));
    r->ss = 0x1B;
    r->rsp = stack_top - 0x28;                 // as just after a call, with 32 bytes of home space
    r->rflags = 0x202;
    r->cs = 0x23;
    r->rip = ntdll_entry;
    r->rcx = PXWIN_BOOT_VA;                    // ntdll's entry point (MS x64: first argument in RCX)
    proc->rsp = (uint64_t)r;
    write_serial(PX_STRL4("[WIN] loaded "));
    write_serial(full);
    write_serial(PX_STRL4(" at "));
    write_serial_hex(exe_base);
    write_serial(PX_STRL4("\n"));
    (void)pe_user_page;
    return proc;
}

// A name ending in .exe (any case)
PX_LATE4 int pe_is_exe(const char* path) {
    int n = 0;
    while (path[n]) n++;
    return n > 4 && path[n - 4] == '.' && pe_up(path[n - 3]) == 'E' && pe_up(path[n - 2]) == 'X' && pe_up(path[n - 1]) == 'E';
}

// --- Threads: GS (schedule) and SYS_WIN ------------------------------------------

PX_BSS_LATE12 static uint64_t gs_user[64];   // per core: the user GS base it has now

// schedule's thread pointer switch (only when the FS base changes): FS, and
// for a Windows thread GS too (its TEB), back to 0 for others
PX_LATE4 void fs_switch_late(struct cpu* c, process_t* next) {
    wrmsr(0xC0000100, next->fs_base);
    c->fs_live = next->fs_base;
    uint64_t g = proc_group(next)->win ? next->fs_base : 0;
    int i = c->index & 63;
    if (gs_user[i] != g) {
        wrmsr(0xC0000102, g);           // KERNEL_GS_BASE: the user's GS after swapgs
        gs_user[i] = g;
    }
}

PX_LATE4 long sys_win(struct regs* r) {
    process_t* me = current_process;
    if (!me || !proc_group(me)->win) return -1;
    uint64_t op = r->rdi;
    if (op == PXWIN_SET_TEB) {
        uint64_t v = r->rsi;
        if (v >= 0x00007FFFFFFFF000ULL) return -PX_EINVAL;
        me->fs_base = v;
        struct cpu* c = this_cpu();
        wrmsr(0xC0000100, v);
        c->fs_live = v;
        wrmsr(0xC0000102, v);
        gs_user[c->index & 63] = v;
        return 0;
    }
    // (an empty asm between the tests keeps the compiler from making a jump table:
    // it would go into .rodata ahead of older tables and move them)
    __asm__ volatile("" : "+r"(op));
    if (op == PXWIN_MAP) return pe_sys_map(proc_group(me), r->rsi, r->rdx);
    __asm__ volatile("" : "+r"(op));
    if (op == PXWIN_SEAL) return pe_sys_seal(proc_group(me), r->rsi);
    __asm__ volatile("" : "+r"(op));
    if (op == PXWIN_EXIT) {
        write_serial(PX_STRL4("[WIN] "));
        write_serial(proc_group(me)->name);
        write_serial(PX_STRL4(" exit code "));
        write_serial_hex(r->rsi & 0xFFFFFFFFULL);
        write_serial(PX_STRL4("\n"));
        handle_win_code(proc_group(me), (uint32_t)r->rsi);
        return 0;
    }
    __asm__ volatile("" : "+r"(op));
    if (op == PXWIN_CODE) return handle_win_code_of(proc_group(me), (long)r->rsi);
    return -PX_EINVAL;
}
