// Stage 66 (Win Hop): what Proxima's Windows libraries (win/*.c) share.
// They are built as Windows DLLs (clang --target=x86_64-pc-windows-msvc,
// lld-link) with no C library: everything they do goes to Proxima's system
// calls (kernel/include/syscall.h).
#ifndef PXW_H
#define PXW_H
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include "../abi/pxwin.h"

typedef int BOOL;
typedef unsigned char BYTE;
typedef unsigned short WORD;
typedef unsigned long DWORD;            // 32 bits (LLP64)
typedef long LONG;
typedef unsigned int UINT;
typedef uint64_t ULONG_PTR, SIZE_T, DWORD_PTR, ULONGLONG;
typedef int64_t LONG_PTR, LONGLONG;
typedef void* HANDLE;
typedef void* HMODULE;
typedef void* LPVOID;
typedef const void* LPCVOID;
typedef char* LPSTR;
typedef const char* LPCSTR;
typedef uint16_t WCHAR;
typedef WCHAR* LPWSTR;
typedef const WCHAR* LPCWSTR;
#define TRUE 1
#define FALSE 0
#define WINAPI
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#define EXPORT __declspec(dllexport)

// --- System calls ---
// (long is 32 bits here: system call arguments and results are 64-bit)
static inline int64_t q0(int64_t n) {
    int64_t r; __asm__ volatile("syscall" : "=a"(r) : "a"(n) : "rcx", "r11", "memory"); return r;
}
static inline int64_t q1(int64_t n, int64_t a) {
    int64_t r; __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a) : "rcx", "r11", "memory"); return r;
}
static inline int64_t q2(int64_t n, int64_t a, int64_t b) {
    int64_t r; __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b) : "rcx", "r11", "memory"); return r;
}
static inline int64_t q3(int64_t n, int64_t a, int64_t b, int64_t c) {
    int64_t r; __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory"); return r;
}
// stage 72: handle calls take a fourth argument in r10
static inline int64_t q4(int64_t n, int64_t a, int64_t b, int64_t c, int64_t d) {
    int64_t r;
    register int64_t r10 __asm__("r10") = d;
    __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10) : "rcx", "r11", "memory");
    return r;
}
enum { PXH_RESTRICT = 65, PXH_CLOSE = 66, PXH_INFO = 67, PXH_SPAWN = 70, PXH_START = 71, PXH_WAIT = 72,
       PXH_KILL = 73, PXH_CHAN = 74, PXH_SEND = 75, PXH_RECV = 76 };
#define PXH_R_READ 0x001
#define PXH_R_WRITE 0x002
#define PXH_R_TRANSFER 0x008
#define PXH_R_DUP 0x010
#define PXH_R_WAIT 0x040
#define PXH_R_KILL 0x080
#define PXH_KO_CHAN 3
#define PXE_AGAIN 11
#define PXE_PIPE 32
#define PXE_TIMEDOUT 110
typedef struct { uint32_t kind, rights; uint64_t ms_left; } pxh_info_t;
typedef struct { uint64_t buf; uint32_t len, nh; uint64_t handles; } pxh_msg_t;
typedef struct { uint32_t flags, caps; int32_t jail; uint32_t nh; int32_t handles[8]; uint32_t rights[8]; uint64_t args; } pxh_spawn_t;
#define PXH_SPAWN_ARGS 0x2

enum {
    PX_WRITE = 1, PX_EXIT = 2, PX_OPEN = 3, PX_READ = 4, PX_CLOSE = 5, PX_SLEEP = 6,
    PX_UPTIME_MS = 8, PX_GETPID = 9, PX_YIELD = 10, PX_CREATE = 13, PX_FWRITE = 14,
    PX_UNLINK = 15, PX_MEM_MAP = 29, PX_THREAD_CREATE = 30, PX_THREAD_EXIT = 31,
    PX_FUTEX_WAIT = 32, PX_FUTEX_WAKE = 33, PX_NCPU = 34, PX_VM_MAP = 36, PX_VM_UNMAP = 37,
    PX_VM_PROTECT = 38, PX_SEEK = 39, PX_CLOCK = 40, PX_FSTAT = 41, PX_CONSOLE_WRITE = 42,
    PX_MKDIR = 43, PX_RMDIR = 44, PX_RENAME = 45, PX_STAT = 46, PX_READDIR = 47,
    PX_CHDIR = 48, PX_GETCWD = 49, PX_FSYNC = 50, PX_GETRANDOM = 77, PX_GETCPU = 7,
};
#define PXV_WRITE 0x1
#define PXV_FIXED 0x2
#define PXV_SMALL 0x4
#define PXV_EXEC  0x8

typedef struct { uint64_t size; uint32_t kind; uint32_t attr; } px_stat_t;
typedef struct {
    uint64_t ino; uint32_t next; uint16_t reclen; uint8_t type; uint8_t namelen; char name[];
} px_dirent_t;

static inline const pxwin_boot_t* pxw_boot(void) { return (const pxwin_boot_t*)PXWIN_BOOT_VA; }

// TEB fields we use (offsets as on 64-bit Windows)
static inline uint8_t* pxw_teb(void) {
    uint8_t* t; __asm__ volatile("movq %%gs:0x30, %0" : "=r"(t)); return t;
}
#define TEB_STACK_BASE   0x08
#define TEB_STACK_LIMIT  0x10
#define TEB_SELF         0x30
#define TEB_PID          0x40
#define TEB_TID          0x48
#define TEB_TLS_PTR      0x58
#define TEB_PEB          0x60
#define TEB_LAST_ERROR   0x68
#define TEB_TLS_SLOTS    0x1480     // 64 pointers
#define TEB_TLS_EXP      0x1780     // pointer to 1024 more
#define TEB_SIZE         0x2000
#define PEB_IMAGE_BASE   0x10
#define PEB_LDR          0x18
#define PEB_PARAMS       0x20
#define PEB_HEAP         0x30

// ntdll exports the others use
#ifdef PXW_NTDLL
#define NTAPI_ EXPORT
#else
#define NTAPI_ __declspec(dllimport)
#endif
NTAPI_ void* PxHeapAlloc(size_t n, int zero);
NTAPI_ void  PxHeapFree(void* p);
NTAPI_ void* PxHeapReAlloc(void* p, size_t n);
NTAPI_ size_t PxHeapSize(const void* p);
NTAPI_ void  PxSay(const char* s);                 // to the terminal (and serial when it is on)
NTAPI_ void  PxExit(uint32_t code) __attribute__((noreturn));
NTAPI_ uint8_t* PxThreadSetup(void);               // a new thread: TEB, TLS blocks (returns the TEB)
NTAPI_ void  PxThreadGone(uint8_t* teb);
NTAPI_ const pxwin_mod_t* PxModule(const char* name);   // by file name (case does not matter), NULL: the exe
NTAPI_ void* PxExport(uint64_t base, const char* name, uint32_t ordinal);
NTAPI_ const pxwin_mod_t* PxModuleOf(uint64_t addr);    // stage 67: the module an address is in
NTAPI_ void* PxLoad(const char* name);             // LoadLibrary: bare name or full Proxima path; NULL if not
NTAPI_ void  PxNoThreadCalls(uint64_t base);       // DisableThreadLibraryCalls

// Small helpers, here so that every library has its own copy
static inline size_t pxw_strlen(const char* s) { size_t n = 0; while (s[n]) n++; return n; }
static inline size_t pxw_wcslen(const WCHAR* s) { size_t n = 0; while (s[n]) n++; return n; }
static inline void pxw_memcpy(void* d, const void* s, size_t n) {
    __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory");
}
static inline void pxw_memset(void* d, int c, size_t n) {
    __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(c) : "memory");
}
static inline int pxw_memcmp(const void* a, const void* b, size_t n) {
    const uint8_t* x = (const uint8_t*)a; const uint8_t* y = (const uint8_t*)b;
    for (size_t i = 0; i < n; i++) if (x[i] != y[i]) return x[i] - y[i];
    return 0;
}
static inline int pxw_up(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }

#endif
