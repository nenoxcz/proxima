// App identity in the kernel (stage 44, Sign Hop; sched/appsig.c)
#ifndef PROXIMA_APP_H
#define PROXIMA_APP_H
#include <stdint.h>
#include "appsig.h"

struct process;

typedef struct appid {
    uint32_t ent;                 // APP_ENT_*
    char id[PXSIG_ID_MAX];
    uint8_t idh[32];              // BLAKE2b-256(signer key, id): what app keys are bound to
    uint32_t pages;               // version 2 block: body pages, each with its own hash (0: v1)
    uint64_t table_off;           // version 2: where the page hashes start in the file
    uint32_t late_pages;          // version 2: pages checked on first touch (serial log at exit)
    uint64_t late_cycles;         //   and the cycles those faults took
} appid_t;

// Reads len bytes at off of the program file; 1 on success
typedef int (*app_read_fn)(void* ctx, uint64_t off, void* dst, uint64_t len);

// Checks a program's signature block (cached: the program's fcache entry, if
// it is in the file cache; a verdict is kept with it). 0: *out is its identity (kmalloc'd),
// or NULL when the file has no block (unsigned). -1: refuse to run it (the
// block is there but broken, the file was changed, or the signer is not one
// this kernel trusts).
int app_verify(app_read_fn rd, void* ctx, uint32_t size, const void* cached, appid_t** out);

// Version 2 programs (stage 46): the signature covers a hash per 4 KB page,
// and each page is checked when it is first used, not the whole file at
// start. 1 when page idx of the file (4096 bytes at page) is the signed
// one. cached: the program's fcache entry or NULL; a page found good there
// is remembered, so later starts map it with no check.
int app_page_verify(const void* cached, app_read_fn rd, void* ctx, const appid_t* a,
                    uint32_t idx, const uint8_t* page);
// The pages of the cached file already found good (bit idx), a kmalloc'd
// copy of a->pages bits; NULL when out of memory
uint8_t* app_pages_known(const void* cached, const appid_t* a);
// Page fault below the memory-block window (uvm.c): a program page left
// unchecked at start (PTE_LAZY | PTE_SHARED, file page number in the address
// bits) is checked and mapped. 0: not such a page, or the page was changed
// (the program is stopped)
int app_exe_fault(struct process* cur, uint64_t va, int write, int exec);

// Which program has which identity (by its leader)
int app_attach(struct process* p, appid_t* a);   // 0, or -1 (no memory: a is freed)
appid_t* app_of(struct process* p);                // NULL: unsigned
void app_forget(struct process* p);                // it is gone

// SYS_APP_INFO / SYS_APP_KEY (dispatched from handle.c)
long app_sys_info(struct process* g, uint64_t ubuf);
long app_sys_key(struct process* g, uint64_t uctx, uint64_t n, uint64_t uout);

// Its folder: /APPS/<id>, or /APPS/UNSIGNED (out: FS_PATH_MAX)
void app_home(const appid_t* a, char* out);
// Stage 53: the same for a program a user runs (/HOME/<name>/APPS/<id>); root: app_home
void app_home_uid(const appid_t* a, uint32_t uid, char* out);
// Stage 54: BLAKE2b keyed by the machine key (0 if none this start)
int app_machine_kdf(const char* label, const uint8_t* in, uint32_t n, uint8_t out[32]);

#endif
