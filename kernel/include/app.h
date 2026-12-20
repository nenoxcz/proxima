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
} appid_t;

// Reads len bytes at off of the program file; 1 on success
typedef int (*app_read_fn)(void* ctx, uint64_t off, void* dst, uint64_t len);

// Checks a program's signature block (cached: the program's fcache entry, if
// it is in the file cache; a verdict is kept with it). 0: *out is its identity (kmalloc'd),
// or NULL when the file has no block (unsigned). -1: refuse to run it (the
// block is there but broken, the file was changed, or the signer is not one
// this kernel trusts).
int app_verify(app_read_fn rd, void* ctx, uint32_t size, const void* cached, appid_t** out);

// Which program has which identity (by its leader)
int app_attach(struct process* p, appid_t* a);   // 0, or -1 (no memory: a is freed)
appid_t* app_of(struct process* p);                // NULL: unsigned
void app_forget(struct process* p);                // it is gone

// SYS_APP_INFO / SYS_APP_KEY (dispatched from handle.c)
long app_sys_info(struct process* g, uint64_t ubuf);
long app_sys_key(struct process* g, uint64_t uctx, uint64_t n, uint64_t uout);

// Its folder: /APPS/<id>, or /APPS/UNSIGNED (out: FS_PATH_MAX)
void app_home(const appid_t* a, char* out);

#endif
