#include <stdint.h>
#include <stddef.h>
#include "serial.h"
#include "kstring.h"
#include "mm.h"
#include "fat32.h"
#include "fcrypt.h"
#include "fatname.h"
#include "idt.h"
#include "sched.h"
#include "fcache.h"
#include "smp.h"
#include "cpu.h"
#include "px_cold.h"
#include "terminal.h"
#include "harden.h"
#include "random.h"
#include "kstack.h"
#include "uvm.h"
#include "app.h"

// --- ELF64 Structures ---
#define EI_NIDENT 16
#define PT_LOAD 1
#define PT_NOTE 4

typedef struct {
    uint8_t  e_ident[EI_NIDENT];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint64_t e_entry;
    uint64_t e_phoff;
    uint64_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} Elf64_Ehdr;

typedef struct {
    uint32_t p_type;
    uint32_t p_flags;
    uint64_t p_offset;
    uint64_t p_vaddr;
    uint64_t p_paddr;
    uint64_t p_filesz;
    uint64_t p_memsz;
    uint64_t p_align;
} Elf64_Phdr;


#define PF_X 1
#define PF_W 2
// The main thread's stack sits at the top of user memory (one unmapped page
// above it), so programs can load up to the shared time page
#define USER_STACK_TOP   0x00007FFFFFFFF000ULL   // stack grows down from here
#define USER_STACK_PAGES 32                       // 128 KB
#define ELF_LOAD_TOP     0x100000000ULL           // programs live below 4 GB (UVM_BASE)
#define MAP_RANDOM_BASE  0x10000000ULL            // = MAP_BASE in syscall/syscall.c

// Aux vector keys a C library reads at startup (same numbers as Linux)
#define AT_NULL   0
#define AT_PHDR   3
#define AT_PHENT  4
#define AT_PHNUM  5
#define AT_PAGESZ 6
#define AT_ENTRY  9
#define AT_RANDOM 25

// Where the bytes come from: the shared file cache, or (only when the cache
// is full) a private copy of the file
typedef struct {
    const fcache_file_t* fc;
    uint8_t* buf;
    uint32_t size;
    const appid_t* app;     // stage 46: its signature, when it has a hash per page
    uint8_t* known;         // pages already found good (one bit each), or NULL
    int lazy;               // shared pages checked on first touch (big programs only)
} elf_src_t;

__attribute__((always_inline)) static inline int src_copy(const elf_src_t* s, uint64_t off, void* dst, uint64_t len) {
    if (off > s->size || len > s->size - off) return 0;
    if (s->fc) return fcache_copy(s->fc, (uint32_t)off, dst, (uint32_t)len) == len;
    memcpy(dst, s->buf + off, len);
    return 1;
}

// The page table entry for virt, making the tables on the way if needed
__attribute__((always_inline)) static inline uint64_t* pte_for(uint64_t* pml4, uint64_t virt) {
    uint64_t* pdpt = vmm_get_next_level(pml4, (virt >> 39) & 0x1FF, 1);
    uint64_t* pd = pdpt ? vmm_get_next_level(pdpt, (virt >> 30) & 0x1FF, 1) : NULL;
    uint64_t* pt = pd ? vmm_get_next_level(pd, (virt >> 21) & 0x1FF, 1) : NULL;
    return pt ? &pt[(virt >> 12) & 0x1FF] : NULL;
}

#define PTE_ADDR 0x000FFFFFFFFFF000ULL

// Stage 46, programs with a hash per page (appsig.h version 2): the pages
// the loader reads or copies are checked before use. Shared read-only pages
// are not: they get a "not present" entry carrying the file page number
// (PTE_LAZY | PTE_SHARED) and are checked on the program's first touch
// (app_exe_fault), unless an earlier start already found them good.
PX_SIDE static int app_read_src(void* ctx, uint64_t off, void* dst, uint64_t len) {
    return src_copy((const elf_src_t*)ctx, off, dst, len);
}
static inline int src_paged(const elf_src_t* s) { return s->app && s->app->pages; }
static inline int src_known(const elf_src_t* s, uint64_t idx) {
    return s->known && idx < s->app->pages && (s->known[idx / 8] >> (idx % 8)) & 1;
}
PX_SIDE static int src_check_page(elf_src_t* s, uint64_t idx) {
    if (!src_paged(s)) return 1;
    if (src_known(s, idx)) return 1;
    if (idx >= s->app->pages) return 0;                  // not program bytes
    const uint8_t* p = s->fc ? (const uint8_t*)(s->fc->phys[idx] + HHDM_OFFSET)
                             : s->buf + idx * 4096;
    if (!app_page_verify(s->fc, app_read_src, s, s->app, (uint32_t)idx, p)) return 0;
    if (s->known) s->known[idx / 8] |= (uint8_t)(1u << (idx % 8));
    return 1;
}
// A program of up to this many pages is checked whole at start, as in stage
// 44: hashing 2 MB once costs less than a page fault per page, and the first
// call of each function then costs nothing extra (cmp times such calls).
// Bigger programs mostly use a part of themselves (vkdemo, 11 MB: 27%).
#define LAZY_MIN_PAGES 512
// Every page holding bytes [off, off+len) of the file
PX_SIDE static int src_check(elf_src_t* s, uint64_t off, uint64_t len) {
    if (!src_paged(s) || len == 0) return 1;
    for (uint64_t i = off / 4096; i <= (off + len - 1) / 4096; i++)
        if (!src_check_page(s, i)) return 0;
    return 1;
}
#define PTE_EXE_LAZY (PTE_LAZY | PTE_SHARED | PTE_USER)
static inline int exe_lazy(uint64_t e) {
    return !(e & PTE_PRESENT) && (e & PTE_EXE_LAZY) == PTE_EXE_LAZY;
}

// Put one page of one segment in place. Read-only pages whose bytes are the
// file's own bytes are not copied at all: the program maps the file cache's
// page (Zero-copy Hop), and every copy of the program shares it. A page that
// is writable, or holds zero fill, or is shared by two segments that
// disagree, gets a private page of its own. A page that two segments share
// is filled once, not allocated twice.
// always_inline: its one caller is spawn_elf_process, which took it in up to
// stage 43; outlined, it landed at the end of .text and moved .rodata on
__attribute__((always_inline)) static inline int load_page(uint64_t* pml4, elf_src_t* src, const Elf64_Phdr* ph, uint64_t v) {
    uint64_t* pte = pte_for(pml4, v);
    if (!pte) return 0;
    if (exe_lazy(*pte)) {   // a second segment in a page left for later: check and map it now
        uint64_t idx = (*pte & PTE_ADDR) >> 12;
        if (idx >= src->fc->npages || !src_check_page(src, idx)) return 0;
        *pte = src->fc->phys[idx] | PTE_PRESENT | PTE_USER | PTE_SHARED | (*pte & PTE_NX);
    }
    int writable = (ph->p_flags & PF_W) != 0;
    // Runnable only where a runnable segment lies (NX elsewhere)
    uint64_t nx = (*pte & PTE_PRESENT) ? (*pte & PTE_NX) : pte_nx;
    if (ph->p_flags & PF_X) nx = 0;
    int shareable = src->fc && !writable && ph->p_filesz == ph->p_memsz &&
                    ((ph->p_vaddr ^ ph->p_offset) & 0xFFF) == 0;
    // (offset and address agree modulo the page, so this is page aligned)
    uint64_t file_page = (ph->p_offset + v - ph->p_vaddr) / 4096;

    if (shareable && file_page < src->fc->npages) {
        uint64_t phys = src->fc->phys[file_page];
        if (!(*pte & PTE_PRESENT)) {
            if (src->lazy && !src_known(src, file_page)) {
                *pte = (file_page << 12) | PTE_EXE_LAZY | nx;   // checked on first touch
                return 1;
            }
            if (!src_check_page(src, file_page)) return 0;
            *pte = phys | PTE_PRESENT | PTE_USER | PTE_SHARED | nx;
            return 1;
        }
        if ((*pte & PTE_SHARED) && (*pte & PTE_ADDR) == phys) {
            *pte = (*pte & ~PTE_NX) | nx;
            return 1;
        }
    }

    // Private page: make one, or turn a shared one into a copy of it
    uint8_t* page;
    if (!(*pte & PTE_PRESENT) || (*pte & PTE_SHARED)) {
        int copy = (*pte & PTE_PRESENT) != 0;
        void* phys = copy ? pmm_alloc_page() : pmm_alloc_zeroed();
        if (!phys) return 0;
        page = (uint8_t*)((uint64_t)phys + HHDM_OFFSET);
        if (copy) memcpy(page, (void*)((*pte & PTE_ADDR) + HHDM_OFFSET), 4096);
        *pte = (uint64_t)phys | PTE_PRESENT | PTE_USER | nx;
    } else {
        page = (uint8_t*)((*pte & PTE_ADDR) + HHDM_OFFSET);
        *pte = (*pte & ~PTE_NX) | nx;
    }
    if (writable) *pte |= PTE_WRITE;
    if (pte_nx && (*pte & PTE_WRITE) && !(*pte & PTE_NX)) {   // W^X
        write_serial(PX_STR("[ELF] refused: a page would be both writable and runnable\n"));
        return 0;
    }

    // This segment's bytes in this page: file bytes, then zero fill
    uint64_t lo = v > ph->p_vaddr ? v : ph->p_vaddr;
    uint64_t mem_end = ph->p_vaddr + ph->p_memsz;
    uint64_t file_end = ph->p_vaddr + ph->p_filesz;
    uint64_t hi = v + 4096 < mem_end ? v + 4096 : mem_end;
    uint64_t fhi = v + 4096 < file_end ? v + 4096 : file_end;
    if (lo < hi) memset(page + (lo - v), 0, hi - lo);
    if (lo < fhi && (!src_check(src, ph->p_offset + (lo - ph->p_vaddr), fhi - lo) ||
                     !src_copy(src, ph->p_offset + (lo - ph->p_vaddr), page + (lo - v), fhi - lo)))
        return 0;
    return 1;
}

static inline uint64_t elf_rdtsc(void) {
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

// A program built for a CPU level (make CPU=...) carries a note: owner
// "Proxima", type 1, four bytes with the level (2, 3 or 4). Returns the level
// it asks for, 1 when it carries none.
#define ISA_NOTE_TYPE 1
// Kept out of the hot code (PX_COLD, see px_cold.h), so adding them moves no
// system call path to a new address
PX_COLD static int name_is_proxima(const uint8_t* p) {
    static const char want[8] __attribute__((section(".rodata.px"))) = "Proxima";
    for (int i = 0; i < 8; i++) if (p[i] != (uint8_t)want[i]) return 0;
    return 1;
}
PX_COLD static int needed_isa_level(const elf_src_t* src, const Elf64_Phdr* phdr, int n) {
    int need = 1;
    for (int i = 0; i < n; i++) {
        if (phdr[i].p_type != PT_NOTE || phdr[i].p_filesz > 256) continue;
        uint8_t buf[256];
        if (!src_copy(src, phdr[i].p_offset, buf, phdr[i].p_filesz)) continue;
        uint64_t at = 0, len = phdr[i].p_filesz;
        while (at + 12 <= len) {
            uint32_t namesz, descsz, type;
            memcpy(&namesz, buf + at, 4);
            memcpy(&descsz, buf + at + 4, 4);
            memcpy(&type, buf + at + 8, 4);
            uint64_t name_at = at + 12, desc_at = name_at + ((namesz + 3) & ~3u);
            uint64_t next = desc_at + ((descsz + 3) & ~3u);
            if (next > len) break;
            if (namesz == 8 && name_is_proxima(buf + name_at) &&
                type == ISA_NOTE_TYPE && descsz == 4) {
                uint32_t lvl;
                memcpy(&lvl, buf + desc_at, 4);
                if ((int)lvl > need) need = (int)lvl;
            }
            at = next;
        }
    }
    return need;
}

// Refuses (returns 1, and lets go of src) a program built for a newer CPU
// than this one, rather than let it stop on its first instruction this CPU
// lacks. The reason goes
// to the terminal (the shell then adds "Failed to load program.") and to
// serial; the shell's own code stays as it was, so nothing hot moves.
PX_COLD static int isa_refused(const elf_src_t* src, const Elf64_Phdr* phdr, int n) {
    int need = needed_isa_level(src, phdr, n);
    if (need <= 1 || need <= cpu_isa_level()) return 0;
    if (need == 2) terminal_puts(PX_STR("This program needs an x86-64-v2 CPU (SSE4.2, POPCNT).\n"));
    else if (need == 3) terminal_puts(PX_STR("This program needs an x86-64-v3 CPU (AVX2, FMA, BMI2).\n"));
    else terminal_puts(PX_STR("This program needs an x86-64-v4 CPU (AVX-512).\n"));
    write_serial(PX_STR("[ELF] Refused: built for x86-64 level "));
    write_serial_hex((uint64_t)need);
    write_serial(PX_STR(", this CPU gives programs level "));
    write_serial_hex((uint64_t)cpu_isa_level());
    write_serial("\n");
    kfree(src->buf);
    fcache_put(src->fc);
    return 1;
}

// Stage 37 made spawn_elf_process 48 bytes shorter (its serial log line went
// to log_loaded). This filler, listed right after it in kernel/layout.order,
// keeps the scheduler and system call code after it where stage 36 had it:
// under QEMU the cmp open+read item moves by about 5% with that placement.
// Change the size together with spawn_elf_process (tools/kernel_layout.sh).
__attribute__((naked, used, section(".text.elf_loader_pad"))) static void elf_loader_pad(void) {
    __asm__ volatile(".fill 4736, 1, 0xcc");   // + 4704 where spawn_elf_process was (stage 41: PX_SIDE); stage 58: -16 for sched_add
}

// The line in the serial log for each program started (taken out of
// spawn_elf_process in stage 37, so the CPU check could go in without the
// loader growing and moving the code after it)
PX_COLD static void log_loaded(const char* full, uint64_t entry, uint64_t t_start) {
    write_serial("[ELF] Successfully loaded ");
    write_serial(full);
    write_serial(" at entry point ");
    write_serial_hex(entry);
    write_serial(" in cycles ");
    write_serial_hex(elf_rdtsc() - t_start);
    write_serial("\n");
}

// Stage 66: the loader's body moved to the cold code after stage 65's
// (.pxl_text3) so that a Windows program (.exe) can take its own way; this
// stub keeps spawn_elf_process's size and place
PX_LATE4 static process_t* spawn_elf_body(const char* path, const char* cwd);
PX_SIDE process_t* spawn_elf_process(const char* path, const char* cwd) {
    PX_FILL(5463);
    if (pe_is_exe(path)) return spawn_pe_process(path, cwd);
    return spawn_elf_body(path, cwd);
}

PX_LATE4 static process_t* spawn_elf_body(const char* path, const char* cwd) {
    uint64_t t_start = elf_rdtsc();
    // Its name is the last part of the path
    const char* name = path;
    for (const char* q = path; *q; q++) if (*q == '/' || *q == '\\') name = q + 1;
    uint32_t cluster = 0;
    uint32_t size = 0;
    
    // Find ELF file on FAT32
    uint8_t attr = 0, gen = 0;
    char full[FS_PATH_MAX];
    if (fs_path_join(cwd, path, full, sizeof full) < 0 ||
        !fat32_stat_gen(full, &cluster, &size, &attr, &gen)) {
        write_serial("[ELF] Failed to find ELF file\n");
        return NULL;
    }

    // The program keeps its reference to the cached file for as long as it
    // runs (its read-only pages are the cache's own pages)
    elf_src_t src = { .fc = fcache_get(cluster, size, gen), .buf = NULL, .size = size };
    if (!src.fc) {
        src.buf = (uint8_t*)kmalloc(size);
        if (!src.buf || fcrypt_read_file(cluster, size, src.buf) != size) {
            write_serial("[ELF] Failed to read ELF file\n");
            kfree(src.buf);
            return NULL;
        }
    }

    // Validate ELF Header
    Elf64_Ehdr eh;
    Elf64_Ehdr* ehdr = &eh;
    if (!src_copy(&src, 0, &eh, sizeof eh) ||
        eh.e_ident[0] != 0x7F || eh.e_ident[1] != 'E' ||
        eh.e_ident[2] != 'L' || eh.e_ident[3] != 'F') {
        write_serial("[ELF] Invalid ELF Magic\n");
        kfree(src.buf);
        fcache_put(src.fc);
        return NULL;
    }
    if (eh.e_ident[4] != 2 || eh.e_machine != 62 ||        // ELFCLASS64, x86_64
        eh.e_phentsize != sizeof(Elf64_Phdr) || eh.e_phnum > 16) {
        write_serial("[ELF] Not a 64-bit x86_64 ELF this loader takes\n");
        kfree(src.buf);
        fcache_put(src.fc);
        return NULL;
    }
    Elf64_Phdr phdr[16];
    if (!src_copy(&src, eh.e_phoff, phdr, (uint64_t)eh.e_phnum * sizeof(Elf64_Phdr))) {
        write_serial("[ELF] Bad program headers\n");
        kfree(src.buf);
        fcache_put(src.fc);
        return NULL;
    }
    // Built for a newer CPU than this one: refuse here with a reason, rather
    // than let it stop on its first instruction this CPU lacks
    if (isa_refused(&src, phdr, eh.e_phnum)) return NULL;   // (it lets go of src)
    // Stage 44: who it is (signature block at the end of the file, app.h).
    // A broken signature means it does not run at all.
    appid_t* app = NULL;
    if (app_verify(app_read_src, &src, size, src.fc, &app) < 0) {
        kfree(src.buf);
        fcache_put(src.fc);
        return NULL;
    }
    // Stage 46: with a hash per page, the header and program header bytes
    // read above are checked now (the rest page by page as it is used)
    src.app = app;
    if (!src_check(&src, 0, sizeof eh) ||
        !src_check(&src, eh.e_phoff, (uint64_t)eh.e_phnum * sizeof(Elf64_Phdr))) {
        write_serial(PX_STR("[ELF] Headers changed after signing\n"));
        kfree(src.buf);
        kfree(app);
        fcache_put(src.fc);
        return NULL;
    }
    // ASLR for position-independent programs (static-pie, linked at 0): the
    // whole image moves to a random 64 KB step in 1-3 GB, out of the way of
    // mapped files (256 MB-1 GB) and memory blocks (above 4 GB). The C
    // library's start code applies the image's own relocations.
    if (eh.e_type == 3) {
        uint64_t bias = 0x40000000ULL + (random_u64() & 0x7FFFULL) * 0x10000ULL;
        for (int i = 0; i < eh.e_phnum; i++) phdr[i].p_vaddr += bias;
        eh.e_entry += bias;
    }

    // Create new process PML4 page tables
    uint64_t pml4_phys = create_process_pml4();
    if (!pml4_phys) {
        write_serial("[ELF] Failed to create process PML4\n");
        kfree(src.buf);
        kfree(app);
        fcache_put(src.fc);
        return NULL;
    }
    uint64_t* pml4 = (uint64_t*)(pml4_phys + HHDM_OFFSET);
    if (src_paged(&src)) {
        src.known = app_pages_known(src.fc, app);
        src.lazy = src.fc && app->pages > LAZY_MIN_PAGES;
    }

    for (int i = 0; i < eh.e_phnum; i++) {
        const Elf64_Phdr* ph = &phdr[i];
        if (ph->p_type != PT_LOAD || ph->p_memsz == 0) continue;
        if (ph->p_filesz > ph->p_memsz || ph->p_vaddr < 0x1000 ||
            ph->p_memsz > ELF_LOAD_TOP || ph->p_vaddr > ELF_LOAD_TOP - ph->p_memsz) {
            write_serial("[ELF] Segment out of range\n");
            kfree(src.known);
            kfree(src.buf);
            kfree(app);
        fcache_put(src.fc);
            return NULL;   // (the half-built page tables are small; left as is)
        }
        uint64_t start = ph->p_vaddr & ~0xFFFULL;
        uint64_t end = (ph->p_vaddr + ph->p_memsz + 4095) & ~0xFFFULL;
        for (uint64_t v = start; v < end; v += 4096) {
            if (!load_page(pml4, &src, ph, v)) {
                write_serial("[ELF] Failed to load a page\n");
                kfree(src.known);
                kfree(src.buf);
                kfree(app);
        fcache_put(src.fc);
                return NULL;
            }
        }
    }
    kfree(src.buf);
    src.buf = NULL;
    kfree(src.known);
    src.known = NULL;

    // User stack: USER_STACK_PAGES pages below a top picked at random in the
    // 4 GB under USER_STACK_TOP (ASLR; the time page sits below that range)
    uint64_t stack_top = USER_STACK_TOP - (random_u64() % 0xFF000ULL) * 4096;
    uint8_t* top_page = NULL;
    for (int i = 1; i <= USER_STACK_PAGES; i++) {
        void* sp = pmm_alloc_zeroed();
        if (!sp) { kfree(app); fcache_put(src.fc); return NULL; }
        if (i == 1) top_page = (uint8_t*)((uint64_t)sp + HHDM_OFFSET);
        vmm_map_page(pml4, stack_top - (uint64_t)i * 4096, (uint64_t)sp,
                     PTE_PRESENT | PTE_WRITE | PTE_USER | pte_nx);
    }

    // What the program finds on its stack, as on other x86-64 systems:
    // argc, argv[], NULL, envp[] (empty), NULL, aux vector. At the top of
    // the page: the program's name and 16 random bytes. RSP is left at
    // 8 mod 16 (as just after a call), so _start written in C still lines
    // up; a C library's crt1 aligns for itself.
    uint64_t phdr_va = 0;
    for (int i = 0; i < eh.e_phnum; i++)
        if (phdr[i].p_type == PT_LOAD && eh.e_phoff >= phdr[i].p_offset &&
            eh.e_phoff - phdr[i].p_offset < phdr[i].p_filesz)
            phdr_va = phdr[i].p_vaddr + (eh.e_phoff - phdr[i].p_offset);
    uint64_t page_va = stack_top - 4096;
    uint32_t off = 4096 - 16;                      // random bytes
    uint64_t rnd_va = page_va + off;
    random_bytes(top_page + off, 16);              // the C library's canary and seed
    char argv0[64];
    int an = 0;
    for (int i = 0; name[i] && an < 63; i++) argv0[an++] = name[i];
    argv0[an++] = 0;
    off -= (uint32_t)an;
    memcpy(top_page + off, argv0, (size_t)an);
    uint64_t argv0_va = page_va + off;
    uint64_t words[] = {
        1, argv0_va, 0,                            // argc, argv[0], end of argv
        0,                                         // end of envp
        AT_PHDR, phdr_va, AT_PHENT, sizeof(Elf64_Phdr), AT_PHNUM, eh.e_phnum,
        AT_PAGESZ, 4096, AT_ENTRY, eh.e_entry, AT_RANDOM, rnd_va, AT_NULL, 0,
    };
    off = (off - (uint32_t)sizeof words) & ~15U;
    off -= 8;                                      // 8 mod 16
    memcpy(top_page + off, words, sizeof words);
    uint64_t user_rsp = page_va + off;
    uint64_t tpp = __atomic_load_n(&time_page_phys, __ATOMIC_ACQUIRE);
    if (tpp) vmm_map_page(pml4, TIME_PAGE_VIRT, tpp, PTE_PRESENT | PTE_USER | PTE_SHARED | pte_nx);
    uint8_t* elf_buf = NULL;

    // Create process control block (PCB)
    process_t* proc = (process_t*)kmalloc(sizeof(process_t));
    if (!proc) {
        kfree(elf_buf);
        kfree(app);
        fcache_put(src.fc);
        return NULL;
    }
    char pname[13];
    int pn = 0;
    for (int i = 0; name[i] && name[i] != '.' && pn < 12; i++) pname[pn++] = name[i];
    pname[pn] = 0;
    sched_init_process(proc, pname);
    // It starts in the directory it was started from
    int cl = 0;
    if (cwd) for (; cwd[cl] && cl < FS_PATH_MAX - 1; cl++) proc->cwd[cl] = cwd[cl];
    proc->cwd[cl] = 0;
    proc->cr3 = pml4_phys;
    proc->exe_fc = src.fc;
    // ASLR: memory blocks start somewhere in the first 512 GB of the 1 TB
    // window (2 MB steps, so large pages still fit), mapped files somewhere
    // in the first 256 MB of theirs
    proc->anon_next = UVM_BASE + (random_u64() & 0x3FFFFULL) * 0x200000ULL;
    proc->map_next = MAP_RANDOM_BASE + (random_u64() & 0xFFFFULL) * 4096;
    
    // Allocate kernel stack
    proc->kernel_stack = kstack_alloc();
    if (!proc->kernel_stack) {
        kfree(proc);
        kfree(elf_buf);
        kfree(app);
        fcache_put(src.fc);
        return NULL;
    }
    // Its identity goes when it does (kstack_free -> handle_process_gone)
    if (app) {
        if (app_attach(proc, app) < 0) {
            kstack_free(proc->kernel_stack);
            kfree(proc);
            fcache_put(src.fc);
            return NULL;
        }
        kstack_set_owner(proc->kernel_stack, proc);
    }
    uint8_t* kstack_top = (uint8_t*)proc->kernel_stack + KERNEL_STACK_SIZE;
    struct regs* r = (struct regs*)(kstack_top - sizeof(struct regs));
    
    memset(r, 0, sizeof(struct regs));
    
    r->ss = 0x1B;                              // User Data Selector
    r->rsp = user_rsp;                         // argc, argv, envp, auxv
    r->rflags = 0x202;                         // IF = 1
    r->cs = 0x23;                              // User Code Selector
    r->rip = ehdr->e_entry;                    // Entry point from ELF Header
    
    proc->rsp = (uint64_t)r;
    
    kfree(elf_buf);
    log_loaded(full, r->rip, t_start);
    
    return proc;
}

// Stage 66: a Windows program or library in a kernel buffer, checked the
// same way as a program (pe.c); one read function for app_verify, as before
PX_LATE4 int elf_verify_buf(uint8_t* buf, uint32_t size, appid_t** out) {
    elf_src_t src = { .fc = NULL, .buf = buf, .size = size };
    return app_verify(app_read_src, &src, size, NULL, out);
}
