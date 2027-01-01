// Stage 66 (Win Hop): what the kernel hands a Windows program's first thread.
// Shared by the kernel (kernel/sched/pe.c) and Proxima's own ntdll.dll (win/).
#ifndef PROXIMA_PXWIN_H
#define PROXIMA_PXWIN_H
#include <stdint.h>

#define SYS_WIN          120      // op in rdi, then rsi, rdx (sys_other)
#define PXWIN_SET_TEB    1        // rsi: this thread's TEB (GS base, and FS base)
#define PXWIN_EXIT       3        // rsi: exit code (logged), then the process ends
// Stage 67: a library loaded while the program runs (LoadLibrary). MAP lays it
// out and maps it (relocated, code runnable and read-only, everything else
// writable for now, imports not bound); ntdll binds the imports, then SEAL
// takes the write bit off the pages whose sections are read-only.
#define PXWIN_MAP        4        // rsi: name or full path (UTF-8), rdx: pxwin_mod_t out; 0 or -error
#define PXWIN_SEAL       5        // rsi: its base
#define PXWIN_CODE       6        // rsi: process handle: its exit code once it ended, else -PX_EAGAIN (stage 72)

#define PXWIN_MAGIC      0x4E495758u   // "XWIN"
#define PXWIN_MAX_MOD    48       // at start (stage 67: 16 -> 48, the boot block is two pages)

// The modules the kernel mapped and bound (imports already filled in)
typedef struct {
    uint64_t base;               // where it is
    uint64_t size;               // SizeOfImage
    uint64_t entry;              // its entry point (address), 0 if none
    uint64_t tls_dir;            // its IMAGE_TLS_DIRECTORY64 (address), 0 if none
    uint32_t is_exe;             // 1 for the program itself
    uint32_t pad;                // stage 67: 1 when it came from the program's folder
    char name[48];               // file name as the importers spell it (e.g. KERNEL32.DLL)
} pxwin_mod_t;

typedef struct {
    uint32_t magic;
    uint32_t nmods;              // modules in mod[], in the order to start them (DLLs, then the exe)
    uint64_t peb, teb;           // the process and first thread blocks
    uint64_t stack_base, stack_limit;   // the first thread's stack (top, bottom)
    uint64_t missing;            // imports nobody exports, bound to stubs (count)
    char cmdline[512];           // the command line (UTF-8)
    char exe_path[256];          // the program's full path on the disk (in the first page)
    pxwin_mod_t mod[PXWIN_MAX_MOD];
} pxwin_boot_t;

// Fixed places below 4 GB (programs and libraries are mapped by the kernel
// below 4 GB; anonymous memory is above). Bases of Proxima's own DLLs are
// fixed when they are linked (win/Makefile): 0xC0000000 and up.
#define PXWIN_BOOT_VA    0xBFF00000ULL   // pxwin_boot_t (read-only)
#define PXWIN_THUNK_VA   0xBFF10000ULL   // stubs for missing imports (runnable)
#define PXWIN_NAMES_VA   0xBFF80000ULL   // their names (read-only)
#define PXWIN_DLL_LOW    0xC0000000ULL

#endif
