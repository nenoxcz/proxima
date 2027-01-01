// Proxima Windows layer (stage 66): MSVCRT.DLL, the C library that mingw-built and
// older MSVC-built Windows programs import. It runs on our KERNEL32.DLL and NTDLL.DLL.
// printf/scanf formatting, strtod and the math functions come from musl (MIT, see
// win/crt/musl/COPYRIGHT); this file is the Windows-shaped part around them.
#include "pxw.h"
#include <stdarg.h>
#include "crt/include/stdio_impl.h"   // musl's sink/scan "FILE" (called PXS here)

#undef ferror
#undef __uflow
#undef __toread
#define shcnt(f) ((f)->shcnt + ((f)->rpos - (f)->buf))
typedef struct _IO_FILE PXS;
typedef unsigned short wint_t;
int _fltused = 0;
int __px_vformat(PXS* f, const char* fmt, va_list ap);
int __px_vscan(PXS* f, const char* fmt, va_list ap);
long double __floatscan(PXS*, int, int);
unsigned long long __intscan(PXS*, unsigned, int, unsigned long long);
void __shlim(PXS*, off_t);

#define K32 __declspec(dllimport)
K32 DWORD GetLastError(void);
K32 HANDLE GetStdHandle(DWORD);
K32 BOOL CloseHandle(HANDLE);
K32 HANDLE CreateFileA(LPCSTR, DWORD, DWORD, void*, DWORD, DWORD, HANDLE);
K32 BOOL WriteFile(HANDLE, LPCVOID, DWORD, DWORD*, void*);
K32 BOOL ReadFile(HANDLE, LPVOID, DWORD, DWORD*, void*);
K32 BOOL FlushFileBuffers(HANDLE);
K32 DWORD GetFileType(HANDLE);
K32 BOOL GetFileSizeEx(HANDLE, int64_t*);
K32 BOOL SetFilePointerEx(HANDLE, int64_t, int64_t*, DWORD);
K32 BOOL SetEndOfFile(HANDLE);
K32 BOOL DeleteFileA(LPCSTR);
K32 BOOL CreateDirectoryA(LPCSTR, void*);
K32 BOOL RemoveDirectoryA(LPCSTR);
K32 BOOL MoveFileExA(LPCSTR, LPCSTR, DWORD);
K32 DWORD GetFileAttributesA(LPCSTR);
K32 DWORD GetCurrentDirectoryA(DWORD, LPSTR);
K32 BOOL SetCurrentDirectoryA(LPCSTR);
K32 LPSTR GetCommandLineA(void);
K32 LPSTR GetEnvironmentStringsA(void);
K32 BOOL SetEnvironmentVariableA(LPCSTR, LPCSTR);
K32 int MultiByteToWideChar(UINT, DWORD, LPCSTR, int, LPWSTR, int);
K32 int WideCharToMultiByte(UINT, DWORD, LPCWSTR, int, LPSTR, int, LPCSTR, BOOL*);
K32 void ExitProcess(UINT) __attribute__((noreturn));
K32 void Sleep(DWORD);
K32 DWORD GetCurrentProcessId(void);
K32 DWORD GetCurrentThreadId(void);
K32 HANDLE CreateThread(void*, SIZE_T, DWORD (*)(void*), void*, DWORD, DWORD*);
K32 BOOL CreateProcessA(const char*, char*, void*, void*, BOOL, DWORD, void*, const char*, void*, void*);   // stage 72
K32 BOOL CreatePipe(HANDLE*, HANDLE*, void*, DWORD);
K32 DWORD WaitForSingleObject(HANDLE, DWORD);
K32 BOOL GetExitCodeProcess(HANDLE, DWORD*);
K32 void ExitThread(DWORD) __attribute__((noreturn));
K32 DWORD TlsAlloc(void);
K32 LPVOID TlsGetValue(DWORD);
K32 BOOL TlsSetValue(DWORD, LPVOID);
K32 void InitializeCriticalSection(void*);
K32 void EnterCriticalSection(void*);
K32 void LeaveCriticalSection(void*);
K32 void GetSystemTimeAsFileTime(uint64_t*);
K32 BOOL QueryPerformanceCounter(int64_t*);
K32 BOOL QueryPerformanceFrequency(int64_t*);
K32 DWORD GetModuleFileNameA(HMODULE, LPSTR, DWORD);
K32 void RaiseException(DWORD, DWORD, DWORD, const ULONG_PTR*);

#define CP_UTF8 65001
#define STD_INPUT_HANDLE  ((DWORD)-10)
#define STD_OUTPUT_HANDLE ((DWORD)-11)
#define STD_ERROR_HANDLE  ((DWORD)-12)

// ---------------------------------------------------------------- errno, per thread
#define PXCRT_SELF
#include "crt/include/errno.h"
typedef struct {
    int err;
    unsigned long doserr;
    char* tok;
    wchar_t* wtok;
    unsigned rnd;
    char errbuf[96];
    char tmbuf[64];
    uint8_t tm[36];
    void* ehp;                       // stage 69: exceptions (eh.c)
} tdata_t;
static DWORD tslot = 0xFFFFFFFF;
static tdata_t tdata0;
static tdata_t* td(void) {
    if (tslot == 0xFFFFFFFF) return &tdata0;
    tdata_t* t = (tdata_t*)TlsGetValue(tslot);
    if (!t) {
        t = (tdata_t*)PxHeapAlloc(sizeof(tdata_t), 1);
        if (!t) return &tdata0;
        t->rnd = 1;
        TlsSetValue(tslot, t);
    }
    return t;
}
EXPORT int* _errno(void) { return &td()->err; }
EXPORT unsigned long* __doserrno(void) { return &td()->doserr; }
EXPORT int _get_errno(int* v) { if (!v) return EINVAL; *v = td()->err; return 0; }
EXPORT int _set_errno(int v) { td()->err = v; return 0; }
static int seterr(int e) { td()->err = e; return -1; }
static int err_from_win(void) {
    DWORD w = GetLastError();
    td()->doserr = w;
    switch (w) {
    case 2: case 3: return ENOENT;
    case 5: return EACCES;
    case 6: return EBADF;
    case 8: case 14: return ENOMEM;
    case 80: case 183: return EEXIST;
    case 112: return ENOSPC;
    case 145: return EEXIST;      // directory not empty
    case 267: return ENOTDIR;
    default: return EINVAL;
    }
}

// ---------------------------------------------------------------- data the CRT exports
EXPORT int _fmode = 0;
EXPORT int _commode = 0;
EXPORT char** __initenv;
EXPORT wchar_t** __winitenv;
EXPORT char** _environ;
EXPORT wchar_t** _wenviron;
EXPORT int __argc;
EXPORT char** __argv;
EXPORT wchar_t** __wargv;
EXPORT char* _acmdln;
EXPORT wchar_t* _wcmdln;
EXPORT char* _pgmptr;
EXPORT int __mb_cur_max = 1;
EXPORT unsigned int _osver = 19045, _winver = 0x0A00, _winmajor = 10, _winminor = 0;
EXPORT int _timezone = 0;
EXPORT int _daylight = 0;
EXPORT long _dstbias = 0;
static char tzn0[] = "UTC", tzn1[] = "UTC";
EXPORT char* _tzname[2] = { tzn0, tzn1 };
EXPORT int* __p___argc(void) { return &__argc; }
EXPORT char*** __p___argv(void) { return &__argv; }
EXPORT wchar_t*** __p___wargv(void) { return &__wargv; }
EXPORT char*** __p__environ(void) { return &_environ; }
EXPORT wchar_t*** __p__wenviron(void) { return &_wenviron; }
EXPORT char*** __p___initenv(void) { return &__initenv; }
EXPORT int* __p__fmode(void) { return &_fmode; }
EXPORT int* __p__commode(void) { return &_commode; }
EXPORT char** __p__acmdln(void) { return &_acmdln; }
EXPORT wchar_t** __p__wcmdln(void) { return &_wcmdln; }
EXPORT char** __p__pgmptr(void) { return &_pgmptr; }
EXPORT int* __p___mb_cur_max(void) { return &__mb_cur_max; }
EXPORT int ___mb_cur_max_func(void) { return __mb_cur_max; }
EXPORT unsigned ___lc_codepage_func(void) { return 0; }     // the "C" locale
EXPORT unsigned ___lc_collate_cp_func(void) { return 0; }
EXPORT int* __p__timezone(void) { return &_timezone; }
EXPORT int* __p__daylight(void) { return &_daylight; }
EXPORT char** __p__tzname(void) { return _tzname; }
EXPORT void _tzset(void) {}

// ---------------------------------------------------------------- memory
EXPORT void* malloc(size_t n) { void* p = PxHeapAlloc(n ? n : 1, 0); if (!p) seterr(ENOMEM); return p; }
EXPORT void free(void* p) { if (p) PxHeapFree(p); }
EXPORT void* calloc(size_t a, size_t b) {
    if (b && a > (size_t)-1 / b) { seterr(ENOMEM); return 0; }
    void* p = PxHeapAlloc(a * b ? a * b : 1, 1);
    if (!p) seterr(ENOMEM);
    return p;
}
EXPORT void* realloc(void* p, size_t n) {
    if (!p) return malloc(n);
    if (!n) { free(p); return 0; }
    void* q = PxHeapReAlloc(p, n);
    if (!q) seterr(ENOMEM);
    return q;
}
EXPORT size_t _msize(void* p) { return p ? PxHeapSize(p) : (size_t)-1; }
EXPORT void* _recalloc(void* p, size_t a, size_t b) {
    size_t old = p ? PxHeapSize(p) : 0, n = a * b;
    uint8_t* q = (uint8_t*)realloc(p, n);
    if (q && n > old) pxw_memset(q + old, 0, n - old);
    return q;
}
EXPORT void* _expand(void* p, size_t n) { return PxHeapSize(p) >= n ? p : 0; }
EXPORT void* _aligned_malloc(size_t n, size_t al) {
    if (al < 16) al = 16;
    if (al & (al - 1)) { seterr(EINVAL); return 0; }
    uint8_t* raw = (uint8_t*)malloc(n + al + 8);
    if (!raw) return 0;
    uintptr_t a = ((uintptr_t)raw + 8 + al - 1) & ~(uintptr_t)(al - 1);
    ((void**)a)[-1] = raw;
    return (void*)a;
}
EXPORT void _aligned_free(void* p) { if (p) free(((void**)p)[-1]); }
EXPORT void* _aligned_realloc(void* p, size_t n, size_t al) {
    if (!p) return _aligned_malloc(n, al);
    if (!n) { _aligned_free(p); return 0; }
    void* q = _aligned_malloc(n, al);
    if (!q) return 0;
    uint8_t* raw = (uint8_t*)((void**)p)[-1];
    size_t have = PxHeapSize(raw) - ((uint8_t*)p - raw);
    pxw_memcpy(q, p, have < n ? have : n);
    _aligned_free(p);
    return q;
}
EXPORT int _heapchk(void) { return -2; }   // _HEAPOK
EXPORT int _heapmin(void) { return 0; }
EXPORT int _set_new_mode(int m) { (void)m; return 0; }
EXPORT int _query_new_mode(void) { return 0; }
EXPORT void* _get_heap_handle(void) { return *(void**)(*(uint8_t**)(pxw_teb() + TEB_PEB) + PEB_HEAP); }

// ---------------------------------------------------------------- memory and strings
EXPORT void* memcpy(void* d, const void* s, size_t n) { pxw_memcpy(d, s, n); return d; }
EXPORT void* memmove(void* d, const void* s, size_t n) {
    uint8_t* a = (uint8_t*)d; const uint8_t* b = (const uint8_t*)s;
    if (a == b || !n) return d;
    if (a < b || a >= b + n) { pxw_memcpy(d, s, n); return d; }
    // overlapping with the destination above: copy from the end down (stage 67 fix:
    // the start pointers were given to the instruction instead of the last bytes)
    uint8_t* ae = a + n - 1; const uint8_t* be = b + n - 1;
    __asm__ volatile("std; rep movsb; cld" : "+D"(ae), "+S"(be), "+c"(n) : : "memory");
    return d;
}
EXPORT void* memset(void* d, int c, size_t n) { pxw_memset(d, c, n); return d; }
EXPORT int memcmp(const void* a, const void* b, size_t n) {
    const uint8_t* x = (const uint8_t*)a; const uint8_t* y = (const uint8_t*)b;
    for (size_t i = 0; i < n; i++) if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    return 0;
}
EXPORT void* memchr(const void* s, int c, size_t n) {
    const uint8_t* p = (const uint8_t*)s;
    for (size_t i = 0; i < n; i++) if (p[i] == (uint8_t)c) return (void*)(p + i);
    return 0;
}
static int lowc(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
EXPORT int _memicmp(const void* a, const void* b, size_t n) {
    const uint8_t* x = (const uint8_t*)a; const uint8_t* y = (const uint8_t*)b;
    for (size_t i = 0; i < n; i++) { int p = lowc(x[i]), q = lowc(y[i]); if (p != q) return p - q; }
    return 0;
}
EXPORT size_t strlen(const char* s) { return pxw_strlen(s); }
EXPORT size_t strnlen(const char* s, size_t m) { size_t n = 0; while (n < m && s[n]) n++; return n; }
EXPORT char* strcpy(char* d, const char* s) { char* r = d; while ((*d++ = *s++)); return r; }
EXPORT char* strncpy(char* d, const char* s, size_t n) {
    size_t i = 0;
    for (; i < n && s[i]; i++) d[i] = s[i];
    for (; i < n; i++) d[i] = 0;
    return d;
}
EXPORT char* strcat(char* d, const char* s) { strcpy(d + pxw_strlen(d), s); return d; }
EXPORT char* strncat(char* d, const char* s, size_t n) {
    char* e = d + pxw_strlen(d);
    size_t i = 0;
    for (; i < n && s[i]; i++) e[i] = s[i];
    e[i] = 0;
    return d;
}
EXPORT int strcmp(const char* a, const char* b) {
    while (*a && *a == *b) a++, b++;
    return (uint8_t)*a - (uint8_t)*b;
}
EXPORT int strncmp(const char* a, const char* b, size_t n) {
    for (; n; n--, a++, b++) { if (*a != *b) return (uint8_t)*a - (uint8_t)*b; if (!*a) return 0; }
    return 0;
}
EXPORT int _stricmp(const char* a, const char* b) {
    for (;; a++, b++) { int p = lowc((uint8_t)*a), q = lowc((uint8_t)*b); if (p != q || !p) return p - q; }
}
EXPORT int _strnicmp(const char* a, const char* b, size_t n) {
    for (; n; n--, a++, b++) { int p = lowc((uint8_t)*a), q = lowc((uint8_t)*b); if (p != q || !p) return p - q; }
    return 0;
}
EXPORT int _strcmpi(const char* a, const char* b) { return _stricmp(a, b); }
EXPORT int _stricoll(const char* a, const char* b) { return _stricmp(a, b); }
EXPORT int strcoll(const char* a, const char* b) { return strcmp(a, b); }
EXPORT size_t strxfrm(char* d, const char* s, size_t n) {
    size_t l = pxw_strlen(s);
    if (l < n) strcpy(d, s);
    return l;
}
EXPORT char* strchr(const char* s, int c) {
    for (;; s++) { if (*s == (char)c) return (char*)s; if (!*s) return 0; }
}
EXPORT char* strrchr(const char* s, int c) {
    const char* r = 0;
    for (;; s++) { if (*s == (char)c) r = s; if (!*s) return (char*)r; }
}
EXPORT char* strstr(const char* h, const char* n) {
    size_t l = pxw_strlen(n);
    if (!l) return (char*)h;
    for (; *h; h++) if (*h == *n && !strncmp(h, n, l)) return (char*)h;
    return 0;
}
EXPORT size_t strspn(const char* s, const char* a) {
    size_t n = 0;
    while (s[n] && strchr(a, s[n])) n++;
    return n;
}
EXPORT size_t strcspn(const char* s, const char* a) {
    size_t n = 0;
    while (s[n] && !strchr(a, s[n])) n++;
    return n;
}
EXPORT char* strpbrk(const char* s, const char* a) { s += strcspn(s, a); return *s ? (char*)s : 0; }
EXPORT char* strtok(char* s, const char* d) {
    tdata_t* t = td();
    if (!s) s = t->tok;
    if (!s) return 0;
    s += strspn(s, d);
    if (!*s) { t->tok = 0; return 0; }
    char* e = s + strcspn(s, d);
    if (*e) { *e = 0; t->tok = e + 1; } else t->tok = 0;
    return s;
}
EXPORT char* strtok_s(char* s, const char* d, char** ctx) {
    if (!s) s = *ctx;
    if (!s) return 0;
    s += strspn(s, d);
    if (!*s) { *ctx = 0; return 0; }
    char* e = s + strcspn(s, d);
    if (*e) { *e = 0; *ctx = e + 1; } else *ctx = 0;
    return s;
}
EXPORT char* _strdup(const char* s) {
    if (!s) return 0;
    size_t n = pxw_strlen(s) + 1;
    char* d = (char*)malloc(n);
    if (d) pxw_memcpy(d, s, n);
    return d;
}
EXPORT char* strdup(const char* s) { return _strdup(s); }
EXPORT char* _strlwr(char* s) { for (char* p = s; *p; p++) *p = (char)lowc((uint8_t)*p); return s; }
EXPORT char* _strupr(char* s) { for (char* p = s; *p; p++) *p = (char)pxw_up((uint8_t)*p); return s; }
EXPORT char* _strrev(char* s) {
    size_t n = pxw_strlen(s);
    for (size_t i = 0; i < n / 2; i++) { char c = s[i]; s[i] = s[n - 1 - i]; s[n - 1 - i] = c; }
    return s;
}
EXPORT char* _strset(char* s, int c) { for (char* p = s; *p; p++) *p = (char)c; return s; }
EXPORT char* _strnset(char* s, int c, size_t n) { for (char* p = s; *p && n; p++, n--) *p = (char)c; return s; }
EXPORT int strcpy_s(char* d, size_t n, const char* s) {
    size_t l = pxw_strlen(s);
    if (!d || l >= n) { if (d && n) d[0] = 0; return ERANGE; }
    pxw_memcpy(d, s, l + 1);
    return 0;
}
EXPORT int strcat_s(char* d, size_t n, const char* s) {
    size_t a = strnlen(d, n), l = pxw_strlen(s);
    if (a + l >= n) { if (n) d[0] = 0; return ERANGE; }
    pxw_memcpy(d + a, s, l + 1);
    return 0;
}
EXPORT int strncpy_s(char* d, size_t n, const char* s, size_t c) {
    size_t l = strnlen(s, c);
    if (l >= n) { if (n) d[0] = 0; return ERANGE; }
    pxw_memcpy(d, s, l); d[l] = 0;
    return 0;
}
EXPORT int memcpy_s(void* d, size_t n, const void* s, size_t c) {
    if (c > n) { pxw_memset(d, 0, n); return ERANGE; }
    pxw_memcpy(d, s, c);
    return 0;
}
EXPORT int memmove_s(void* d, size_t n, const void* s, size_t c) {
    if (c > n) return ERANGE;
    memmove(d, s, c);
    return 0;
}

static const char* const errstr[] = {
    "No error", "Operation not permitted", "No such file or directory", "No such process",
    "Interrupted function call", "Input/output error", "No such device or address", "Arg list too long",
    "Exec format error", "Bad file descriptor", "No child processes", "Resource temporarily unavailable",
    "Not enough space", "Permission denied", "Bad address", "Unknown error", "Resource device",
    "File exists", "Improper link", "No such device", "Not a directory", "Is a directory",
    "Invalid argument", "Too many open files in system", "Too many open files",
    "Inappropriate I/O control operation", "Unknown error", "File too large", "No space left on device",
    "Invalid seek", "Read-only file system", "Too many links", "Broken pipe", "Domain error",
    "Result too large", "Unknown error", "Resource deadlock avoided", "Unknown error",
    "Filename too long", "No locks available", "Function not implemented", "Directory not empty",
    "Illegal byte sequence",
};
EXPORT char* strerror(int e) {
    if (e >= 0 && e < (int)(sizeof errstr / sizeof *errstr)) return (char*)errstr[e];
    return (char*)"Unknown error";
}
EXPORT int strerror_s(char* buf, size_t n, int e) { return strncpy_s(buf, n, strerror(e), n - 1); }
EXPORT char* _strerror(const char* s) {
    char* b = td()->errbuf;
    b[0] = 0;
    if (s && *s) { strncat(b, s, 40); strcat(b, ": "); }
    strncat(b, strerror(td()->err), 50);
    strcat(b, "\n");
    return b;
}

// ---------------------------------------------------------------- wide strings (UTF-16)
EXPORT size_t wcslen(const wchar_t* s) { size_t n = 0; while (s[n]) n++; return n; }
EXPORT size_t wcsnlen(const wchar_t* s, size_t m) { size_t n = 0; while (n < m && s[n]) n++; return n; }
EXPORT wchar_t* wcscpy(wchar_t* d, const wchar_t* s) { wchar_t* r = d; while ((*d++ = *s++)); return r; }
EXPORT wchar_t* wcsncpy(wchar_t* d, const wchar_t* s, size_t n) {
    size_t i = 0;
    for (; i < n && s[i]; i++) d[i] = s[i];
    for (; i < n; i++) d[i] = 0;
    return d;
}
EXPORT wchar_t* wcscat(wchar_t* d, const wchar_t* s) { wcscpy(d + wcslen(d), s); return d; }
EXPORT wchar_t* wcsncat(wchar_t* d, const wchar_t* s, size_t n) {
    wchar_t* e = d + wcslen(d);
    size_t i = 0;
    for (; i < n && s[i]; i++) e[i] = s[i];
    e[i] = 0;
    return d;
}
EXPORT int wcscmp(const wchar_t* a, const wchar_t* b) {
    while (*a && *a == *b) a++, b++;
    return *a < *b ? -1 : *a > *b;
}
EXPORT int wcsncmp(const wchar_t* a, const wchar_t* b, size_t n) {
    for (; n; n--, a++, b++) { if (*a != *b) return *a < *b ? -1 : 1; if (!*a) return 0; }
    return 0;
}
static wchar_t wlow(wchar_t c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
EXPORT int _wcsicmp(const wchar_t* a, const wchar_t* b) {
    for (;; a++, b++) { wchar_t p = wlow(*a), q = wlow(*b); if (p != q || !p) return p < q ? -1 : p > q; }
}
EXPORT int _wcsnicmp(const wchar_t* a, const wchar_t* b, size_t n) {
    for (; n; n--, a++, b++) { wchar_t p = wlow(*a), q = wlow(*b); if (p != q || !p) return p < q ? -1 : p > q; }
    return 0;
}
EXPORT wchar_t* wcschr(const wchar_t* s, wchar_t c) {
    for (;; s++) { if (*s == c) return (wchar_t*)s; if (!*s) return 0; }
}
EXPORT wchar_t* wcsrchr(const wchar_t* s, wchar_t c) {
    const wchar_t* r = 0;
    for (;; s++) { if (*s == c) r = s; if (!*s) return (wchar_t*)r; }
}
EXPORT wchar_t* wcsstr(const wchar_t* h, const wchar_t* n) {
    size_t l = wcslen(n);
    if (!l) return (wchar_t*)h;
    for (; *h; h++) if (*h == *n && !wcsncmp(h, n, l)) return (wchar_t*)h;
    return 0;
}
EXPORT size_t wcsspn(const wchar_t* s, const wchar_t* a) { size_t n = 0; while (s[n] && wcschr(a, s[n])) n++; return n; }
EXPORT size_t wcscspn(const wchar_t* s, const wchar_t* a) { size_t n = 0; while (s[n] && !wcschr(a, s[n])) n++; return n; }
EXPORT wchar_t* wcspbrk(const wchar_t* s, const wchar_t* a) { s += wcscspn(s, a); return *s ? (wchar_t*)s : 0; }
EXPORT wchar_t* wcstok(wchar_t* s, const wchar_t* d) {
    tdata_t* t = td();
    if (!s) s = t->wtok;
    if (!s) return 0;
    s += wcsspn(s, d);
    if (!*s) { t->wtok = 0; return 0; }
    wchar_t* e = s + wcscspn(s, d);
    if (*e) { *e = 0; t->wtok = e + 1; } else t->wtok = 0;
    return s;
}
EXPORT wchar_t* _wcsdup(const wchar_t* s) {
    size_t n = (wcslen(s) + 1) * 2;
    wchar_t* d = (wchar_t*)malloc(n);
    if (d) pxw_memcpy(d, s, n);
    return d;
}
EXPORT wchar_t* _wcslwr(wchar_t* s) { for (wchar_t* p = s; *p; p++) *p = wlow(*p); return s; }
EXPORT wchar_t* _wcsupr(wchar_t* s) { for (wchar_t* p = s; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32; return s; }
EXPORT int wcscoll(const wchar_t* a, const wchar_t* b) { return wcscmp(a, b); }
EXPORT wchar_t* wmemcpy(wchar_t* d, const wchar_t* s, size_t n) { pxw_memcpy(d, s, n * 2); return d; }
EXPORT wchar_t* wmemmove(wchar_t* d, const wchar_t* s, size_t n) { memmove(d, s, n * 2); return d; }
EXPORT wchar_t* wmemset(wchar_t* d, wchar_t c, size_t n) { for (size_t i = 0; i < n; i++) d[i] = c; return d; }
EXPORT int wmemcmp(const wchar_t* a, const wchar_t* b, size_t n) {
    for (size_t i = 0; i < n; i++) if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    return 0;
}
EXPORT wchar_t* wmemchr(const wchar_t* s, wchar_t c, size_t n) {
    for (size_t i = 0; i < n; i++) if (s[i] == c) return (wchar_t*)(s + i);
    return 0;
}
EXPORT int wcscpy_s(wchar_t* d, size_t n, const wchar_t* s) {
    size_t l = wcslen(s);
    if (l >= n) { if (n) d[0] = 0; return ERANGE; }
    pxw_memcpy(d, s, (l + 1) * 2);
    return 0;
}
EXPORT int wcscat_s(wchar_t* d, size_t n, const wchar_t* s) {
    size_t a = wcsnlen(d, n), l = wcslen(s);
    if (a + l >= n) { if (n) d[0] = 0; return ERANGE; }
    pxw_memcpy(d + a, s, (l + 1) * 2);
    return 0;
}

// UTF-8 <-> UTF-16 here: the "C" locale passes bytes through, but wide strings
// that programs print still come out as UTF-8 on our terminal.
static size_t u8_from_w(char* d, size_t cap, const wchar_t* s, size_t n) {
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        uint32_t c = s[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < n && s[i + 1] >= 0xDC00 && s[i + 1] < 0xE000)
            c = 0x10000 + ((c - 0xD800) << 10) + (s[++i] - 0xDC00);
        uint8_t b[4]; int k;
        if (c < 0x80) { b[0] = (uint8_t)c; k = 1; }
        else if (c < 0x800) { b[0] = 0xC0 | (c >> 6); b[1] = 0x80 | (c & 63); k = 2; }
        else if (c < 0x10000) { b[0] = 0xE0 | (c >> 12); b[1] = 0x80 | ((c >> 6) & 63); b[2] = 0x80 | (c & 63); k = 3; }
        else { b[0] = 0xF0 | (c >> 18); b[1] = 0x80 | ((c >> 12) & 63); b[2] = 0x80 | ((c >> 6) & 63); b[3] = 0x80 | (c & 63); k = 4; }
        for (int j = 0; j < k; j++) { if (d && o < cap) d[o] = (char)b[j]; o++; }
    }
    return o;
}
static size_t w_from_u8(wchar_t* d, size_t cap, const char* s, size_t n) {
    size_t o = 0;
    for (size_t i = 0; i < n;) {
        uint8_t c = (uint8_t)s[i];
        uint32_t v; int k;
        if (c < 0x80) { v = c; k = 1; }
        else if ((c & 0xE0) == 0xC0) { v = c & 31; k = 2; }
        else if ((c & 0xF0) == 0xE0) { v = c & 15; k = 3; }
        else if ((c & 0xF8) == 0xF0) { v = c & 7; k = 4; }
        else { v = 0xFFFD; k = 1; }
        if (i + k > n) { v = 0xFFFD; k = 1; }
        for (int j = 1; j < k; j++) {
            uint8_t t = (uint8_t)s[i + j];
            if ((t & 0xC0) != 0x80) { v = 0xFFFD; k = j; break; }
            v = (v << 6) | (t & 63);
        }
        i += k;
        if (v >= 0x10000) {
            if (d && o < cap) d[o] = (wchar_t)(0xD800 + ((v - 0x10000) >> 10));
            o++;
            v = 0xDC00 + ((v - 0x10000) & 0x3FF);
        }
        if (d && o < cap) d[o] = (wchar_t)v;
        o++;
    }
    return o;
}
EXPORT int wctomb(char* s, wchar_t c) {
    if (!s) return 0;
    return (int)u8_from_w(s, 4, &c, 1);
}
EXPORT int mbtowc(wchar_t* d, const char* s, size_t n) {
    if (!s) return 0;
    if (!n) return -1;
    if (!*s) { if (d) *d = 0; return 0; }
    uint8_t c = (uint8_t)*s;
    int k = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 1;
    if ((size_t)k > n) return -1;
    wchar_t w[2];
    w_from_u8(w, 2, s, k);
    if (d) *d = w[0];
    return k;
}
EXPORT int mblen(const char* s, size_t n) { return mbtowc(0, s, n); }
EXPORT size_t mbrtowc(wchar_t* d, const char* s, size_t n, void* st) {
    (void)st;
    if (!s) return 0;
    int r = mbtowc(d, s, n);
    return r < 0 ? (size_t)-1 : (size_t)r;
}
EXPORT int mbsinit(const void* st) { (void)st; return 1; }
EXPORT size_t wcrtomb(char* s, wchar_t c, void* st) { (void)st; char b[4]; return (size_t)wctomb(s ? s : b, c); }
EXPORT size_t mbstowcs(wchar_t* d, const char* s, size_t n) {
    size_t l = pxw_strlen(s);
    size_t w = w_from_u8(d, d ? n : 0, s, l);
    if (d && w < n) d[w] = 0;
    return d && w > n ? n : w;
}
EXPORT size_t wcstombs(char* d, const wchar_t* s, size_t n) {
    size_t l = wcslen(s);
    size_t b = u8_from_w(d, d ? n : 0, s, l);
    if (d && b < n) d[b] = 0;
    return d && b > n ? n : b;
}
EXPORT size_t mbrlen(const char* s, size_t n, void* st) { return mbrtowc(0, s, n, st); }
EXPORT wint_t btowc(int c) { return c < 0x80 && c >= 0 ? (wint_t)c : 0xFFFF; }
EXPORT int wctob(wint_t c) { return c < 0x80 ? (int)c : -1; }

// ---------------------------------------------------------------- ctype (the "C" locale)
#define CT_UPPER 0x1
#define CT_LOWER 0x2
#define CT_DIGIT 0x4
#define CT_SPACE 0x8
#define CT_PUNCT 0x10
#define CT_CONTROL 0x20
#define CT_BLANK 0x40
#define CT_HEX 0x80
#define CT_ALPHA 0x100
static unsigned short ctab[257];
EXPORT unsigned short* _pctype = ctab + 1;
EXPORT unsigned short* _pwctype = ctab + 1;
EXPORT unsigned short* __pctype_func(void) { return ctab + 1; }
EXPORT unsigned short* __pwctype_func(void) { return ctab + 1; }
static void ctype_init(void) {
    for (int c = 0; c < 256; c++) {
        unsigned short f = 0;
        if (c >= 'A' && c <= 'Z') f |= CT_UPPER | CT_ALPHA;
        if (c >= 'a' && c <= 'z') f |= CT_LOWER | CT_ALPHA;
        if (c >= '0' && c <= '9') f |= CT_DIGIT;
        if ((c >= 9 && c <= 13) || c == ' ') f |= CT_SPACE;
        if (c == ' ' || c == '\t') f |= CT_BLANK;
        if (c < 32 || c == 127) f |= CT_CONTROL;
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) f |= CT_HEX;
        if (c > 32 && c < 127 && !(f & (CT_ALPHA | CT_DIGIT))) f |= CT_PUNCT;
        ctab[c + 1] = f;
    }
}
static int ct(int c, int m) { return c >= -1 && c < 256 ? ctab[c + 1] & m : 0; }
EXPORT int _isctype(int c, int m) { return ct(c, m); }
EXPORT int isalpha(int c) { return ct(c, CT_ALPHA); }
EXPORT int isupper(int c) { return ct(c, CT_UPPER); }
EXPORT int islower(int c) { return ct(c, CT_LOWER); }
EXPORT int isdigit(int c) { return ct(c, CT_DIGIT); }
EXPORT int isxdigit(int c) { return ct(c, CT_HEX); }
EXPORT int isspace(int c) { return ct(c, CT_SPACE); }
EXPORT int ispunct(int c) { return ct(c, CT_PUNCT); }
EXPORT int isalnum(int c) { return ct(c, CT_ALPHA | CT_DIGIT); }
EXPORT int isprint(int c) { return c >= 32 && c < 127; }
EXPORT int isgraph(int c) { return c > 32 && c < 127; }
EXPORT int iscntrl(int c) { return ct(c, CT_CONTROL); }
EXPORT int isblank(int c) { return c == ' ' || c == '\t'; }
EXPORT int __isascii(int c) { return (unsigned)c < 128; }
EXPORT int __iscsym(int c) { return isalnum(c) || c == '_'; }
EXPORT int __iscsymf(int c) { return isalpha(c) || c == '_'; }
EXPORT int toupper(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
EXPORT int tolower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
EXPORT int _toupper(int c) { return c - 32; }
EXPORT int _tolower(int c) { return c + 32; }
EXPORT int __toascii(int c) { return c & 127; }
static int wct(wint_t c, int m) { return c < 256 ? ctab[c + 1] & m : (m & CT_ALPHA) && c >= 0xC0; }
EXPORT int iswctype(wint_t c, unsigned short m) { return wct(c, m); }
EXPORT int iswalpha(wint_t c) { return wct(c, CT_ALPHA); }
EXPORT int iswupper(wint_t c) { return wct(c, CT_UPPER); }
EXPORT int iswlower(wint_t c) { return wct(c, CT_LOWER); }
EXPORT int iswdigit(wint_t c) { return c >= '0' && c <= '9'; }
EXPORT int iswxdigit(wint_t c) { return wct(c, CT_HEX); }
EXPORT int iswspace(wint_t c) { return wct(c, CT_SPACE) || c == 0x3000 || c == 0xA0; }
EXPORT int iswpunct(wint_t c) { return wct(c, CT_PUNCT); }
EXPORT int iswalnum(wint_t c) { return wct(c, CT_ALPHA | CT_DIGIT); }
EXPORT int iswprint(wint_t c) { return c >= 32 && c != 127; }
EXPORT int iswgraph(wint_t c) { return c > 32 && c != 127; }
EXPORT int iswcntrl(wint_t c) { return wct(c, CT_CONTROL); }
EXPORT wint_t towupper(wint_t c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
EXPORT wint_t towlower(wint_t c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

// ---------------------------------------------------------------- numbers from text
static PXS* strsrc(PXS* f, const char* s) {
    f->buf = f->rpos = (unsigned char*)s;
    f->rend = (unsigned char*)-1;
    f->uflow = 0;
    __shlim(f, 0);
    return f;
}
static unsigned long long strtox(const char* s, char** end, int base, unsigned long long lim) {
    PXS f;
    strsrc(&f, s);
    unsigned long long y = __intscan(&f, base, 1, lim);
    off_t cnt = shcnt(&f);
    if (end) *end = (char*)s + cnt;
    return y;
}
EXPORT long strtol(const char* s, char** e, int b) { return (long)strtox(s, e, b, 0x80000000UL); }
EXPORT unsigned long strtoul(const char* s, char** e, int b) { return (unsigned long)strtox(s, e, b, 0xFFFFFFFFUL); }
EXPORT long long strtoll(const char* s, char** e, int b) { return (long long)strtox(s, e, b, 0x8000000000000000ULL); }
EXPORT unsigned long long strtoull(const char* s, char** e, int b) { return strtox(s, e, b, ~0ULL); }
EXPORT long long _strtoi64(const char* s, char** e, int b) { return strtoll(s, e, b); }
EXPORT unsigned long long _strtoui64(const char* s, char** e, int b) { return strtoull(s, e, b); }
EXPORT long long strtoimax(const char* s, char** e, int b) { return strtoll(s, e, b); }
EXPORT unsigned long long strtoumax(const char* s, char** e, int b) { return strtoull(s, e, b); }
static double strtof_(const char* s, char** end, int prec) {
    PXS f;
    strsrc(&f, s);
    double y = (double)__floatscan(&f, prec, 1);
    off_t cnt = shcnt(&f);
    if (end) *end = cnt ? (char*)s + cnt : (char*)s;
    return y;
}
EXPORT double strtod(const char* s, char** e) { return strtof_(s, e, 1); }
EXPORT float strtof(const char* s, char** e) { return (float)strtof_(s, e, 0); }
EXPORT long double strtold(const char* s, char** e) { return strtof_(s, e, 1); }
EXPORT double atof(const char* s) { return strtod(s, 0); }
EXPORT int atoi(const char* s) { return (int)strtol(s, 0, 10); }
EXPORT long atol(const char* s) { return strtol(s, 0, 10); }
EXPORT long long atoll(const char* s) { return strtoll(s, 0, 10); }
EXPORT long long _atoi64(const char* s) { return strtoll(s, 0, 10); }
EXPORT double _atof_l(const char* s, void* l) { (void)l; return strtod(s, 0); }
// wide versions: narrow the digits, then scan
static size_t w2n(char* d, size_t cap, const wchar_t* s) {
    size_t i = 0;
    for (; i + 1 < cap && s[i]; i++) d[i] = s[i] < 128 ? (char)s[i] : '?';
    d[i] = 0;
    return i;
}
EXPORT long wcstol(const wchar_t* s, wchar_t** e, int b) {
    char t[128]; char* q; w2n(t, sizeof t, s);
    long v = strtol(t, &q, b);
    if (e) *e = (wchar_t*)s + (q - t);
    return v;
}
EXPORT unsigned long wcstoul(const wchar_t* s, wchar_t** e, int b) {
    char t[128]; char* q; w2n(t, sizeof t, s);
    unsigned long v = strtoul(t, &q, b);
    if (e) *e = (wchar_t*)s + (q - t);
    return v;
}
EXPORT long long _wcstoi64(const wchar_t* s, wchar_t** e, int b) {
    char t[128]; char* q; w2n(t, sizeof t, s);
    long long v = strtoll(t, &q, b);
    if (e) *e = (wchar_t*)s + (q - t);
    return v;
}
EXPORT unsigned long long _wcstoui64(const wchar_t* s, wchar_t** e, int b) {
    char t[128]; char* q; w2n(t, sizeof t, s);
    unsigned long long v = strtoull(t, &q, b);
    if (e) *e = (wchar_t*)s + (q - t);
    return v;
}
EXPORT double wcstod(const wchar_t* s, wchar_t** e) {
    char t[512]; char* q; w2n(t, sizeof t, s);
    double v = strtod(t, &q);
    if (e) *e = (wchar_t*)s + (q - t);
    return v;
}
EXPORT int _wtoi(const wchar_t* s) { return (int)wcstol(s, 0, 10); }
EXPORT long _wtol(const wchar_t* s) { return wcstol(s, 0, 10); }
EXPORT long long _wtoi64(const wchar_t* s) { return _wcstoi64(s, 0, 10); }
EXPORT double _wtof(const wchar_t* s) { return wcstod(s, 0); }

// numbers to text
static char* utoa_(unsigned long long v, char* s, int radix, int neg) {
    char t[72]; int n = 0;
    if (radix < 2 || radix > 36) { s[0] = 0; return s; }
    do { int d = (int)(v % radix); t[n++] = (char)(d < 10 ? '0' + d : 'a' + d - 10); v /= radix; } while (v);
    char* p = s;
    if (neg) *p++ = '-';
    while (n) *p++ = t[--n];
    *p = 0;
    return s;
}
EXPORT char* _itoa(int v, char* s, int r) { return r == 10 && v < 0 ? utoa_(-(long long)v, s, r, 1) : utoa_((unsigned)v, s, r, 0); }
EXPORT char* _ltoa(long v, char* s, int r) { return _itoa((int)v, s, r); }
EXPORT char* _ultoa(unsigned long v, char* s, int r) { return utoa_(v, s, r, 0); }
EXPORT char* _i64toa(long long v, char* s, int r) { return r == 10 && v < 0 ? utoa_(0ULL - (unsigned long long)v, s, r, 1) : utoa_((unsigned long long)v, s, r, 0); }
EXPORT char* _ui64toa(unsigned long long v, char* s, int r) { return utoa_(v, s, r, 0); }
EXPORT char* itoa(int v, char* s, int r) { return _itoa(v, s, r); }
EXPORT char* ltoa(long v, char* s, int r) { return _ltoa(v, s, r); }
static wchar_t* n2w(wchar_t* d, const char* s) { size_t i = 0; for (; s[i]; i++) d[i] = (uint8_t)s[i]; d[i] = 0; return d; }
EXPORT wchar_t* _itow(int v, wchar_t* s, int r) { char t[72]; return n2w(s, _itoa(v, t, r)); }
EXPORT wchar_t* _ltow(long v, wchar_t* s, int r) { char t[72]; return n2w(s, _ltoa(v, t, r)); }
EXPORT wchar_t* _ultow(unsigned long v, wchar_t* s, int r) { char t[72]; return n2w(s, _ultoa(v, t, r)); }
EXPORT wchar_t* _i64tow(long long v, wchar_t* s, int r) { char t[72]; return n2w(s, _i64toa(v, t, r)); }
EXPORT wchar_t* _ui64tow(unsigned long long v, wchar_t* s, int r) { char t[72]; return n2w(s, _ui64toa(v, t, r)); }
EXPORT int _itoa_s(int v, char* s, size_t n, int r) { char t[72]; _itoa(v, t, r); return strcpy_s(s, n, t); }
EXPORT int _i64toa_s(long long v, char* s, size_t n, int r) { char t[72]; _i64toa(v, t, r); return strcpy_s(s, n, t); }
EXPORT int _ui64toa_s(unsigned long long v, char* s, size_t n, int r) { char t[72]; _ui64toa(v, t, r); return strcpy_s(s, n, t); }

// ---------------------------------------------------------------- stdlib odds and ends
EXPORT int abs(int v) { return v < 0 ? -v : v; }
EXPORT long labs(long v) { return v < 0 ? -v : v; }
EXPORT long long llabs(long long v) { return v < 0 ? -v : v; }
EXPORT long long _abs64(long long v) { return v < 0 ? -v : v; }
typedef struct { int quot, rem; } div_t;
typedef struct { long quot, rem; } ldiv_t;
typedef struct { long long quot, rem; } lldiv_t;
EXPORT div_t div(int a, int b) { div_t r = { a / b, a % b }; return r; }
EXPORT ldiv_t ldiv(long a, long b) { ldiv_t r = { a / b, a % b }; return r; }
EXPORT lldiv_t lldiv(long long a, long long b) { lldiv_t r = { a / b, a % b }; return r; }
EXPORT void srand(unsigned s) { td()->rnd = s; }
EXPORT int rand(void) {
    tdata_t* t = td();
    t->rnd = t->rnd * 214013u + 2531011u;
    return (int)((t->rnd >> 16) & 0x7FFF);
}
EXPORT int rand_s(unsigned* v) { if (!v) return EINVAL; q2(PX_GETRANDOM, (int64_t)(uintptr_t)v, 4); return 0; }
EXPORT unsigned short _byteswap_ushort(unsigned short v) { return (unsigned short)((v >> 8) | (v << 8)); }
EXPORT unsigned long _byteswap_ulong(unsigned long v) { return __builtin_bswap32((uint32_t)v); }
EXPORT unsigned long long _byteswap_uint64(unsigned long long v) { return __builtin_bswap64(v); }

static void swapb(uint8_t* a, uint8_t* b, size_t n) { while (n--) { uint8_t t = *a; *a++ = *b; *b++ = t; } }
static void qs(uint8_t* base, size_t n, size_t w, int (*cmp)(const void*, const void*), void* ctx,
               int (*cmps)(void*, const void*, const void*)) {
    while (n > 1) {
        if (n < 12) {
            for (size_t i = 1; i < n; i++)
                for (size_t j = i; j > 0; j--) {
                    uint8_t* a = base + (j - 1) * w; uint8_t* b = base + j * w;
                    int c = cmp ? cmp(a, b) : cmps(ctx, a, b);
                    if (c <= 0) break;
                    swapb(a, b, w);
                }
            return;
        }
        swapb(base, base + (n / 2) * w, w);       // middle as the pivot
        size_t i = 1, last = 0;
        for (; i < n; i++) {
            int c = cmp ? cmp(base + i * w, base) : cmps(ctx, base + i * w, base);
            if (c < 0) swapb(base + (++last) * w, base + i * w, w);
        }
        swapb(base, base + last * w, w);
        // the smaller side first, the bigger one by looping
        if (last < n - last - 1) { qs(base, last, w, cmp, ctx, cmps); base += (last + 1) * w; n -= last + 1; }
        else { qs(base + (last + 1) * w, n - last - 1, w, cmp, ctx, cmps); n = last; }
    }
}
EXPORT void qsort(void* b, size_t n, size_t w, int (*cmp)(const void*, const void*)) { qs((uint8_t*)b, n, w, cmp, 0, 0); }
EXPORT void qsort_s(void* b, size_t n, size_t w, int (*cmp)(void*, const void*, const void*), void* ctx) { qs((uint8_t*)b, n, w, 0, ctx, cmp); }
EXPORT void* bsearch(const void* key, const void* b, size_t n, size_t w, int (*cmp)(const void*, const void*)) {
    const uint8_t* base = (const uint8_t*)b;
    while (n) {
        const uint8_t* m = base + (n / 2) * w;
        int c = cmp(key, m);
        if (!c) return (void*)m;
        if (c > 0) { base = m + w; n -= n / 2 + 1; } else n /= 2;
    }
    return 0;
}
EXPORT void* _lfind(const void* key, const void* b, unsigned* n, unsigned w, int (*cmp)(const void*, const void*)) {
    for (unsigned i = 0; i < *n; i++) if (!cmp(key, (const uint8_t*)b + i * w)) return (uint8_t*)b + i * w;
    return 0;
}

// ---------------------------------------------------------------- low-level files (_open, _read...)
#define O_RDONLY 0x0000
#define O_WRONLY 0x0001
#define O_RDWR   0x0002
#define O_APPEND 0x0008
#define O_CREAT  0x0100
#define O_TRUNC  0x0200
#define O_EXCL   0x0400
#define O_TEXT   0x4000
#define O_BINARY 0x8000
#define NFD 256
typedef struct { HANDLE h; int flags; int open; int tty; int lastcr; } fd_t;
static fd_t fdt[NFD];
static uint8_t fdlock[40];
static int fd_new(HANDLE h, int flags) {
    EnterCriticalSection(fdlock);
    for (int i = 3; i < NFD; i++)
        if (!fdt[i].open) {
            fdt[i].h = h; fdt[i].flags = flags; fdt[i].open = 1; fdt[i].lastcr = 0;
            fdt[i].tty = GetFileType(h) == 2;
            LeaveCriticalSection(fdlock);
            return i;
        }
    LeaveCriticalSection(fdlock);
    return seterr(EMFILE);
}
static fd_t* fd_get(int fd) { return fd >= 0 && fd < NFD && fdt[fd].open ? &fdt[fd] : 0; }
static int text_mode(int flags) { return (flags & O_TEXT) || (!(flags & O_BINARY) && !(_fmode & O_BINARY)); }

EXPORT int _open(const char* path, int flags, ...) {
    DWORD acc = (flags & 3) == O_RDONLY ? 0x80000000u : (flags & 3) == O_WRONLY ? 0x40000000u : 0xC0000000u;
    DWORD disp;
    if (flags & O_CREAT) disp = (flags & O_EXCL) ? 1 : (flags & O_TRUNC) ? 2 : 4;   // NEW, ALWAYS, OPEN_ALWAYS
    else disp = (flags & O_TRUNC) ? 5 : 3;                                          // TRUNCATE_EXISTING, OPEN_EXISTING
    HANDLE h = CreateFileA(path, acc, 3, 0, disp, 0x80, 0);
    if (h == INVALID_HANDLE_VALUE) return seterr(err_from_win());
    int fd = fd_new(h, flags);
    if (fd < 0) CloseHandle(h);
    return fd;
}
EXPORT int _sopen(const char* path, int flags, int share, ...) { (void)share; return _open(path, flags); }
EXPORT int _sopen_s(int* fd, const char* path, int flags, int share, int pm) { (void)share; (void)pm; *fd = _open(path, flags); return *fd < 0 ? td()->err : 0; }
static char* w2u(const wchar_t* w) {
    size_t n = wcslen(w);
    size_t b = u8_from_w(0, 0, w, n);
    char* s = (char*)malloc(b + 1);
    if (!s) return 0;
    u8_from_w(s, b, w, n);
    s[b] = 0;
    return s;
}
EXPORT int _wopen(const wchar_t* path, int flags, ...) {
    char* p = w2u(path);
    if (!p) return seterr(ENOMEM);
    int r = _open(p, flags);
    free(p);
    return r;
}
EXPORT int _close(int fd) {
    fd_t* f = fd_get(fd);
    if (!f) return seterr(EBADF);
    if (fd > 2) CloseHandle(f->h);
    f->open = 0;
    return 0;
}
EXPORT int _write(int fd, const void* buf, unsigned n) {
    fd_t* f = fd_get(fd);
    if (!f) return seterr(EBADF);
    if (f->flags & O_APPEND) SetFilePointerEx(f->h, 0, 0, 2);
    DWORD w = 0;
    if (!text_mode(f->flags) || f->tty) {
        // binary, or our terminal (which takes \n as it is)
        if (!WriteFile(f->h, buf, n, &w, 0)) return seterr(err_from_win());
        return (int)w;
    }
    // text mode on a file: \n becomes \r\n, as on Windows
    const char* s = (const char*)buf;
    char t[1024];
    unsigned i = 0, done = 0;
    while (i < n) {
        unsigned k = 0;
        while (i < n && k < sizeof t - 1) {
            if (s[i] == '\n') t[k++] = '\r';
            t[k++] = s[i++];
        }
        if (!WriteFile(f->h, t, k, &w, 0) || w != k) return done ? (int)done : seterr(err_from_win());
        done = i;
    }
    return (int)done;
}
EXPORT int _read(int fd, void* buf, unsigned n) {
    fd_t* f = fd_get(fd);
    if (!f) return seterr(EBADF);
    DWORD r = 0;
    if (!ReadFile(f->h, buf, n, &r, 0)) {
        if (GetLastError() == 109) return 0;     // broken pipe: the end
        return seterr(err_from_win());
    }
    if (!text_mode(f->flags) || !r) return (int)r;
    // text mode: \r\n becomes \n
    char* s = (char*)buf;
    unsigned o = 0;
    for (unsigned i = 0; i < r; i++) {
        if (s[i] == '\r' && i + 1 < r && s[i + 1] == '\n') continue;
        if (s[i] == 0x1A && !f->tty) { SetFilePointerEx(f->h, (int64_t)i - (int64_t)r, 0, 1); break; }
        s[o++] = s[i];
    }
    if (!o && r) return _read(fd, buf, n);
    return (int)o;
}
EXPORT long long _lseeki64(int fd, long long off, int whence) {
    fd_t* f = fd_get(fd);
    if (!f) return seterr(EBADF);
    int64_t np = 0;
    if (!SetFilePointerEx(f->h, off, &np, (DWORD)whence)) return seterr(err_from_win());
    return np;
}
EXPORT long _lseek(int fd, long off, int whence) {
    long long r = _lseeki64(fd, off, whence);
    if (r > 0x7FFFFFFF) return seterr(EINVAL);
    return (long)r;
}
EXPORT long long _telli64(int fd) { return _lseeki64(fd, 0, 1); }
EXPORT long _tell(int fd) { return _lseek(fd, 0, 1); }
EXPORT int _eof(int fd) {
    long long p = _lseeki64(fd, 0, 1), e = _lseeki64(fd, 0, 2);
    _lseeki64(fd, p, 0);
    return p >= e;
}
EXPORT long long _filelengthi64(int fd) {
    fd_t* f = fd_get(fd);
    int64_t n = 0;
    if (!f || !GetFileSizeEx(f->h, &n)) return seterr(EBADF);
    return n;
}
EXPORT long _filelength(int fd) { return (long)_filelengthi64(fd); }
EXPORT int _chsize_s(int fd, long long n) {
    fd_t* f = fd_get(fd);
    if (!f) return EBADF;
    long long p = _lseeki64(fd, 0, 1);
    _lseeki64(fd, n, 0);
    BOOL ok = SetEndOfFile(f->h);
    _lseeki64(fd, p, 0);
    return ok ? 0 : EINVAL;
}
EXPORT int _chsize(int fd, long n) { return _chsize_s(fd, n) ? -1 : 0; }
EXPORT int _commit(int fd) { fd_t* f = fd_get(fd); if (!f) return seterr(EBADF); FlushFileBuffers(f->h); return 0; }
EXPORT int _isatty(int fd) { fd_t* f = fd_get(fd); return f ? f->tty : 0; }
EXPORT int _setmode(int fd, int mode) {
    fd_t* f = fd_get(fd);
    if (!f) return seterr(EBADF);
    int old = text_mode(f->flags) ? O_TEXT : O_BINARY;
    f->flags = (f->flags & ~(O_TEXT | O_BINARY)) | (mode & (O_TEXT | O_BINARY));
    return old;
}
EXPORT intptr_t _get_osfhandle(int fd) { fd_t* f = fd_get(fd); if (!f) { seterr(EBADF); return -1; } return (intptr_t)f->h; }
EXPORT int _open_osfhandle(intptr_t h, int flags) { return fd_new((HANDLE)h, flags); }
EXPORT int _dup(int fd) {
    fd_t* f = fd_get(fd);
    if (!f) return seterr(EBADF);
    return fd_new(f->h, f->flags);
}
EXPORT int _dup2(int a, int b) {
    fd_t* f = fd_get(a);
    if (!f || b < 0 || b >= NFD) return seterr(EBADF);
    if (fdt[b].open && b > 2) CloseHandle(fdt[b].h);
    fdt[b] = *f;
    return 0;
}
EXPORT int _locking(int fd, int mode, long n) { (void)fd; (void)mode; (void)n; return 0; }
EXPORT int _pipe(int* fds, unsigned size, int mode) { (void)fds; (void)size; (void)mode; return seterr(EINVAL); }

// paths and folders
EXPORT int _access(const char* p, int mode) {
    DWORD a = GetFileAttributesA(p);
    if (a == 0xFFFFFFFF) return seterr(ENOENT);
    if ((mode & 2) && (a & 1)) return seterr(EACCES);
    return 0;
}
EXPORT int _access_s(const char* p, int mode) { return _access(p, mode) ? td()->err : 0; }
EXPORT int _waccess(const wchar_t* p, int mode) { char* s = w2u(p); int r = s ? _access(s, mode) : -1; free(s); return r; }
EXPORT int _unlink(const char* p) { return DeleteFileA(p) ? 0 : seterr(err_from_win()); }
EXPORT int remove(const char* p) { return _unlink(p); }
EXPORT int _wunlink(const wchar_t* p) { char* s = w2u(p); int r = s ? _unlink(s) : -1; free(s); return r; }
EXPORT int _wremove(const wchar_t* p) { return _wunlink(p); }
EXPORT int rename(const char* a, const char* b) { return MoveFileExA(a, b, 0) ? 0 : seterr(err_from_win()); }
EXPORT int _wrename(const wchar_t* a, const wchar_t* b) {
    char* x = w2u(a); char* y = w2u(b);
    int r = x && y ? rename(x, y) : -1;
    free(x); free(y);
    return r;
}
EXPORT int _mkdir(const char* p) { return CreateDirectoryA(p, 0) ? 0 : seterr(err_from_win()); }
EXPORT int _wmkdir(const wchar_t* p) { char* s = w2u(p); int r = s ? _mkdir(s) : -1; free(s); return r; }
EXPORT int _rmdir(const char* p) { return RemoveDirectoryA(p) ? 0 : seterr(err_from_win()); }
EXPORT int _chdir(const char* p) { return SetCurrentDirectoryA(p) ? 0 : seterr(err_from_win()); }
EXPORT int _wchdir(const wchar_t* p) { char* s = w2u(p); int r = s ? _chdir(s) : -1; free(s); return r; }
EXPORT char* _getcwd(char* buf, int n) {
    char t[520];
    DWORD l = GetCurrentDirectoryA(sizeof t, t);
    if (!l || l >= sizeof t) { seterr(ERANGE); return 0; }
    if (!buf) { buf = (char*)malloc(n > (int)l ? (size_t)n : l + 1); if (!buf) return 0; }
    else if ((DWORD)n <= l) { seterr(ERANGE); return 0; }
    pxw_memcpy(buf, t, l + 1);
    return buf;
}
EXPORT char* _getdcwd(int drive, char* buf, int n) { (void)drive; return _getcwd(buf, n); }
EXPORT int _getdrive(void) { return 3; }
EXPORT char* _fullpath(char* out, const char* p, size_t n) {
    char t[520];
    if (p[0] == '/' || p[0] == '\\' || (p[0] && p[1] == ':')) { if (pxw_strlen(p) >= sizeof t) return 0; strcpy(t, p); }
    else {
        DWORD l = GetCurrentDirectoryA(sizeof t, t);
        if (!l || l + pxw_strlen(p) + 2 > sizeof t) return 0;
        if (t[l - 1] != '\\' && t[l - 1] != '/') t[l++] = '\\';
        strcpy(t + l, p);
    }
    size_t l = pxw_strlen(t);
    if (!out) { out = (char*)malloc(l + 1); if (!out) return 0; }
    else if (l >= n) { seterr(ERANGE); return 0; }
    pxw_memcpy(out, t, l + 1);
    return out;
}
EXPORT void _splitpath(const char* p, char* drv, char* dir, char* name, char* ext) {
    const char* s = p;
    if (s[0] && s[1] == ':') { if (drv) { drv[0] = s[0]; drv[1] = ':'; drv[2] = 0; } s += 2; } else if (drv) drv[0] = 0;
    const char* slash = 0; const char* dot = 0;
    for (const char* q = s; *q; q++) { if (*q == '/' || *q == '\\') slash = q; else if (*q == '.') dot = q; }
    const char* nm = slash ? slash + 1 : s;
    if (dot && dot < nm) dot = 0;
    if (dir) { size_t l = (size_t)(nm - s); pxw_memcpy(dir, s, l); dir[l] = 0; }
    const char* e = dot ? dot : nm + pxw_strlen(nm);
    if (name) { size_t l = (size_t)(e - nm); pxw_memcpy(name, nm, l); name[l] = 0; }
    if (ext) strcpy(ext, dot ? dot : "");
}
EXPORT void _makepath(char* out, const char* drv, const char* dir, const char* name, const char* ext) {
    out[0] = 0;
    if (drv && *drv) { strncat(out, drv, 1); strcat(out, ":"); }
    if (dir && *dir) { strcat(out, dir); char c = out[pxw_strlen(out) - 1]; if (c != '\\' && c != '/') strcat(out, "\\"); }
    if (name) strcat(out, name);
    if (ext && *ext) { if (*ext != '.') strcat(out, "."); strcat(out, ext); }
}

// _stat: Windows layouts (x64)
typedef struct { uint32_t dev; uint16_t ino, mode; int16_t nlink, uid, gid; uint32_t rdev; int32_t size; int64_t at, mt, ct; } st64i32_t;
typedef struct { uint32_t dev; uint16_t ino, mode; int16_t nlink, uid, gid; uint32_t rdev; int64_t size; int64_t at, mt, ct; } st64_t;
typedef struct { uint32_t dev; uint16_t ino, mode; int16_t nlink, uid, gid; uint32_t rdev; int32_t size; int32_t at, mt, ct; } st32_t;
static int stat_fill(const char* p, HANDLE hf, st64_t* s) {
    pxw_memset(s, 0, sizeof *s);
    DWORD a;
    int64_t size = 0;
    if (p) {
        a = GetFileAttributesA(p);
        if (a == 0xFFFFFFFF) return seterr(ENOENT);
        if (!(a & 0x10)) {
            HANDLE h = CreateFileA(p, 0x80000000u, 7, 0, 3, 0, 0);
            if (h != INVALID_HANDLE_VALUE) { GetFileSizeEx(h, &size); CloseHandle(h); }
        }
    } else {
        a = 0;
        if (GetFileType(hf) == 2) a = 0x40;     // a character device
        else GetFileSizeEx(hf, &size);
    }
    uint16_t mode = (a & 0x10) ? 0x4000 | 0111 : (a & 0x40) ? 0x2000 : 0x8000;
    mode |= 0444 | ((a & 1) ? 0 : 0222);
    s->mode = mode;
    s->nlink = 1;
    s->dev = s->rdev = 2;     // drive C
    s->size = size;
    uint64_t ft; GetSystemTimeAsFileTime(&ft);
    s->at = s->mt = s->ct = (int64_t)(ft / 10000000ULL) - 11644473600LL;
    return 0;
}
EXPORT int _stat64(const char* p, st64_t* s) { return stat_fill(p, 0, s); }
EXPORT int _stati64(const char* p, st64_t* s) { return stat_fill(p, 0, s); }
EXPORT int _stat(const char* p, st64i32_t* o) {
    st64_t s; if (stat_fill(p, 0, &s)) return -1;
    o->dev = s.dev; o->ino = s.ino; o->mode = s.mode; o->nlink = s.nlink; o->uid = o->gid = 0; o->rdev = s.rdev;
    o->size = (int32_t)s.size; o->at = s.at; o->mt = s.mt; o->ct = s.ct;
    return 0;
}
EXPORT int _stat32(const char* p, st32_t* o) {
    st64_t s; if (stat_fill(p, 0, &s)) return -1;
    o->dev = s.dev; o->ino = s.ino; o->mode = s.mode; o->nlink = s.nlink; o->uid = o->gid = 0; o->rdev = s.rdev;
    o->size = (int32_t)s.size; o->at = (int32_t)s.at; o->mt = (int32_t)s.mt; o->ct = (int32_t)s.ct;
    return 0;
}
EXPORT int _stat64i32(const char* p, st64i32_t* o) { return _stat(p, o); }
EXPORT int _fstat64(int fd, st64_t* s) { fd_t* f = fd_get(fd); if (!f) return seterr(EBADF); return stat_fill(0, f->h, s); }
EXPORT int _fstati64(int fd, st64_t* s) { return _fstat64(fd, s); }
EXPORT int _fstat(int fd, st64i32_t* o) {
    st64_t s; if (_fstat64(fd, &s)) return -1;
    o->dev = s.dev; o->ino = s.ino; o->mode = s.mode; o->nlink = s.nlink; o->uid = o->gid = 0; o->rdev = s.rdev;
    o->size = (int32_t)s.size; o->at = s.at; o->mt = s.mt; o->ct = s.ct;
    return 0;
}
EXPORT int _fstat64i32(int fd, st64i32_t* o) { return _fstat(fd, o); }
EXPORT int _wstat64(const wchar_t* p, st64_t* s) { char* x = w2u(p); int r = x ? _stat64(x, s) : -1; free(x); return r; }
EXPORT int _wstati64(const wchar_t* p, st64_t* s) { return _wstat64(p, s); }
EXPORT int _wstat(const wchar_t* p, st64i32_t* s) { char* x = w2u(p); int r = x ? _stat(x, s) : -1; free(x); return r; }
EXPORT int _chmod(const char* p, int mode) { (void)mode; return GetFileAttributesA(p) == 0xFFFFFFFF ? seterr(ENOENT) : 0; }
EXPORT int _umask(int m) { (void)m; return 0; }

// ---------------------------------------------------------------- stdio
// The FILE that Windows programs see is msvcrt's 48-byte one. Its _cnt stays 0, so any
// inline getc/putc macro falls through to _filbuf/_flsbuf; our own state is beside it.
typedef struct { char* _ptr; int _cnt; char* _base; int _flag; int _file; int _charbuf; int _bufsiz; char* _tmpfname; } MSFILE;
#define IOREAD 0x1
#define IOWRT 0x2
#define IOMYBUF 0x8
#define IOEOF 0x10
#define IOERR 0x20
#define IOSTRG 0x40
#define IORW 0x80
#define IOFBF 0x0000
#define IOLBF 0x0040
#define IONBF 0x0004
#define NIOB 512
typedef struct {
    uint8_t lock[40];
    char* buf;
    int bufsz, bmode;
    int rpos, rlen, wlen;
    int unget;
    int used;
    char tmpname[16];
} fst_t;
EXPORT MSFILE _iob[NIOB];
static fst_t fst[NIOB];
static uint8_t ioblock[40];
EXPORT MSFILE* __iob_func(void) { return _iob; }
EXPORT MSFILE* __acrt_iob_func(unsigned i) { return &_iob[i]; }
EXPORT MSFILE* __p__iob(void) { return _iob; }
static fst_t* S(MSFILE* f) { return &fst[f - _iob]; }
static int is_iob(MSFILE* f) { return f >= _iob && f < _iob + NIOB; }
EXPORT void _lock_file(MSFILE* f) { if (is_iob(f)) EnterCriticalSection(S(f)->lock); }
EXPORT void _unlock_file(MSFILE* f) { if (is_iob(f)) LeaveCriticalSection(S(f)->lock); }

static int f_flushw(MSFILE* f) {
    fst_t* s = S(f);
    int off = 0;
    while (off < s->wlen) {
        int w = _write(f->_file, s->buf + off, (unsigned)(s->wlen - off));
        if (w <= 0) { f->_flag |= IOERR; s->wlen = 0; return -1; }
        off += w;
    }
    s->wlen = 0;
    return 0;
}
static void f_dropr(MSFILE* f) {
    // leaving reading: give back what was read ahead, so the file position is right
    fst_t* s = S(f);
    int back = s->rlen - s->rpos + (s->unget >= 0);
    if (back && !(f->_flag & IOSTRG)) _lseeki64(f->_file, -back, 1);
    s->rpos = s->rlen = 0;
    s->unget = -1;
}
static int f_flush(MSFILE* f) {
    fst_t* s = S(f);
    if (s->wlen) return f_flushw(f);
    if (s->rlen || s->unget >= 0) f_dropr(f);
    return 0;
}
static int f_getbuf(MSFILE* f) {
    fst_t* s = S(f);
    if (s->buf || s->bmode == IONBF) return 0;
    s->bufsz = 4096;
    s->buf = (char*)malloc((size_t)s->bufsz);
    if (!s->buf) { s->bmode = IONBF; return 0; }
    f->_flag |= IOMYBUF;
    return 0;
}
static size_t f_write(MSFILE* f, const char* p, size_t n) {
    fst_t* s = S(f);
    if (!(f->_flag & (IOWRT | IORW))) { f->_flag |= IOERR; seterr(EBADF); return 0; }
    if (s->rlen || s->unget >= 0) f_dropr(f);
    f_getbuf(f);
    if (s->bmode == IONBF || !s->buf) {
        size_t done = 0;
        while (done < n) {
            unsigned k = n - done > 0x40000000 ? 0x40000000 : (unsigned)(n - done);
            int w = _write(f->_file, p + done, k);
            if (w <= 0) { f->_flag |= IOERR; break; }
            done += (size_t)w;
        }
        return done;
    }
    size_t done = 0;
    while (done < n) {
        if (s->wlen == s->bufsz && f_flushw(f)) return done;
        size_t room = (size_t)(s->bufsz - s->wlen);
        if (!s->wlen && n - done >= (size_t)s->bufsz) {
            // a big write goes straight out
            int w = _write(f->_file, p + done, (unsigned)(n - done > 0x40000000 ? 0x40000000 : n - done));
            if (w <= 0) { f->_flag |= IOERR; return done; }
            done += (size_t)w;
            continue;
        }
        size_t k = n - done < room ? n - done : room;
        pxw_memcpy(s->buf + s->wlen, p + done, k);
        s->wlen += (int)k;
        done += k;
    }
    if (s->bmode == IOLBF && memchr(p, '\n', n)) f_flushw(f);
    return done;
}
static int f_fill(MSFILE* f) {
    fst_t* s = S(f);
    if (s->wlen && f_flushw(f)) return -1;
    if (f->_flag & IOSTRG) { f->_flag |= IOEOF; return -1; }
    f_getbuf(f);
    char one;
    char* b = s->buf ? s->buf : &one;
    int r = _read(f->_file, b, s->buf ? (unsigned)s->bufsz : 1);
    if (r <= 0) { f->_flag |= r < 0 ? IOERR : IOEOF; return -1; }
    if (!s->buf) { s->unget = (uint8_t)one; return 0; }
    s->rpos = 0; s->rlen = r;
    return 0;
}
static int f_getc(MSFILE* f) {
    fst_t* s = S(f);
    if (!(f->_flag & (IOREAD | IORW))) { f->_flag |= IOERR; return -1; }
    if (s->unget >= 0) { int c = s->unget; s->unget = -1; return c; }
    if (s->rpos >= s->rlen && f_fill(f)) return -1;
    if (s->unget >= 0) { int c = s->unget; s->unget = -1; return c; }
    return (uint8_t)s->buf[s->rpos++];
}
static size_t f_read(MSFILE* f, char* p, size_t n) {
    fst_t* s = S(f);
    if (!(f->_flag & (IOREAD | IORW))) { f->_flag |= IOERR; return 0; }
    size_t done = 0;
    if (n && s->unget >= 0) { p[done++] = (char)s->unget; s->unget = -1; }
    while (done < n) {
        if (s->rpos < s->rlen) {
            size_t k = (size_t)(s->rlen - s->rpos);
            if (k > n - done) k = n - done;
            pxw_memcpy(p + done, s->buf + s->rpos, k);
            s->rpos += (int)k; done += k;
            continue;
        }
        if (s->wlen && f_flushw(f)) break;
        if (f->_flag & IOSTRG) break;
        if (n - done >= 4096 || s->bmode == IONBF) {
            int r = _read(f->_file, p + done, (unsigned)(n - done > 0x40000000 ? 0x40000000 : n - done));
            if (r <= 0) { f->_flag |= r < 0 ? IOERR : IOEOF; break; }
            done += (size_t)r;
            if (fdt[f->_file].tty) break;        // the terminal gives a line at a time
            continue;
        }
        if (f_fill(f)) break;
        if (s->unget >= 0) { p[done++] = (char)s->unget; s->unget = -1; }
    }
    return done;
}

EXPORT int fflush(MSFILE* f) {
    if (!f) {
        int r = 0;
        for (int i = 0; i < NIOB; i++)
            if (fst[i].used && fst[i].wlen) { _lock_file(&_iob[i]); r |= f_flush(&_iob[i]); _unlock_file(&_iob[i]); }
        return r ? -1 : 0;
    }
    if (!is_iob(f)) return -1;
    _lock_file(f);
    int r = f_flush(f);
    _unlock_file(f);
    return r;
}
EXPORT int _flushall(void) { fflush(0); return 0; }
EXPORT size_t fwrite(const void* p, size_t sz, size_t n, MSFILE* f) {
    if (!sz || !n) return 0;
    _lock_file(f);
    size_t w = f_write(f, (const char*)p, sz * n);
    _unlock_file(f);
    return w / sz;
}
EXPORT size_t _fwrite_nolock(const void* p, size_t sz, size_t n, MSFILE* f) { return sz && n ? f_write(f, (const char*)p, sz * n) / sz : 0; }
EXPORT size_t fread(void* p, size_t sz, size_t n, MSFILE* f) {
    if (!sz || !n) return 0;
    _lock_file(f);
    size_t r = f_read(f, (char*)p, sz * n);
    _unlock_file(f);
    return r / sz;
}
EXPORT size_t _fread_nolock(void* p, size_t sz, size_t n, MSFILE* f) { return sz && n ? f_read(f, (char*)p, sz * n) / sz : 0; }
EXPORT int fputc(int c, MSFILE* f) {
    char ch = (char)c;
    _lock_file(f);
    size_t w = f_write(f, &ch, 1);
    _unlock_file(f);
    return w == 1 ? (uint8_t)ch : -1;
}
EXPORT int putc(int c, MSFILE* f) { return fputc(c, f); }
EXPORT int _fputc_nolock(int c, MSFILE* f) { char ch = (char)c; return f_write(f, &ch, 1) == 1 ? (uint8_t)ch : -1; }
EXPORT int _putc_nolock(int c, MSFILE* f) { return _fputc_nolock(c, f); }
EXPORT int putchar(int c) { return fputc(c, &_iob[1]); }
EXPORT int _fputchar(int c) { return putchar(c); }
EXPORT int _flsbuf(int c, MSFILE* f) { return fputc(c, f); }
EXPORT int fputs(const char* s, MSFILE* f) {
    size_t n = pxw_strlen(s);
    _lock_file(f);
    size_t w = f_write(f, s, n);
    _unlock_file(f);
    return w == n ? 0 : -1;
}
EXPORT int puts(const char* s) {
    MSFILE* f = &_iob[1];
    size_t n = pxw_strlen(s);
    _lock_file(f);
    int fl = S(f)->bmode;
    if (fl == IONBF) { S(f)->bmode = IOLBF; f_getbuf(f); }    // one write for the line and its \n
    size_t w = f_write(f, s, n) + f_write(f, "\n", 1);
    if (fl == IONBF) { f_flushw(f); S(f)->bmode = IONBF; }
    _unlock_file(f);
    return w == n + 1 ? 0 : -1;
}
EXPORT int fgetc(MSFILE* f) {
    _lock_file(f);
    int c = f_getc(f);
    _unlock_file(f);
    return c;
}
EXPORT int getc(MSFILE* f) { return fgetc(f); }
EXPORT int _fgetc_nolock(MSFILE* f) { return f_getc(f); }
EXPORT int _getc_nolock(MSFILE* f) { return f_getc(f); }
EXPORT int getchar(void) { return fgetc(&_iob[0]); }
EXPORT int _fgetchar(void) { return getchar(); }
EXPORT int _filbuf(MSFILE* f) { return fgetc(f); }
EXPORT int ungetc(int c, MSFILE* f) {
    if (c == -1) return -1;
    _lock_file(f);
    fst_t* s = S(f);
    if (s->wlen) f_flushw(f);
    int r = -1;
    if (s->rpos > 0 && s->unget < 0) { s->buf[--s->rpos] = (char)c; r = (uint8_t)c; }
    else if (s->unget < 0) { s->unget = (uint8_t)c; r = (uint8_t)c; }
    if (r >= 0) f->_flag &= ~IOEOF;
    _unlock_file(f);
    return r;
}
EXPORT char* fgets(char* s, int n, MSFILE* f) {
    if (n <= 0) return 0;
    _lock_file(f);
    int i = 0;
    while (i < n - 1) {
        int c = f_getc(f);
        if (c < 0) break;
        s[i++] = (char)c;
        if (c == '\n') break;
    }
    _unlock_file(f);
    if (!i) return 0;
    s[i] = 0;
    return s;
}
EXPORT char* gets(char* s) {
    MSFILE* f = &_iob[0];
    _lock_file(f);
    int i = 0, c;
    while ((c = f_getc(f)) >= 0 && c != '\n') s[i++] = (char)c;
    _unlock_file(f);
    if (c < 0 && !i) return 0;
    s[i] = 0;
    return s;
}
EXPORT int feof(MSFILE* f) { return f->_flag & IOEOF; }
EXPORT int ferror(MSFILE* f) { return f->_flag & IOERR; }
EXPORT void clearerr(MSFILE* f) { f->_flag &= ~(IOEOF | IOERR); }
EXPORT int _fileno(MSFILE* f) { return f->_file; }
EXPORT int fileno(MSFILE* f) { return f->_file; }
EXPORT int setvbuf(MSFILE* f, char* buf, int mode, size_t size) {
    _lock_file(f);
    f_flush(f);
    fst_t* s = S(f);
    if ((f->_flag & IOMYBUF) && s->buf) free(s->buf);
    s->buf = 0; f->_flag &= ~IOMYBUF;
    s->bmode = mode == IONBF ? IONBF : mode == IOLBF ? IOLBF : IOFBF;
    if (s->bmode != IONBF) {
        if (size < 2 || size > 0x7FFFFFFF) size = 4096;
        if (buf) s->buf = buf;
        else { s->buf = (char*)malloc(size); if (s->buf) f->_flag |= IOMYBUF; else s->bmode = IONBF; }
        s->bufsz = (int)size;
    }
    _unlock_file(f);
    return 0;
}
EXPORT void setbuf(MSFILE* f, char* buf) { setvbuf(f, buf, buf ? IOFBF : IONBF, 512); }
EXPORT long long _ftelli64(MSFILE* f) {
    _lock_file(f);
    fst_t* s = S(f);
    long long p = _lseeki64(f->_file, 0, 1);
    if (p >= 0) p += s->wlen - (s->rlen - s->rpos) - (s->unget >= 0);
    _unlock_file(f);
    return p;
}
EXPORT long ftell(MSFILE* f) { return (long)_ftelli64(f); }
EXPORT int _fseeki64(MSFILE* f, long long off, int whence) {
    _lock_file(f);
    f_flush(f);
    long long r = _lseeki64(f->_file, off, whence);
    if (r >= 0) f->_flag &= ~IOEOF;
    _unlock_file(f);
    return r < 0 ? -1 : 0;
}
EXPORT int fseek(MSFILE* f, long off, int whence) { return _fseeki64(f, off, whence); }
EXPORT int fgetpos(MSFILE* f, long long* p) { *p = _ftelli64(f); return *p < 0 ? -1 : 0; }
EXPORT int fsetpos(MSFILE* f, const long long* p) { return _fseeki64(f, *p, 0); }
EXPORT void rewind(MSFILE* f) { _fseeki64(f, 0, 0); clearerr(f); }

static MSFILE* f_new(int fd, int flag, int bmode) {
    EnterCriticalSection(ioblock);
    for (int i = 3; i < NIOB; i++)
        if (!fst[i].used) {
            fst_t* s = &fst[i];
            MSFILE* f = &_iob[i];
            pxw_memset(f, 0, sizeof *f);
            uint8_t keep[40];
            pxw_memcpy(keep, s->lock, 40);
            pxw_memset(s, 0, sizeof *s);
            pxw_memcpy(s->lock, keep, 40);
            s->used = 1; s->unget = -1; s->bmode = bmode;
            f->_file = fd; f->_flag = flag;
            LeaveCriticalSection(ioblock);
            return f;
        }
    LeaveCriticalSection(ioblock);
    seterr(EMFILE);
    return 0;
}
static int mode_flags(const char* m, int* flag) {
    int o, fl;
    switch (*m) {
    case 'r': o = O_RDONLY; fl = IOREAD; break;
    case 'w': o = O_WRONLY | O_CREAT | O_TRUNC; fl = IOWRT; break;
    case 'a': o = O_WRONLY | O_CREAT | O_APPEND; fl = IOWRT; break;
    default: return -1;
    }
    for (m++; *m; m++) {
        if (*m == '+') { o = (o & ~3) | O_RDWR; fl = IORW; }
        else if (*m == 'b') o |= O_BINARY;
        else if (*m == 't') o |= O_TEXT;
        else if (*m == 'x') o |= O_EXCL;
    }
    *flag = fl;
    return o;
}
EXPORT MSFILE* fopen(const char* path, const char* mode) {
    int fl, o = mode_flags(mode, &fl);
    if (o < 0) { seterr(EINVAL); return 0; }
    int fd = _open(path, o);
    if (fd < 0) return 0;
    MSFILE* f = f_new(fd, fl, IOFBF);
    if (!f) _close(fd);
    return f;
}
EXPORT int fopen_s(MSFILE** out, const char* path, const char* mode) { *out = fopen(path, mode); return *out ? 0 : td()->err; }
EXPORT MSFILE* _fsopen(const char* path, const char* mode, int share) { (void)share; return fopen(path, mode); }
EXPORT MSFILE* _wfopen(const wchar_t* path, const wchar_t* mode) {
    char m[16]; w2n(m, sizeof m, mode);
    char* p = w2u(path);
    if (!p) { seterr(ENOMEM); return 0; }
    MSFILE* f = fopen(p, m);
    free(p);
    return f;
}
EXPORT int _wfopen_s(MSFILE** out, const wchar_t* path, const wchar_t* mode) { *out = _wfopen(path, mode); return *out ? 0 : td()->err; }
EXPORT MSFILE* _wfsopen(const wchar_t* path, const wchar_t* mode, int share) { (void)share; return _wfopen(path, mode); }
EXPORT MSFILE* _fdopen(int fd, const char* mode) {
    int fl;
    if (mode_flags(mode, &fl) < 0 || !fd_get(fd)) { seterr(EINVAL); return 0; }
    return f_new(fd, fl, fdt[fd].tty ? IONBF : IOFBF);
}
EXPORT MSFILE* _wfdopen(int fd, const wchar_t* mode) { char m[16]; w2n(m, sizeof m, mode); return _fdopen(fd, m); }
EXPORT int fclose(MSFILE* f) {
    if (!is_iob(f)) return -1;
    _lock_file(f);
    fst_t* s = S(f);
    int r = f_flush(f);
    if (f - _iob > 2) {
        r |= _close(f->_file);
        if ((f->_flag & IOMYBUF) && s->buf) free(s->buf);
        s->buf = 0;
        if (s->tmpname[0]) _unlink(s->tmpname);
        f->_flag = 0;
        s->used = 0;
    }
    _unlock_file(f);
    return r ? -1 : 0;
}
EXPORT int _fcloseall(void) {
    int n = 0;
    for (int i = 3; i < NIOB; i++) if (fst[i].used) { fclose(&_iob[i]); n++; }
    return n;
}
EXPORT MSFILE* freopen(const char* path, const char* mode, MSFILE* f) {
    int fl, o = mode_flags(mode, &fl);
    if (o < 0) return 0;
    _lock_file(f);
    f_flush(f);
    if (path) {
        int fd = _open(path, o);
        if (fd < 0) { _unlock_file(f); return 0; }
        if (f - _iob <= 2) { _dup2(fd, f->_file); fdt[fd].open = 0; } else { _close(f->_file); f->_file = fd; }
    }
    f->_flag = fl;
    S(f)->used = 1;
    _unlock_file(f);
    return f;
}
EXPORT int freopen_s(MSFILE** out, const char* path, const char* mode, MSFILE* f) { *out = freopen(path, mode, f); return *out ? 0 : td()->err; }
EXPORT MSFILE* tmpfile(void) {
    static volatile int seq;
    char name[16] = "\\PXTMP0000.TMP";
    int n = __atomic_add_fetch(&seq, 1, __ATOMIC_RELAXED) + (int)(GetCurrentProcessId() * 37);
    for (int i = 9; i >= 6; i--) { name[i] = (char)('0' + n % 10); n /= 10; }
    MSFILE* f = fopen(name, "w+b");
    if (f) strcpy(S(f)->tmpname, name);
    return f;
}
EXPORT char* tmpnam(char* s) {
    static char b[16];
    static volatile int seq;
    if (!s) s = b;
    int n = __atomic_add_fetch(&seq, 1, __ATOMIC_RELAXED);
    strcpy(s, "\\PXT0000.TMP");
    for (int i = 7; i >= 4; i--) { s[i] = (char)('0' + n % 10); n /= 10; }
    return s;
}
EXPORT char* _tempnam(const char* dir, const char* pfx) { (void)dir; (void)pfx; char t[16]; return _strdup(tmpnam(t)); }
EXPORT void perror(const char* s) {
    MSFILE* f = &_iob[2];
    if (s && *s) { fputs(s, f); fputs(": ", f); }
    fputs(strerror(td()->err), f);
    fputs("\n", f);
}
EXPORT int _getmaxstdio(void) { return NIOB; }
EXPORT int _setmaxstdio(int n) { return n <= NIOB ? n : -1; }

// wide characters to a FILE (written as UTF-8)
EXPORT wint_t fputwc(wchar_t c, MSFILE* f) {
    char b[4]; size_t k = u8_from_w(b, 4, &c, 1);
    _lock_file(f);
    size_t w = f_write(f, b, k);
    _unlock_file(f);
    return w == k ? c : 0xFFFF;
}
EXPORT wint_t putwc(wchar_t c, MSFILE* f) { return fputwc(c, f); }
EXPORT wint_t putwchar(wchar_t c) { return fputwc(c, &_iob[1]); }
EXPORT int fputws(const wchar_t* s, MSFILE* f) {
    char* u = w2u(s);
    if (!u) return -1;
    int r = fputs(u, f);
    free(u);
    return r;
}
EXPORT int _putws(const wchar_t* s) { char* u = w2u(s); if (!u) return -1; int r = puts(u); free(u); return r; }
EXPORT wint_t fgetwc(MSFILE* f) {
    _lock_file(f);
    int c = f_getc(f);
    if (c < 0) { _unlock_file(f); return 0xFFFF; }
    char b[4] = { (char)c };
    int k = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : 4;
    for (int i = 1; i < k; i++) { int d = f_getc(f); if (d < 0) break; b[i] = (char)d; }
    _unlock_file(f);
    wchar_t w[2];
    w_from_u8(w, 2, b, (size_t)k);
    return w[0];
}
EXPORT wint_t getwc(MSFILE* f) { return fgetwc(f); }
EXPORT wint_t getwchar(void) { return fgetwc(&_iob[0]); }
EXPORT wint_t ungetwc(wint_t c, MSFILE* f) { return c < 0x80 && ungetc((int)c, f) >= 0 ? c : 0xFFFF; }
EXPORT wchar_t* fgetws(wchar_t* s, int n, MSFILE* f) {
    int i = 0;
    while (i < n - 1) {
        wint_t c = fgetwc(f);
        if (c == 0xFFFF) break;
        s[i++] = c;
        if (c == '\n') break;
    }
    if (!i) return 0;
    s[i] = 0;
    return s;
}

// ---------------------------------------------------------------- printf and scanf
// Windows format strings, made into musl's: I64 -> ll, I32 -> (none), I -> z,
// %S and %C are the other width's string and char, %w is l. In the wide functions
// (wprintf...), %s and %c mean wide ones, as in msvcrt.
static char* ms_format(const char* in, char* out, size_t cap, int wide, int scan) {
    size_t o = 0, need = pxw_strlen(in) * 2 + 8;
    char* d = need <= cap ? out : (char*)malloc(need);
    if (!d) return 0;
    while (*in) {
        char c = *in++;
        d[o++] = c;
        if (c != '%') continue;
        if (*in == '%') { d[o++] = *in++; continue; }
        int plain = 1;
        if (scan && *in == '*') d[o++] = *in++;
        while (*in && strchr("-+ #0'123456789$*.", *in)) { plain = 0; d[o++] = *in++; }
        int len = 0;      // 0 none, 'h' short, 'l' long/wide
        for (;;) {
            if (in[0] == 'I' && in[1] == '6' && in[2] == '4') { d[o++] = 'l'; d[o++] = 'l'; in += 3; len = 'q'; continue; }
            if (in[0] == 'I' && in[1] == '3' && in[2] == '2') { in += 3; len = 'i'; continue; }
            if (in[0] == 'I') { d[o++] = 'z'; in++; len = 'z'; continue; }
            if (in[0] == 'h') { len = len == 'h' ? 'H' : 'h'; in++; continue; }
            if (in[0] == 'l' || in[0] == 'w') { len = len == 'l' ? 'L' : 'l'; in++; continue; }
            if (in[0] == 'L' || in[0] == 'j' || in[0] == 'z' || in[0] == 't') { d[o++] = *in++; len = 'x'; continue; }
            break;
        }
        char cv = *in;
        if (!cv) break;
        in++;
        if (cv == 's' || cv == 'S' || cv == 'c' || cv == 'C' || (scan && cv == '[')) {
            int widechar;
            if (len == 'h') widechar = 0;
            else if (len == 'l') widechar = 1;
            else if (cv == 'S' || cv == 'C') widechar = !wide;
            else widechar = wide;
            if (widechar) d[o++] = 'l';
            d[o++] = cv == 'S' ? 's' : cv == 'C' ? 'c' : cv;
            continue;
        }
        // the remaining h/l pieces go back as they were
        if (len == 'h') d[o++] = 'h';
        else if (len == 'H') { d[o++] = 'h'; d[o++] = 'h'; }
        else if (len == 'l') d[o++] = 'l';
        else if (len == 'L') { d[o++] = 'l'; d[o++] = 'l'; }
        if (cv == 'p' && !scan && plain && !len) {       // msvcrt prints pointers as 16 hex digits
            pxw_memcpy(d + o, "016llX", 6); o += 6;
            continue;
        }
        d[o++] = cv;
    }
    d[o] = 0;
    return d;
}

// output sinks
typedef struct { PXS s; char* p; size_t n, cap; } memsink_t;
static void mem_put(PXS* f, const char* p, size_t l) {
    memsink_t* m = (memsink_t*)f;
    for (size_t i = 0; i < l; i++) { if (m->n < m->cap) m->p[m->n] = p[i]; m->n++; }
}
typedef struct { PXS s; MSFILE* f; char b[512]; size_t n; size_t total; } filesink_t;
static void file_put(PXS* x, const char* p, size_t l) {
    filesink_t* k = (filesink_t*)x;
    while (l) {
        if (k->n == sizeof k->b) {
            if (f_write(k->f, k->b, k->n) != k->n) x->err = 1;
            k->n = 0;
        }
        size_t c = sizeof k->b - k->n;
        if (c > l) c = l;
        pxw_memcpy(k->b + k->n, p, c);
        k->n += c; p += c; l -= c;
    }
}
static int vfmt_mem(char* out, size_t cap, const char* fmt, va_list ap, int wide) {
    char tb[256];
    char* f2 = ms_format(fmt, tb, sizeof tb, wide, 0);
    if (!f2) return seterr(ENOMEM);
    memsink_t m;
    pxw_memset(&m, 0, sizeof m);
    m.s.put = mem_put; m.p = out; m.cap = cap;
    int r = __px_vformat(&m.s, f2, ap);
    if (f2 != tb) free(f2);
    return r < 0 ? r : (int)m.n;
}
static int vfmt_file(MSFILE* f, const char* fmt, va_list ap, int wide) {
    char tb[256];
    char* f2 = ms_format(fmt, tb, sizeof tb, wide, 0);
    if (!f2) return seterr(ENOMEM);
    filesink_t k;
    k.s.put = file_put; k.s.err = 0; k.f = f; k.n = 0;
    _lock_file(f);
    int r = __px_vformat(&k.s, f2, ap);
    if (k.n && f_write(f, k.b, k.n) != k.n) r = -1;
    if (S(f)->bmode == IONBF && S(f)->wlen) f_flushw(f);
    _unlock_file(f);
    if (f2 != tb) free(f2);
    return r;
}
EXPORT int vfprintf(MSFILE* f, const char* fmt, va_list ap) { return vfmt_file(f, fmt, ap, 0); }
EXPORT int fprintf(MSFILE* f, const char* fmt, ...) { va_list ap; va_start(ap, fmt); int r = vfmt_file(f, fmt, ap, 0); va_end(ap); return r; }
EXPORT int vprintf(const char* fmt, va_list ap) { return vfmt_file(&_iob[1], fmt, ap, 0); }
EXPORT int printf(const char* fmt, ...) { va_list ap; va_start(ap, fmt); int r = vfmt_file(&_iob[1], fmt, ap, 0); va_end(ap); return r; }
EXPORT int vsprintf(char* s, const char* fmt, va_list ap) {
    int r = vfmt_mem(s, (size_t)1 << 40, fmt, ap, 0);
    if (r >= 0) s[r] = 0;
    return r;
}
EXPORT int sprintf(char* s, const char* fmt, ...) { va_list ap; va_start(ap, fmt); int r = vsprintf(s, fmt, ap); va_end(ap); return r; }
EXPORT int vsnprintf(char* s, size_t n, const char* fmt, va_list ap) {      // C99
    int r = vfmt_mem(s, n ? n - 1 : 0, fmt, ap, 0);
    if (n) s[r < 0 ? 0 : (size_t)r < n - 1 ? (size_t)r : n - 1] = 0;
    return r;
}
EXPORT int snprintf(char* s, size_t n, const char* fmt, ...) { va_list ap; va_start(ap, fmt); int r = vsnprintf(s, n, fmt, ap); va_end(ap); return r; }
EXPORT int _vsnprintf(char* s, size_t n, const char* fmt, va_list ap) {     // msvcrt: -1 when it did not fit
    int r = vfmt_mem(s, n, fmt, ap, 0);
    if (r < 0) return r;
    if ((size_t)r < n) { s[r] = 0; return r; }
    return (size_t)r == n ? r : -1;
}
EXPORT int _snprintf(char* s, size_t n, const char* fmt, ...) { va_list ap; va_start(ap, fmt); int r = _vsnprintf(s, n, fmt, ap); va_end(ap); return r; }
EXPORT int _vscprintf(const char* fmt, va_list ap) { return vfmt_mem(0, 0, fmt, ap, 0); }
EXPORT int _scprintf(const char* fmt, ...) { va_list ap; va_start(ap, fmt); int r = _vscprintf(fmt, ap); va_end(ap); return r; }
EXPORT int vsprintf_s(char* s, size_t n, const char* fmt, va_list ap) {
    int r = vfmt_mem(s, n, fmt, ap, 0);
    if (r < 0 || (size_t)r >= n) { if (n) s[0] = 0; return -1; }
    s[r] = 0;
    return r;
}
EXPORT int sprintf_s(char* s, size_t n, const char* fmt, ...) { va_list ap; va_start(ap, fmt); int r = vsprintf_s(s, n, fmt, ap); va_end(ap); return r; }
EXPORT int _vsnprintf_s(char* s, size_t n, size_t c, const char* fmt, va_list ap) {
    size_t lim = c < n ? c : n - 1;
    int r = vfmt_mem(s, lim, fmt, ap, 0);
    if (r < 0) { if (n) s[0] = 0; return -1; }
    if ((size_t)r <= lim) { s[r] = 0; return r; }
    s[lim] = 0;
    return -1;
}
EXPORT int _snprintf_s(char* s, size_t n, size_t c, const char* fmt, ...) { va_list ap; va_start(ap, fmt); int r = _vsnprintf_s(s, n, c, fmt, ap); va_end(ap); return r; }
EXPORT int vfprintf_s(MSFILE* f, const char* fmt, va_list ap) { return vfprintf(f, fmt, ap); }
EXPORT int fprintf_s(MSFILE* f, const char* fmt, ...) { va_list ap; va_start(ap, fmt); int r = vfprintf(f, fmt, ap); va_end(ap); return r; }
EXPORT int printf_s(const char* fmt, ...) { va_list ap; va_start(ap, fmt); int r = vprintf(fmt, ap); va_end(ap); return r; }
EXPORT int vprintf_s(const char* fmt, va_list ap) { return vprintf(fmt, ap); }
EXPORT unsigned _set_output_format(unsigned v) { (void)v; return 0; }
EXPORT unsigned _get_output_format(void) { return 0; }
EXPORT int _set_printf_count_output(int v) { (void)v; return 1; }

// the wide ones: the format goes to UTF-8, is formatted, and comes back as UTF-16
static int vwfmt(wchar_t* out, size_t cap, int c99, const wchar_t* fmt, va_list ap, MSFILE* to) {
    char* f8 = w2u(fmt);
    if (!f8) return seterr(ENOMEM);
    int r;
    if (to) {
        r = vfmt_file(to, f8, ap, 1);
        free(f8);
        return r;
    }
    va_list a2;
    va_copy(a2, ap);
    int n = vfmt_mem(0, 0, f8, a2, 1);
    va_end(a2);
    if (n < 0) { free(f8); return n; }
    char* tmp = (char*)malloc((size_t)n + 1);
    if (!tmp) { free(f8); return seterr(ENOMEM); }
    vfmt_mem(tmp, (size_t)n, f8, ap, 1);
    free(f8);
    size_t w = w_from_u8(0, 0, tmp, (size_t)n);
    if (out) w_from_u8(out, cap, tmp, (size_t)n);
    free(tmp);
    if (!out) return (int)w;
    if (w < cap) { out[w] = 0; return (int)w; }
    if (c99) { if (cap) out[cap - 1] = 0; return (int)w; }
    return w == cap ? (int)w : -1;
}
EXPORT int vfwprintf(MSFILE* f, const wchar_t* fmt, va_list ap) { return vwfmt(0, 0, 0, fmt, ap, f); }
EXPORT int fwprintf(MSFILE* f, const wchar_t* fmt, ...) { va_list ap; va_start(ap, fmt); int r = vfwprintf(f, fmt, ap); va_end(ap); return r; }
EXPORT int vwprintf(const wchar_t* fmt, va_list ap) { return vwfmt(0, 0, 0, fmt, ap, &_iob[1]); }
EXPORT int wprintf(const wchar_t* fmt, ...) { va_list ap; va_start(ap, fmt); int r = vwprintf(fmt, ap); va_end(ap); return r; }
EXPORT int _vsnwprintf(wchar_t* s, size_t n, const wchar_t* fmt, va_list ap) { return vwfmt(s, n, 0, fmt, ap, 0); }
EXPORT int _snwprintf(wchar_t* s, size_t n, const wchar_t* fmt, ...) { va_list ap; va_start(ap, fmt); int r = _vsnwprintf(s, n, fmt, ap); va_end(ap); return r; }
EXPORT int vswprintf(wchar_t* s, const wchar_t* fmt, va_list ap) { return vwfmt(s, (size_t)1 << 40, 0, fmt, ap, 0); }  // msvcrt's, no count
EXPORT int swprintf(wchar_t* s, const wchar_t* fmt, ...) { va_list ap; va_start(ap, fmt); int r = vswprintf(s, fmt, ap); va_end(ap); return r; }
EXPORT int _swprintf(wchar_t* s, const wchar_t* fmt, ...) { va_list ap; va_start(ap, fmt); int r = vswprintf(s, fmt, ap); va_end(ap); return r; }
EXPORT int vswprintf_s(wchar_t* s, size_t n, const wchar_t* fmt, va_list ap) { int r = vwfmt(s, n, 0, fmt, ap, 0); if (r < 0 && n) s[0] = 0; return r; }
EXPORT int swprintf_s(wchar_t* s, size_t n, const wchar_t* fmt, ...) { va_list ap; va_start(ap, fmt); int r = vswprintf_s(s, n, fmt, ap); va_end(ap); return r; }
EXPORT int _vscwprintf(const wchar_t* fmt, va_list ap) { return vwfmt(0, 0, 1, fmt, ap, 0); }
EXPORT int _scwprintf(const wchar_t* fmt, ...) { va_list ap; va_start(ap, fmt); int r = _vscwprintf(fmt, ap); va_end(ap); return r; }
EXPORT int _vsnwprintf_s(wchar_t* s, size_t n, size_t c, const wchar_t* fmt, va_list ap) {
    size_t lim = c < n ? c : n - 1;
    int r = vwfmt(s, lim + 1, 1, fmt, ap, 0);
    if (r < 0 || (size_t)r > lim) { if ((size_t)r > lim) s[lim] = 0; return -1; }
    return r;
}

// scanf: from a string, or from a FILE one char at a time (what is left goes back)
static int scan_file_uflow(PXS* x) {
    MSFILE* f = (MSFILE*)x->ctx;
    int c = f_getc(f);
    if (c < 0) return -1;
    x->buf[0] = (unsigned char)c;
    x->rpos = x->buf + 1;
    x->rend = x->buf + 1;
    return c;
}
static int vscan_str(const char* s, const char* fmt, va_list ap, int wide) {
    char tb[256];
    char* f2 = ms_format(fmt, tb, sizeof tb, wide, 1);
    if (!f2) return seterr(ENOMEM);
    PXS f;
    pxw_memset(&f, 0, sizeof f);
    f.buf = f.rpos = (unsigned char*)s;
    f.rend = (unsigned char*)-1;
    int r = __px_vscan(&f, f2, ap);
    if (f2 != tb) free(f2);
    return r;
}
static int vscan_file(MSFILE* m, const char* fmt, va_list ap) {
    char tb[256];
    char* f2 = ms_format(fmt, tb, sizeof tb, 0, 1);
    if (!f2) return seterr(ENOMEM);
    unsigned char one[8];
    PXS f;
    pxw_memset(&f, 0, sizeof f);
    f.ctx = m; f.uflow = scan_file_uflow;
    f.buf = one + 1; f.rpos = f.rend = one + 1;
    _lock_file(m);
    int r = __px_vscan(&f, f2, ap);
    if (f.rpos < f.rend) ungetc(*f.rpos, m);       // the one char it looked at and left
    _unlock_file(m);
    if (f2 != tb) free(f2);
    return r;
}
EXPORT int vsscanf(const char* s, const char* fmt, va_list ap) { return vscan_str(s, fmt, ap, 0); }
EXPORT int sscanf(const char* s, const char* fmt, ...) { va_list ap; va_start(ap, fmt); int r = vscan_str(s, fmt, ap, 0); va_end(ap); return r; }
EXPORT int sscanf_s(const char* s, const char* fmt, ...) { va_list ap; va_start(ap, fmt); int r = vscan_str(s, fmt, ap, 0); va_end(ap); return r; }
EXPORT int vfscanf(MSFILE* f, const char* fmt, va_list ap) { return vscan_file(f, fmt, ap); }
EXPORT int fscanf(MSFILE* f, const char* fmt, ...) { va_list ap; va_start(ap, fmt); int r = vscan_file(f, fmt, ap); va_end(ap); return r; }
EXPORT int vscanf(const char* fmt, va_list ap) { return vscan_file(&_iob[0], fmt, ap); }
EXPORT int scanf(const char* fmt, ...) { va_list ap; va_start(ap, fmt); int r = vscan_file(&_iob[0], fmt, ap); va_end(ap); return r; }
EXPORT int swscanf(const wchar_t* s, const wchar_t* fmt, ...) {
    char* a = w2u(s); char* b = w2u(fmt);
    va_list ap; va_start(ap, fmt);
    int r = a && b ? vscan_str(a, b, ap, 1) : -1;
    va_end(ap);
    free(a); free(b);
    return r;
}

// ---------------------------------------------------------------- locks the CRT hands out
static uint8_t crtlocks[64][40];
EXPORT void _lock(int n) { if (n >= 0 && n < 64) EnterCriticalSection(crtlocks[n]); }
EXPORT void _unlock(int n) { if (n >= 0 && n < 64) LeaveCriticalSection(crtlocks[n]); }

// ---------------------------------------------------------------- start and exit
typedef void (*vfn_t)(void);
typedef int (*ifn_t)(void);
EXPORT void _initterm(vfn_t* a, vfn_t* b) { for (; a < b; a++) if (*a) (*a)(); }
EXPORT int _initterm_e(ifn_t* a, ifn_t* b) { for (; a < b; a++) if (*a) { int r = (*a)(); if (r) return r; } return 0; }
static int app_type;
EXPORT void __set_app_type(int t) { app_type = t; }
EXPORT void _set_app_type(int t) { app_type = t; }
static void* matherr_fn;
EXPORT void __setusermatherr(void* f) { matherr_fn = f; }
EXPORT int _matherr(void* e) { (void)e; return 0; }
EXPORT int _configthreadlocale(int v) { (void)v; return 1; }
EXPORT int _set_error_mode(int m) { (void)m; return 0; }
EXPORT void* _set_invalid_parameter_handler(void* h) { (void)h; return 0; }
EXPORT void* _get_invalid_parameter_handler(void) { return 0; }
EXPORT int _set_abort_behavior(int f, int m) { (void)f; (void)m; return 0; }
EXPORT int _get_pgmptr(char** p) { *p = _pgmptr; return 0; }

static vfn_t* exit_fns;
static int exit_n, exit_cap;
static int add_exit(vfn_t f) {
    _lock(8);
    if (exit_n == exit_cap) {
        int nc = exit_cap ? exit_cap * 2 : 32;
        vfn_t* t = (vfn_t*)realloc(exit_fns, sizeof(vfn_t) * (size_t)nc);
        if (!t) { _unlock(8); return -1; }
        exit_fns = t; exit_cap = nc;
    }
    exit_fns[exit_n++] = f;
    _unlock(8);
    return 0;
}
static void run_exit(void) {
    for (;;) {
        _lock(8);
        if (!exit_n) { _unlock(8); break; }
        vfn_t f = exit_fns[--exit_n];
        _unlock(8);
        f();
    }
}
EXPORT int atexit(vfn_t f) { return add_exit(f); }
EXPORT void* _onexit(void* f) { return add_exit((vfn_t)f) ? 0 : f; }
EXPORT void* __dllonexit(void* f, vfn_t** begin, vfn_t** end) {
    _lock(8);
    size_t n = (size_t)(*end - *begin);
    vfn_t* t = (vfn_t*)realloc(*begin, (n + 1) * sizeof(vfn_t));
    if (!t) { _unlock(8); return 0; }
    t[n] = (vfn_t)f;
    *begin = t; *end = t + n + 1;
    _unlock(8);
    return f;
}
static volatile int exiting;
EXPORT void _cexit(void) { if (!__atomic_exchange_n(&exiting, 1, __ATOMIC_ACQ_REL)) run_exit(); fflush(0); }
EXPORT void _c_exit(void) { fflush(0); }
EXPORT __attribute__((noreturn)) void exit(int code) { _cexit(); ExitProcess((UINT)code); }
EXPORT __attribute__((noreturn)) void _exit(int code) { fflush(0); ExitProcess((UINT)code); }
EXPORT __attribute__((noreturn)) void _Exit(int code) { _exit(code); }
EXPORT __attribute__((noreturn)) void quick_exit(int code) { _exit(code); }
EXPORT __attribute__((noreturn)) void _amsg_exit(int n) {
    fprintf(&_iob[2], "\nruntime error R60%02d\n", n);
    _exit(255);
}

// signals: only what a program raises itself
typedef void (*sig_t_)(int);
static sig_t_ sigs[32];
EXPORT sig_t_ signal(int n, sig_t_ h) {
    if (n <= 0 || n >= 32) { seterr(EINVAL); return (sig_t_)(intptr_t)-1; }
    sig_t_ old = sigs[n];
    sigs[n] = h;
    return old;
}
EXPORT int raise(int n) {
    if (n <= 0 || n >= 32) return seterr(EINVAL);
    sig_t_ h = sigs[n];
    if (h == (sig_t_)1) return 0;                 // SIG_IGN
    if (h) { sigs[n] = 0; h(n); return 0; }
    if (n == 22 || n == 6) {
        fputs("\nThis application has requested the Runtime to terminate it in an unusual way.\n", &_iob[2]);
        _exit(3);
    }
    _exit(n == 2 || n == 21 ? 0xC000013A : 3);
}
EXPORT void* __pxcptinfoptrs(void) { static void* p; return &p; }
EXPORT int* __fpecode(void) { static int c; return &c; }
EXPORT __attribute__((noreturn)) void abort(void) {
    raise(22);
    _exit(3);
}
EXPORT __attribute__((noreturn)) void _assert(const char* msg, const char* file, unsigned line) {
    fprintf(&_iob[2], "Assertion failed: %s, file %s, line %u\n", msg, file, line);
    abort();
}
EXPORT __attribute__((noreturn)) void _wassert(const wchar_t* msg, const wchar_t* file, unsigned line) {
    fwprintf(&_iob[2], L"Assertion failed: %s, file %s, line %u\n", msg, file, line);
    abort();
}
EXPORT __attribute__((noreturn)) void _purecall(void) { fputs("pure virtual function call\n", &_iob[2]); abort(); }
EXPORT void _invalid_parameter_noinfo(void) {}
EXPORT __attribute__((noreturn)) void _invalid_parameter_noinfo_noreturn(void) { abort(); }


// Structured exceptions are not delivered yet (no fault reaches a program's handlers),
// so these handlers are never really called; they answer "keep searching".
EXPORT int _XcptFilter(unsigned long code, void* p) { (void)code; (void)p; return 0; }
EXPORT int __CppXcptFilter(unsigned long code, void* p) { (void)code; (void)p; return 0; }
// Stage 67: says what was thrown (the type, and what() for a std::exception), from
// MSVC's throw information: ThrowInfo -> CatchableTypeArray -> CatchableType ->
// TypeDescriptor, all as offsets from the throwing module's base

// command line: Windows rules for quotes and backslashes
static int split_args(const char* cl, char** out, char* buf) {
    int argc = 0;
    const char* p = cl;
    char* o = buf;
    // the program name: up to a space, quotes only group
    while (*p == ' ' || *p == '\t') p++;
    if (!*p) return 0;
    if (out) out[argc] = o;
    int inq = 0;
    while (*p && (inq || (*p != ' ' && *p != '\t'))) {
        if (*p == '"') { inq = !inq; p++; continue; }
        if (buf) *o = *p;
        o++; p++;
    }
    if (buf) *o = 0;
    o++; argc++;
    for (;;) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        if (out) out[argc] = o;
        inq = 0;
        while (*p && (inq || (*p != ' ' && *p != '\t'))) {
            int bs = 0;
            while (*p == '\\') { bs++; p++; }
            if (*p == '"') {
                for (int i = 0; i < bs / 2; i++) { if (buf) *o = '\\'; o++; }
                if (bs & 1) { if (buf) *o = '"'; o++; p++; }
                else {
                    if (inq && p[1] == '"') { if (buf) *o = '"'; o++; p += 2; continue; }
                    inq = !inq; p++;
                }
            } else {
                for (int i = 0; i < bs; i++) { if (buf) *o = '\\'; o++; }
                if (*p && (inq || (*p != ' ' && *p != '\t'))) { if (buf) *o = *p; o++; p++; }
            }
        }
        if (buf) *o = 0;
        o++; argc++;
    }
    return argc;
}
static char** env_build(void);
static void args_build(void) {
    if (__argv) return;
    const char* cl = _acmdln ? _acmdln : "";
    // count, then fill
    char* scratch = (char*)malloc(pxw_strlen(cl) + 2);
    int n = scratch ? split_args(cl, 0, 0) : 0;
    char** av = (char**)malloc(sizeof(char*) * (size_t)(n + 1));
    if (!scratch || !av) { static char* none[1]; __argv = none; __argc = 0; return; }
    split_args(cl, av, scratch);
    av[n] = 0;
    __argc = n;
    __argv = av;
    wchar_t** wv = (wchar_t**)malloc(sizeof(wchar_t*) * (size_t)(n + 1));
    if (wv) {
        for (int i = 0; i < n; i++) {
            size_t l = pxw_strlen(av[i]);
            size_t w = w_from_u8(0, 0, av[i], l);
            wv[i] = (wchar_t*)malloc((w + 1) * 2);
            if (wv[i]) { w_from_u8(wv[i], w, av[i], l); wv[i][w] = 0; }
        }
        wv[n] = 0;
        __wargv = wv;
    }
}
EXPORT int __getmainargs(int* argc, char*** argv, char*** env, int wild, void* si) {
    (void)wild; (void)si;
    args_build();
    *argc = __argc; *argv = __argv;
    if (!_environ) _environ = env_build();
    *env = _environ;
    __initenv = _environ;
    return 0;
}
static wchar_t** wenv_build(void);
EXPORT int __wgetmainargs(int* argc, wchar_t*** argv, wchar_t*** env, int wild, void* si) {
    (void)wild; (void)si;
    args_build();
    *argc = __argc; *argv = __wargv;
    if (!_wenviron) _wenviron = wenv_build();
    *env = _wenviron;
    __winitenv = _wenviron;
    return 0;
}

// environment: our own table, kept in step with kernel32's
static int env_n;
static char** env_build(void) {
    char* blk = GetEnvironmentStringsA();
    int n = 0;
    for (char* p = blk; p && *p; p += pxw_strlen(p) + 1) n++;
    char** e = (char**)calloc((size_t)n + 1, sizeof(char*));
    if (!e) return 0;
    int i = 0;
    for (char* p = blk; p && *p; p += pxw_strlen(p) + 1) e[i++] = _strdup(p);
    env_n = n;
    return e;
}
static wchar_t** wenv_build(void) {
    if (!_environ) _environ = env_build();
    wchar_t** w = (wchar_t**)calloc((size_t)env_n + 1, sizeof(wchar_t*));
    if (!w) return 0;
    for (int i = 0; i < env_n; i++) {
        size_t l = pxw_strlen(_environ[i]);
        size_t k = w_from_u8(0, 0, _environ[i], l);
        w[i] = (wchar_t*)malloc((k + 1) * 2);
        if (w[i]) { w_from_u8(w[i], k, _environ[i], l); w[i][k] = 0; }
    }
    return w;
}
EXPORT char* getenv(const char* name) {
    if (!_environ) _environ = env_build();
    if (!_environ) return 0;
    size_t l = pxw_strlen(name);
    for (int i = 0; _environ[i]; i++)
        if (!_strnicmp(_environ[i], name, l) && _environ[i][l] == '=') return _environ[i] + l + 1;
    return 0;
}
EXPORT int getenv_s(size_t* need, char* buf, size_t n, const char* name) {
    char* v = getenv(name);
    if (!v) { *need = 0; if (buf && n) buf[0] = 0; return 0; }
    *need = pxw_strlen(v) + 1;
    if (!buf) return 0;
    return strcpy_s(buf, n, v);
}
EXPORT int _dupenv_s(char** out, size_t* n, const char* name) {
    char* v = getenv(name);
    *out = v ? _strdup(v) : 0;
    if (n) *n = v ? pxw_strlen(v) + 1 : 0;
    return 0;
}
EXPORT wchar_t* _wgetenv(const wchar_t* name) {
    char t[256];
    w2n(t, sizeof t, name);
    char* v = getenv(t);
    if (!v) return 0;
    if (!_wenviron) _wenviron = wenv_build();
    for (int i = 0; _environ[i]; i++)
        if (v > _environ[i] && v <= _environ[i] + pxw_strlen(_environ[i]) && _wenviron && _wenviron[i])
            return _wenviron[i] + (v - _environ[i]);
    return 0;
}
EXPORT int _putenv(const char* s) {
    const char* eq = strchr(s, '=');
    if (!eq) return seterr(EINVAL);
    if (!_environ) _environ = env_build();
    size_t l = (size_t)(eq - s);
    char name[256];
    if (l >= sizeof name) return seterr(EINVAL);
    pxw_memcpy(name, s, l); name[l] = 0;
    int del = !eq[1];
    SetEnvironmentVariableA(name, del ? 0 : eq + 1);
    _lock(7);
    int i = 0;
    for (; _environ && _environ[i]; i++)
        if (!_strnicmp(_environ[i], s, l) && _environ[i][l] == '=') break;
    if (_environ && _environ[i]) {
        if (del) { for (int j = i; _environ[j]; j++) _environ[j] = _environ[j + 1]; env_n--; }
        else _environ[i] = _strdup(s);
    } else if (!del) {
        char** e = (char**)realloc(_environ, sizeof(char*) * (size_t)(env_n + 2));
        if (e) { e[env_n++] = _strdup(s); e[env_n] = 0; _environ = e; }
    }
    __initenv = _environ;
    _wenviron = 0;
    _unlock(7);
    return 0;
}
EXPORT int _putenv_s(const char* name, const char* v) {
    size_t a = pxw_strlen(name), b = pxw_strlen(v);
    char* t = (char*)malloc(a + b + 2);
    if (!t) return ENOMEM;
    pxw_memcpy(t, name, a); t[a] = '='; pxw_memcpy(t + a + 1, v, b + 1);
    int r = _putenv(t);
    free(t);
    return r ? EINVAL : 0;
}
EXPORT int _wputenv(const wchar_t* s) { char* u = w2u(s); int r = u ? _putenv(u) : -1; free(u); return r; }
// ---------------------------------------------------------------- programs (stage 72)
// There is no cmd.exe: system() and _popen() start the program the command
// names, with the rest as its command line.
typedef struct { uint32_t cb, pad; void* r1; void* desk; void* title; DWORD x, y, w, h, cx, cy, fill, flags;
                 uint16_t show, cbr2; uint32_t pad2; void* r2; HANDLE in, out, err; } STARTINFO_T;
typedef struct { HANDLE proc, thread; DWORD pid, tid; } PROCINFO_T;
static int run_wait(HANDLE p) {
    DWORD code = 0;
    WaitForSingleObject(p, 0xFFFFFFFFu);
    GetExitCodeProcess(p, &code);
    CloseHandle(p);
    return (int)code;
}
static HANDLE start_cmd(const char* cmd, STARTINFO_T* si) {
    size_t n = strlen(cmd);
    char* c = (char*)malloc(n + 1);
    if (!c) { seterr(ENOMEM); return 0; }
    memcpy(c, cmd, n + 1);
    PROCINFO_T pi;
    BOOL ok = CreateProcessA(0, c, 0, 0, 1, 0, 0, 0, si, &pi);
    free(c);
    if (!ok) { seterr(ENOENT); return 0; }
    CloseHandle(pi.thread);
    return pi.proc;
}
EXPORT int system(const char* cmd) {
    if (!cmd) return 1;
    fflush(0);
    HANDLE p = start_cmd(cmd, 0);
    return p ? run_wait(p) : -1;
}
EXPORT int _wsystem(const wchar_t* cmd) { if (!cmd) return 1; char* u = w2u(cmd); int r = u ? system(u) : -1; free(u); return r; }
EXPORT int _getpid(void) { return (int)GetCurrentProcessId(); }
EXPORT void _sleep(unsigned long ms) { Sleep((DWORD)ms); }
// argv -> one command line, each argument quoted when it has spaces
static char* join_args(const char* p, const char* const* a) {
    size_t n = strlen(p) + 3;
    for (int i = 1; a && a[i]; i++) n += strlen(a[i]) * 2 + 3;
    char* c = (char*)malloc(n);
    if (!c) return 0;
    size_t k = 0;
    c[k++] = '"'; memcpy(c + k, p, strlen(p)); k += strlen(p); c[k++] = '"';
    for (int i = 1; a && a[i]; i++) {
        int q = !a[i][0] || strchr(a[i], ' ') || strchr(a[i], '\t');
        c[k++] = ' ';
        if (q) c[k++] = '"';
        for (const char* s2 = a[i]; *s2; s2++) { if (*s2 == '"') c[k++] = '\\'; c[k++] = *s2; }
        if (q) c[k++] = '"';
    }
    c[k] = 0;
    return c;
}
EXPORT intptr_t _spawnv(int m, const char* p, const char* const* a) {
    char* c = join_args(p, a);
    if (!c) return seterr(ENOMEM);
    HANDLE h = start_cmd(c, 0);
    free(c);
    if (!h) return -1;
    return m == 0 ? run_wait(h) : (intptr_t)h;           // _P_WAIT, else the process handle
}
EXPORT intptr_t _spawnvp(int m, const char* p, const char* const* a) { return _spawnv(m, p, a); }
EXPORT intptr_t _spawnl(int m, const char* p, ...) {
    const char* a[32];
    va_list ap;
    va_start(ap, p);
    int n = 0;
    while (n < 31 && (a[n] = va_arg(ap, const char*))) n++;
    a[n] = 0;
    va_end(ap);
    return _spawnv(m, p, a);
}
EXPORT intptr_t _cwait(int* code, intptr_t h, int action) {
    (void)action;
    int c = run_wait((HANDLE)h);
    if (code) *code = c;
    return h;
}
EXPORT intptr_t _execv(const char* p, const char* const* a) { intptr_t r = _spawnv(0, p, a); if (r >= 0) exit((int)r); return -1; }
EXPORT intptr_t _execvp(const char* p, const char* const* a) { return _execv(p, a); }
static struct { MSFILE* f; HANDLE p; } popen_t[16];
EXPORT MSFILE* _popen(const char* cmd, const char* mode) {
    int rd = mode && mode[0] == 'r';
    if (!cmd || !mode || (!rd && mode[0] != 'w')) { seterr(EINVAL); return 0; }
    HANDLE r, w;
    if (!CreatePipe(&r, &w, 0, 0)) { seterr(EMFILE); return 0; }
    STARTINFO_T si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.flags = 0x100;                                    // STARTF_USESTDHANDLES
    si.in = rd ? GetStdHandle((DWORD)-10) : r;
    si.out = rd ? w : GetStdHandle((DWORD)-11);
    si.err = GetStdHandle((DWORD)-12);
    fflush(0);
    HANDLE p = start_cmd(cmd, &si);
    CloseHandle(rd ? w : r);                             // the child's end: ours goes
    if (!p) { CloseHandle(rd ? r : w); return 0; }
    int fd = _open_osfhandle((intptr_t)(rd ? r : w), (rd ? O_RDONLY : O_WRONLY) | (strchr(mode, 'b') ? O_BINARY : O_TEXT));
    MSFILE* f = fd >= 0 ? _fdopen(fd, rd ? "r" : "w") : 0;
    if (!f) { run_wait(p); return 0; }
    for (int i = 0; i < 16; i++) if (!popen_t[i].f) { popen_t[i].f = f; popen_t[i].p = p; return f; }
    CloseHandle(p);
    return f;
}
EXPORT int _pclose(MSFILE* f) {
    for (int i = 0; i < 16; i++) {
        if (popen_t[i].f != f) continue;
        HANDLE p = popen_t[i].p;
        popen_t[i].f = 0;
        fclose(f);
        return run_wait(p);
    }
    return seterr(EINVAL);
}
EXPORT MSFILE* _wpopen(const wchar_t* c, const wchar_t* m) {
    char* u = w2u(c); char mm[8]; w2n(mm, sizeof mm, m);
    MSFILE* f = u ? _popen(u, mm) : 0;
    free(u);
    return f;
}

// ---------------------------------------------------------------- threads
EXPORT uintptr_t _beginthreadex(void* sec, unsigned stack, unsigned (*fn)(void*), void* arg, unsigned flags, unsigned* tid) {
    (void)sec;
    DWORD t = 0;
    HANDLE h = CreateThread(0, stack, (DWORD (*)(void*))fn, arg, flags, &t);
    if (!h) { seterr(err_from_win()); return 0; }
    if (tid) *tid = (unsigned)t;
    return (uintptr_t)h;
}
typedef struct { void (*fn)(void*); void* arg; } bt_t;
static DWORD bt_main(void* p) {
    bt_t b = *(bt_t*)p;
    free(p);
    b.fn(b.arg);
    return 0;
}
EXPORT uintptr_t _beginthread(void (*fn)(void*), unsigned stack, void* arg) {
    bt_t* b = (bt_t*)malloc(sizeof *b);
    if (!b) { seterr(ENOMEM); return (uintptr_t)-1; }
    b->fn = fn; b->arg = arg;
    HANDLE h = CreateThread(0, stack, bt_main, b, 0, 0);
    if (!h) { free(b); seterr(EAGAIN); return (uintptr_t)-1; }
    return (uintptr_t)h;
}
EXPORT __attribute__((noreturn)) void _endthreadex(unsigned code) { ExitThread(code); }
EXPORT __attribute__((noreturn)) void _endthread(void) { ExitThread(0); }

// ---------------------------------------------------------------- time (the clock is UTC)
typedef long long time64_t;
struct tm_ { int sec, min, hour, mday, mon, year, wday, yday, isdst; };
static int64_t clock_start;
EXPORT time64_t _time64(time64_t* t) {
    uint64_t ft; GetSystemTimeAsFileTime(&ft);
    time64_t v = (time64_t)(ft / 10000000ULL) - 11644473600LL;
    if (t) *t = v;
    return v;
}
EXPORT time64_t time(time64_t* t) { return _time64(t); }
EXPORT long _time32(long* t) { long v = (long)_time64(0); if (t) *t = v; return v; }
EXPORT long clock(void) {
    int64_t c, f;
    QueryPerformanceCounter(&c); QueryPerformanceFrequency(&f);
    return f ? (long)((c - clock_start) * 1000 / f) : 0;
}
EXPORT double difftime(time64_t a, time64_t b) { return (double)(a - b); }
EXPORT double _difftime64(time64_t a, time64_t b) { return (double)(a - b); }
static int leap(int y) { return (y % 4 == 0 && y % 100) || y % 400 == 0; }
static const int mdays[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
static int to_tm(time64_t t, struct tm_* o) {
    if (t < 0) return EINVAL;
    long long days = t / 86400, rem = t % 86400;
    o->hour = (int)(rem / 3600); o->min = (int)(rem / 60 % 60); o->sec = (int)(rem % 60);
    o->wday = (int)((days + 4) % 7);
    int y = 1970;
    for (;;) { int n = leap(y) ? 366 : 365; if (days < n) break; days -= n; y++; }
    o->year = y - 1900; o->yday = (int)days;
    int m = 0;
    for (;; m++) { int n = mdays[m] + (m == 1 && leap(y)); if (days < n) break; days -= n; }
    o->mon = m; o->mday = (int)days + 1; o->isdst = 0;
    return 0;
}
static time64_t from_tm(struct tm_* t) {
    // normalize what mktime may be handed
    long long y = t->year + 1900LL, m = t->mon;
    y += m / 12; m %= 12; if (m < 0) { m += 12; y--; }
    long long days = 0;
    for (long long i = 1970; i < y; i++) days += leap((int)i) ? 366 : 365;
    for (long long i = 1969; i >= y; i--) days -= leap((int)i) ? 366 : 365;
    for (int i = 0; i < m; i++) days += mdays[i] + (i == 1 && leap((int)y));
    days += t->mday - 1;
    time64_t v = days * 86400 + t->hour * 3600LL + t->min * 60LL + t->sec;
    to_tm(v, t);
    return v;
}
EXPORT struct tm_* _gmtime64(const time64_t* t) { struct tm_* o = (struct tm_*)td()->tm; return to_tm(*t, o) ? 0 : o; }
EXPORT struct tm_* gmtime(const time64_t* t) { return _gmtime64(t); }
EXPORT struct tm_* _localtime64(const time64_t* t) { return _gmtime64(t); }
EXPORT struct tm_* localtime(const time64_t* t) { return _gmtime64(t); }
EXPORT struct tm_* _localtime32(const long* t) { time64_t v = *t; return _gmtime64(&v); }
EXPORT struct tm_* _gmtime32(const long* t) { time64_t v = *t; return _gmtime64(&v); }
EXPORT int _gmtime64_s(struct tm_* o, const time64_t* t) { return to_tm(*t, o); }
EXPORT int _localtime64_s(struct tm_* o, const time64_t* t) { return to_tm(*t, o); }
EXPORT time64_t _mktime64(struct tm_* t) { return from_tm(t); }
EXPORT time64_t mktime(struct tm_* t) { return from_tm(t); }
EXPORT time64_t _mkgmtime64(struct tm_* t) { return from_tm(t); }
EXPORT time64_t _mkgmtime(struct tm_* t) { return from_tm(t); }
static const char* const wdn[7] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
static const char* const mon_n[12] = { "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December" };
EXPORT size_t strftime(char* s, size_t n, const char* f, const struct tm_* t) {
    size_t o = 0;
    char tmp[64];
    for (; *f; f++) {
        const char* add = tmp;
        tmp[0] = 0;
        if (*f != '%') { tmp[0] = *f; tmp[1] = 0; }
        else {
            f++;
            if (*f == '#') f++;
            switch (*f) {
            case 'a': snprintf(tmp, sizeof tmp, "%.3s", wdn[t->wday % 7]); break;
            case 'A': add = wdn[t->wday % 7]; break;
            case 'b': case 'h': snprintf(tmp, sizeof tmp, "%.3s", mon_n[t->mon % 12]); break;
            case 'B': add = mon_n[t->mon % 12]; break;
            case 'c': snprintf(tmp, sizeof tmp, "%02d/%02d/%02d %02d:%02d:%02d", t->mon + 1, t->mday, t->year % 100, t->hour, t->min, t->sec); break;
            case 'd': snprintf(tmp, sizeof tmp, "%02d", t->mday); break;
            case 'e': snprintf(tmp, sizeof tmp, "%2d", t->mday); break;
            case 'F': snprintf(tmp, sizeof tmp, "%d-%02d-%02d", t->year + 1900, t->mon + 1, t->mday); break;
            case 'H': snprintf(tmp, sizeof tmp, "%02d", t->hour); break;
            case 'I': snprintf(tmp, sizeof tmp, "%02d", t->hour % 12 ? t->hour % 12 : 12); break;
            case 'j': snprintf(tmp, sizeof tmp, "%03d", t->yday + 1); break;
            case 'm': snprintf(tmp, sizeof tmp, "%02d", t->mon + 1); break;
            case 'M': snprintf(tmp, sizeof tmp, "%02d", t->min); break;
            case 'p': add = t->hour < 12 ? "AM" : "PM"; break;
            case 'S': snprintf(tmp, sizeof tmp, "%02d", t->sec); break;
            case 'T': snprintf(tmp, sizeof tmp, "%02d:%02d:%02d", t->hour, t->min, t->sec); break;
            case 'w': snprintf(tmp, sizeof tmp, "%d", t->wday); break;
            case 'x': snprintf(tmp, sizeof tmp, "%02d/%02d/%02d", t->mon + 1, t->mday, t->year % 100); break;
            case 'X': snprintf(tmp, sizeof tmp, "%02d:%02d:%02d", t->hour, t->min, t->sec); break;
            case 'y': snprintf(tmp, sizeof tmp, "%02d", t->year % 100); break;
            case 'Y': snprintf(tmp, sizeof tmp, "%d", t->year + 1900); break;
            case 'z': add = "+0000"; break;
            case 'Z': add = "UTC"; break;
            case 'n': add = "\n"; break;
            case 't': add = "\t"; break;
            case '%': add = "%"; break;
            case 0: f--; break;
            default: snprintf(tmp, sizeof tmp, "%%%c", *f); break;
            }
        }
        size_t l = pxw_strlen(add);
        if (o + l >= n) return 0;
        pxw_memcpy(s + o, add, l);
        o += l;
    }
    if (o >= n) return 0;
    s[o] = 0;
    return o;
}
EXPORT size_t wcsftime(wchar_t* s, size_t n, const wchar_t* f, const struct tm_* t) {
    char f8[256], out[512];
    w2n(f8, sizeof f8, f);
    size_t r = strftime(out, sizeof out, f8, t);
    if (!r || r >= n) return 0;
    for (size_t i = 0; i <= r; i++) s[i] = (uint8_t)out[i];
    return r;
}
EXPORT char* asctime(const struct tm_* t) {
    char* b = td()->tmbuf;
    snprintf(b, 64, "%.3s %.3s %2d %02d:%02d:%02d %d\n", wdn[t->wday % 7], mon_n[t->mon % 12], t->mday, t->hour, t->min, t->sec, t->year + 1900);
    return b;
}
EXPORT char* _ctime64(const time64_t* t) { struct tm_* m = _gmtime64(t); return m ? asctime(m) : 0; }
EXPORT char* ctime(const time64_t* t) { return _ctime64(t); }
typedef struct { time64_t time; unsigned short millitm; short tz, dst; } timeb64_t;
EXPORT void _ftime64(timeb64_t* b) {
    uint64_t ft; GetSystemTimeAsFileTime(&ft);
    b->time = (time64_t)(ft / 10000000ULL) - 11644473600LL;
    b->millitm = (unsigned short)(ft / 10000 % 1000);
    b->tz = 0; b->dst = 0;
}
EXPORT void _ftime(timeb64_t* b) { _ftime64(b); }
EXPORT int _ftime64_s(timeb64_t* b) { _ftime64(b); return 0; }
EXPORT char* _strdate(char* s) { time64_t t = _time64(0); struct tm_ m; to_tm(t, &m); snprintf(s, 9, "%02d/%02d/%02d", m.mon + 1, m.mday, m.year % 100); return s; }
EXPORT char* _strtime(char* s) { time64_t t = _time64(0); struct tm_ m; to_tm(t, &m); snprintf(s, 9, "%02d:%02d:%02d", m.hour, m.min, m.sec); return s; }

// ---------------------------------------------------------------- setjmp / longjmp (msvcrt's _JUMP_BUFFER)
EXPORT __attribute__((naked, returns_twice)) int _setjmp(void* buf, void* frame) {
    __asm__ volatile(
        "mov %rdx, 0(%rcx)\n mov %rbx, 8(%rcx)\n lea 8(%rsp), %rax\n mov %rax, 16(%rcx)\n"
        "mov %rbp, 24(%rcx)\n mov %rsi, 32(%rcx)\n mov %rdi, 40(%rcx)\n mov %r12, 48(%rcx)\n"
        "mov %r13, 56(%rcx)\n mov %r14, 64(%rcx)\n mov %r15, 72(%rcx)\n mov (%rsp), %rax\n mov %rax, 80(%rcx)\n"
        "stmxcsr 88(%rcx)\n fnstcw 92(%rcx)\n"
        "movdqu %xmm6, 96(%rcx)\n movdqu %xmm7, 112(%rcx)\n movdqu %xmm8, 128(%rcx)\n movdqu %xmm9, 144(%rcx)\n"
        "movdqu %xmm10, 160(%rcx)\n movdqu %xmm11, 176(%rcx)\n movdqu %xmm12, 192(%rcx)\n movdqu %xmm13, 208(%rcx)\n"
        "movdqu %xmm14, 224(%rcx)\n movdqu %xmm15, 240(%rcx)\n"
        "xor %eax, %eax\n ret\n");
}
EXPORT __attribute__((naked, returns_twice)) int _setjmpex(void* buf, void* frame) {
    __asm__ volatile("jmp _setjmp\n");
}
EXPORT __attribute__((naked, noreturn)) void longjmp(void* buf, int v) {
    __asm__ volatile(
        "mov %edx, %eax\n test %eax, %eax\n jnz 1f\n mov $1, %eax\n1:\n"
        "mov 8(%rcx), %rbx\n mov 24(%rcx), %rbp\n mov 32(%rcx), %rsi\n mov 40(%rcx), %rdi\n"
        "mov 48(%rcx), %r12\n mov 56(%rcx), %r13\n mov 64(%rcx), %r14\n mov 72(%rcx), %r15\n"
        "ldmxcsr 88(%rcx)\n fnclex\n fldcw 92(%rcx)\n"
        "movdqu 96(%rcx), %xmm6\n movdqu 112(%rcx), %xmm7\n movdqu 128(%rcx), %xmm8\n movdqu 144(%rcx), %xmm9\n"
        "movdqu 160(%rcx), %xmm10\n movdqu 176(%rcx), %xmm11\n movdqu 192(%rcx), %xmm12\n movdqu 208(%rcx), %xmm13\n"
        "movdqu 224(%rcx), %xmm14\n movdqu 240(%rcx), %xmm15\n"
        "mov 16(%rcx), %rsp\n jmp *80(%rcx)\n");
}

// ---------------------------------------------------------------- floating point state
EXPORT unsigned _statusfp(void) {
    unsigned m; __asm__ volatile("stmxcsr %0" : "=m"(m));
    unsigned r = 0;
    if (m & 1) r |= 0x10;      // invalid
    if (m & 4) r |= 0x08;      // zero divide
    if (m & 8) r |= 0x04;      // overflow
    if (m & 16) r |= 0x02;     // underflow
    if (m & 32) r |= 0x01;     // inexact
    if (m & 2) r |= 0x80000;   // denormal
    return r;
}
EXPORT unsigned _clearfp(void) {
    unsigned r = _statusfp(), m;
    __asm__ volatile("stmxcsr %0" : "=m"(m));
    m &= ~63u;
    __asm__ volatile("ldmxcsr %0; fnclex" :: "m"(m));
    return r;
}
EXPORT void _fpreset(void) {
    unsigned m = 0x1F80;
    __asm__ volatile("fninit; ldmxcsr %0" :: "m"(m));
}
EXPORT void fpreset(void) { _fpreset(); }
static unsigned cw_cur = 0x0009001F;        // _CW_DEFAULT on x64: all masked, nearest, 53 bits
EXPORT unsigned _controlfp(unsigned nw, unsigned mask) {
    mask &= ~0x00080000u;                    // denormal control is not ours to change
    cw_cur = (cw_cur & ~mask) | (nw & mask);
    unsigned m;
    __asm__ volatile("stmxcsr %0" : "=m"(m));
    m &= ~(0x1F80u | 0x6000u);
    if (cw_cur & 0x10) m |= 0x0080;   // invalid
    if (cw_cur & 0x08) m |= 0x0200;   // zero divide
    if (cw_cur & 0x04) m |= 0x0400;   // overflow
    if (cw_cur & 0x02) m |= 0x0800;   // underflow
    if (cw_cur & 0x01) m |= 0x1000;   // inexact
    m |= 0x0100;                       // denormal stays masked
    unsigned rc = cw_cur & 0x300;      // _RC_NEAR 0, DOWN 0x100, UP 0x200, CHOP 0x300
    m |= rc == 0x100 ? 0x2000 : rc == 0x200 ? 0x4000 : rc == 0x300 ? 0x6000 : 0;
    __asm__ volatile("ldmxcsr %0" :: "m"(m));
    return cw_cur;
}
EXPORT unsigned _control87(unsigned nw, unsigned mask) { return _controlfp(nw, mask); }
EXPORT int _controlfp_s(unsigned* cur, unsigned nw, unsigned mask) { unsigned r = _controlfp(nw, mask); if (cur) *cur = r; return 0; }
EXPORT int* __fpe_flt_rounds(void) { static int r = 1; return &r; }

// ---------------------------------------------------------------- locale ("C" only)
static char lc_dot[] = ".", lc_empty[] = "", lc_grp[] = "";
static struct {
    char* p[10];
    char c[8];
    wchar_t* w[6];
} lconv_ = { { lc_dot, lc_empty, lc_grp, lc_empty, lc_empty, lc_empty, lc_empty, lc_grp, lc_empty, lc_empty },
             { 127, 127, 127, 127, 127, 127, 127, 127 }, { 0 } };
static wchar_t lcw_dot[] = { '.', 0 }, lcw_empty[] = { 0 };
EXPORT void* localeconv(void) {
    if (!lconv_.w[0]) { lconv_.w[0] = lcw_dot; for (int i = 1; i < 6; i++) lconv_.w[i] = lcw_empty; }
    return &lconv_;
}
static char lc_c[] = "C";
static wchar_t lcw_c[] = { 'C', 0 };
EXPORT char* setlocale(int cat, const char* loc) { (void)cat; (void)loc; return lc_c; }
EXPORT wchar_t* _wsetlocale(int cat, const wchar_t* loc) { (void)cat; (void)loc; return lcw_c; }
EXPORT void* _create_locale(int cat, const char* loc) { (void)cat; (void)loc; return &lconv_; }
EXPORT void _free_locale(void* l) { (void)l; }
EXPORT void* _get_current_locale(void) { return &lconv_; }
EXPORT int _setmbcp(int cp) { (void)cp; return 0; }
EXPORT int _getmbcp(void) { return 0; }
EXPORT int __lconv_init(void) { return 0; }
EXPORT unsigned char _mbctype[257];
EXPORT unsigned char* __p__mbctype(void) { return _mbctype; }
EXPORT int _ismbblead(unsigned c) { (void)c; return 0; }
EXPORT int _ismbbtrail(unsigned c) { (void)c; return 0; }

// ---------------------------------------------------------------- msvcrt's own math names
double hypot(double, double); double copysign(double, double); double nextafter(double, double);
double logb(double); double scalbn(double, int);
EXPORT double _hypot(double a, double b) { return hypot(a, b); }
EXPORT float _hypotf(float a, float b) { return (float)hypot(a, b); }
EXPORT double _copysign(double a, double b) { return copysign(a, b); }
EXPORT double _chgsign(double a) { return -a; }
EXPORT double _nextafter(double a, double b) { return nextafter(a, b); }
EXPORT double _logb(double a) { return logb(a); }
EXPORT double _scalb(double a, long e) { return scalbn(a, (int)e); }
EXPORT int _finite(double a) { return __builtin_isfinite(a); }
EXPORT int _finitef(float a) { return __builtin_isfinite(a); }
EXPORT int _isnan(double a) { return __builtin_isnan(a); }
EXPORT int _isnanf(float a) { return __builtin_isnan(a); }
EXPORT int _fpclass(double a) {
    uint64_t u; pxw_memcpy(&u, &a, 8);
    int neg = (int)(u >> 63);
    switch (__builtin_fpclassify(0, 1, 4, 3, 2, a)) {
    case 0: return (u >> 51) & 1 ? 0x0002 : 0x0001;      // quiet / signaling NaN
    case 1: return neg ? 0x0004 : 0x0200;
    case 2: return neg ? 0x0020 : 0x0040;
    case 3: return neg ? 0x0010 : 0x0080;
    default: return neg ? 0x0008 : 0x0100;
    }
}
EXPORT int __fpclassify(double a) { return __builtin_fpclassify(0x100, 0x500, 0x400, 0x4400, 0x4000, a); }
EXPORT double _cabs(struct { double x, y; } c) { return hypot(c.x, c.y); }
EXPORT double _j0(double x) { double j0(double); return j0(x); }

// ---------------------------------------------------------------- stage 69: exceptions
#include "eh.c"

// ---------------------------------------------------------------- the DLL's start
EXPORT BOOL DllMain(void* inst, DWORD reason, void* reserved) {
    (void)inst; (void)reserved;
    if (reason == 2 || reason == 3) {        // a thread starts or ends
        if (reason == 3 && tslot != 0xFFFFFFFF) {
            tdata_t* t = (tdata_t*)TlsGetValue(tslot);
            if (t) { TlsSetValue(tslot, 0); if (t->ehp) PxHeapFree(t->ehp); PxHeapFree(t); }
        }
        return TRUE;
    }
    if (reason != 1) { if (reason == 0) fflush(0); return TRUE; }
    ctype_init();
    tdata0.rnd = 1;
    PxSetEhHook((uint64_t)px_catch_ret, (void*)eh_hook, (void*)eh_say);
    tslot = TlsAlloc();
    InitializeCriticalSection(fdlock);
    InitializeCriticalSection(ioblock);
    for (int i = 0; i < 64; i++) InitializeCriticalSection(crtlocks[i]);
    for (int i = 0; i < NIOB; i++) InitializeCriticalSection(fst[i].lock);
    static const DWORD stdh[3] = { STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE };
    for (int i = 0; i < 3; i++) {
        HANDLE h = GetStdHandle(stdh[i]);
        fdt[i].h = h; fdt[i].open = h != 0 && h != INVALID_HANDLE_VALUE;
        fdt[i].flags = O_TEXT | (i ? O_WRONLY : O_RDONLY);
        fdt[i].tty = GetFileType(h) == 2;
        MSFILE* f = &_iob[i];
        f->_file = i;
        f->_flag = i ? IOWRT : IOREAD;
        fst[i].used = 1; fst[i].unget = -1;
        fst[i].bmode = (i == 2 || fdt[i].tty) ? IONBF : IOFBF;
    }
    _acmdln = GetCommandLineA();
    static char pgm[260];
    GetModuleFileNameA(0, pgm, sizeof pgm);
    _pgmptr = pgm;
    QueryPerformanceCounter(&clock_start);
    return TRUE;
}

// long double is double on Windows x64
double frexp(double, int*); double fmod(double, double); double fabs(double);
EXPORT long double frexpl(long double x, int* e) { return frexp(x, e); }
EXPORT long double copysignl(long double a, long double b) { return copysign(a, b); }
EXPORT long double fmodl(long double a, long double b) { return fmod(a, b); }
EXPORT long double fabsl(long double a) { return fabs(a); }
EXPORT long double scalbnl(long double a, int e) { return scalbn(a, e); }
EXPORT long double ldexpl(long double a, int e) { return scalbn(a, e); }
int __signgam;

// ---------------------------------------------------------------- the UCRT's names (ucrtbase.dll and
// the api-ms-win-crt-* sets, which the kernel finds here): programs built against the newer C runtime
#define UCRT_SNPRINTF 2     // _CRT_INTERNAL_PRINTF_STANDARD_SNPRINTF_BEHAVIOR
#define UCRT_LEGACY_WIDE 4  // _CRT_INTERNAL_PRINTF_LEGACY_WIDE_SPECIFIERS
EXPORT int __stdio_common_vfprintf(unsigned long long opt, MSFILE* f, const char* fmt, void* loc, va_list ap) {
    (void)opt; (void)loc;
    return vfmt_file(f, fmt, ap, 0);
}
EXPORT int __stdio_common_vfprintf_s(unsigned long long opt, MSFILE* f, const char* fmt, void* loc, va_list ap) { return __stdio_common_vfprintf(opt, f, fmt, loc, ap); }
EXPORT int __stdio_common_vfprintf_p(unsigned long long opt, MSFILE* f, const char* fmt, void* loc, va_list ap) { return __stdio_common_vfprintf(opt, f, fmt, loc, ap); }
EXPORT int __stdio_common_vsprintf(unsigned long long opt, char* buf, size_t n, const char* fmt, void* loc, va_list ap) {
    (void)loc;
    va_list a2;
    va_copy(a2, ap);
    int need = vfmt_mem(0, 0, fmt, a2, 0);
    va_end(a2);
    if (need < 0 || !buf || !n) return need;
    vfmt_mem(buf, n, fmt, ap, 0);
    if ((size_t)need < n) { buf[need] = 0; return need; }
    buf[n - 1] = 0;
    return (opt & UCRT_SNPRINTF) ? need : -1;
}
EXPORT int __stdio_common_vsprintf_s(unsigned long long opt, char* buf, size_t n, const char* fmt, void* loc, va_list ap) {
    (void)opt;
    int r = __stdio_common_vsprintf(UCRT_SNPRINTF, buf, n, fmt, loc, ap);
    if (r < 0 || (size_t)r >= n) { if (buf && n) buf[0] = 0; return -1; }
    return r;
}
EXPORT int __stdio_common_vsnprintf_s(unsigned long long opt, char* buf, size_t n, size_t c, const char* fmt, void* loc, va_list ap) {
    (void)opt; (void)loc;
    return _vsnprintf_s(buf, n, c, fmt, ap);
}
EXPORT int __stdio_common_vsprintf_p(unsigned long long opt, char* buf, size_t n, const char* fmt, void* loc, va_list ap) { return __stdio_common_vsprintf(opt, buf, n, fmt, loc, ap); }
static int vwfmt_opt(unsigned long long opt, wchar_t* out, size_t cap, const wchar_t* fmt, va_list ap, MSFILE* to) {
    // standard C (the default): %s is narrow in wide printf; legacy: msvcrt's (wide)
    char* f8 = w2u(fmt);
    if (!f8) return seterr(ENOMEM);
    int wide = (opt & UCRT_LEGACY_WIDE) != 0;
    int r;
    if (to) { r = vfmt_file(to, f8, ap, wide); free(f8); return r; }
    va_list a2;
    va_copy(a2, ap);
    int n = vfmt_mem(0, 0, f8, a2, wide);
    va_end(a2);
    if (n < 0) { free(f8); return n; }
    char* tmp = (char*)malloc((size_t)n + 1);
    if (!tmp) { free(f8); return seterr(ENOMEM); }
    vfmt_mem(tmp, (size_t)n, f8, ap, wide);
    free(f8);
    size_t w = w_from_u8(0, 0, tmp, (size_t)n);
    if (out && cap) w_from_u8(out, cap, tmp, (size_t)n);
    free(tmp);
    if (!out || !cap) return (int)w;
    if (w < cap) { out[w] = 0; return (int)w; }
    out[cap - 1] = 0;
    return (opt & UCRT_SNPRINTF) ? (int)w : -1;
}
EXPORT int __stdio_common_vfwprintf(unsigned long long opt, MSFILE* f, const wchar_t* fmt, void* loc, va_list ap) { (void)loc; return vwfmt_opt(opt, 0, 0, fmt, ap, f); }
EXPORT int __stdio_common_vfwprintf_s(unsigned long long opt, MSFILE* f, const wchar_t* fmt, void* loc, va_list ap) { return __stdio_common_vfwprintf(opt, f, fmt, loc, ap); }
EXPORT int __stdio_common_vswprintf(unsigned long long opt, wchar_t* b, size_t n, const wchar_t* fmt, void* loc, va_list ap) { (void)loc; return vwfmt_opt(opt, b, n, fmt, ap, 0); }
EXPORT int __stdio_common_vswprintf_s(unsigned long long opt, wchar_t* b, size_t n, const wchar_t* fmt, void* loc, va_list ap) {
    int r = __stdio_common_vswprintf(opt | UCRT_SNPRINTF, b, n, fmt, loc, ap);
    if (r < 0 || (size_t)r >= n) { if (b && n) b[0] = 0; return -1; }
    return r;
}
EXPORT int __stdio_common_vsscanf(unsigned long long opt, const char* s, size_t n, const char* fmt, void* loc, va_list ap) {
    (void)opt; (void)loc;
    if (n != (size_t)-1 && n < pxw_strlen(s)) {
        char* t = (char*)malloc(n + 1);
        if (!t) return seterr(ENOMEM);
        pxw_memcpy(t, s, n); t[n] = 0;
        int r = vscan_str(t, fmt, ap, 0);
        free(t);
        return r;
    }
    return vscan_str(s, fmt, ap, 0);
}
EXPORT int __stdio_common_vfscanf(unsigned long long opt, MSFILE* f, const char* fmt, void* loc, va_list ap) { (void)opt; (void)loc; return vscan_file(f, fmt, ap); }
EXPORT int __stdio_common_vswscanf(unsigned long long opt, const wchar_t* s, size_t n, const wchar_t* fmt, void* loc, va_list ap) {
    (void)opt; (void)loc; (void)n;
    char* a = w2u(s); char* b = w2u(fmt);
    int r = a && b ? vscan_str(a, b, ap, (opt & UCRT_LEGACY_WIDE) != 0) : -1;
    free(a); free(b);
    return r;
}

// start-up and exit, as the UCRT's start-up code calls them
EXPORT int _configure_narrow_argv(int mode) { (void)mode; args_build(); return 0; }
EXPORT int _configure_wide_argv(int mode) { (void)mode; args_build(); return 0; }
EXPORT int _initialize_narrow_environment(void) { if (!_environ) _environ = env_build(); __initenv = _environ; return 0; }
EXPORT int _initialize_wide_environment(void) { if (!_wenviron) _wenviron = wenv_build(); __winitenv = _wenviron; return 0; }
EXPORT char** _get_initial_narrow_environment(void) { _initialize_narrow_environment(); return _environ; }
EXPORT wchar_t** _get_initial_wide_environment(void) { _initialize_wide_environment(); return _wenviron; }
EXPORT char* _get_narrow_winmain_command_line(void) {
    char* p = _acmdln ? _acmdln : (char*)"";
    int q = 0;
    while (*p && (q || (*p != ' ' && *p != '\t'))) { if (*p == '"') q = !q; p++; }
    while (*p == ' ' || *p == '\t') p++;
    return p;
}
static wchar_t wcmd_empty[1];
EXPORT wchar_t* _get_wide_winmain_command_line(void) { return wcmd_empty; }
EXPORT int _get_wpgmptr(wchar_t** p) { static wchar_t w[260]; w_from_u8(w, 259, _pgmptr ? _pgmptr : "", pxw_strlen(_pgmptr ? _pgmptr : "")); *p = w; return 0; }
EXPORT int _crt_atexit(vfn_t f) { return add_exit(f); }
EXPORT int _crt_at_quick_exit(vfn_t f) { (void)f; return 0; }
EXPORT int at_quick_exit(vfn_t f) { (void)f; return 0; }
typedef struct { vfn_t* first; vfn_t* last; vfn_t* end; } onexit_table_t;
EXPORT int _initialize_onexit_table(onexit_table_t* t) { if (!t) return -1; t->first = t->last = t->end = 0; return 0; }
EXPORT int _register_onexit_function(onexit_table_t* t, vfn_t f) {
    if (!t) return -1;
    _lock(8);
    if (t->last == t->end) {
        size_t n = (size_t)(t->end - t->first), nn = n ? n * 2 : 32;
        vfn_t* p = (vfn_t*)realloc(t->first, nn * sizeof(vfn_t));
        if (!p) { _unlock(8); return -1; }
        t->last = p + n; t->first = p; t->end = p + nn;
    }
    *t->last++ = f;
    _unlock(8);
    return 0;
}
EXPORT int _execute_onexit_table(onexit_table_t* t) {
    if (!t) return -1;
    _lock(8);
    vfn_t* a = t->first; vfn_t* b = t->last;
    t->first = t->last = t->end = 0;
    _unlock(8);
    while (b > a) { --b; if (*b) (*b)(); }
    free(a);
    return 0;
}
EXPORT void _register_thread_local_exe_atexit_callback(void* f) { (void)f; }
EXPORT int _seh_filter_exe(unsigned long code, void* p) { (void)code; (void)p; return 0; }
EXPORT int _seh_filter_dll(unsigned long code, void* p) { (void)code; (void)p; return 0; }
EXPORT int _set_fmode(int m) { _fmode = m; return 0; }
EXPORT int _get_fmode(int* m) { if (m) *m = _fmode; return 0; }
EXPORT int* __daylight(void) { return &_daylight; }
EXPORT long* __dstbias(void) { return &_dstbias; }
EXPORT int* __timezone(void) { return &_timezone; }
EXPORT char** __tzname(void) { return _tzname; }
EXPORT int _get_timezone(long* s) { *s = 0; return 0; }
EXPORT int _get_daylight(int* d) { *d = 0; return 0; }
EXPORT __attribute__((naked, returns_twice)) int __intrinsic_setjmpex(void* buf, void* frame) { __asm__ volatile("jmp _setjmp\n"); }
EXPORT __attribute__((naked, returns_twice)) int __intrinsic_setjmp(void* buf, void* frame) { __asm__ volatile("jmp _setjmp\n"); }
EXPORT void* _set_new_handler(void* h) { (void)h; return 0; }
EXPORT int _callnewh(size_t n) { (void)n; return 0; }
EXPORT void* _calloc_base(size_t a, size_t b) { return calloc(a, b); }
EXPORT void* _malloc_base(size_t n) { return malloc(n); }
EXPORT void _free_base(void* p) { free(p); }
EXPORT void* _realloc_base(void* p, size_t n) { return realloc(p, n); }
EXPORT void* _o_malloc(size_t n) { return malloc(n); }
EXPORT void _o_free(void* p) { free(p); }
EXPORT int __stdio_common_vfwscanf(unsigned long long opt, MSFILE* f, const wchar_t* fmt, void* loc, va_list ap) {
    (void)opt; (void)loc;
    char* b = w2u(fmt);
    int r = b ? vscan_file(f, b, ap) : -1;
    free(b);
    return r;
}
EXPORT unsigned long long* __local_stdio_printf_options(void) { static unsigned long long o; return &o; }
EXPORT unsigned long long* __local_stdio_scanf_options(void) { static unsigned long long o; return &o; }
EXPORT int _fseeki64_nolock(MSFILE* f, long long o, int w) { return _fseeki64(f, o, w); }
EXPORT long long _ftelli64_nolock(MSFILE* f) { return _ftelli64(f); }
EXPORT int _fflush_nolock(MSFILE* f) { return f ? f_flush(f) : fflush(0); }
EXPORT int _fclose_nolock(MSFILE* f) { return fclose(f); }
EXPORT int _ungetc_nolock(int c, MSFILE* f) { return ungetc(c, f); }

// a few names the newer runtime also exports
double j0(double); double j1(double); double jn(int, double); double y0(double); double y1(double); double yn(int, double);
EXPORT double _j1(double x) { return j1(x); }
EXPORT double _jn(int n, double x) { return jn(n, x); }
EXPORT double _y0(double x) { return y0(x); }
EXPORT double _y1(double x) { return y1(x); }
EXPORT double _yn(int n, double x) { return yn(n, x); }

// --- Stage 67: what msvcp140 (the Microsoft STL) and MSVC C++ programs need besides ---

// Locale names per category: NULL is the "C" locale
static wchar_t* lc_names[6];
EXPORT wchar_t** ___lc_locale_name_func(void) { return lc_names; }
EXPORT void _lock_locales(void) {}
EXPORT void _unlock_locales(void) {}

// Day and month names ("C" locale), as the UCRT hands them to the STL's time facets
static char* dup_s(const char* s) { size_t n = strlen(s) + 1; char* p = (char*)malloc(n); if (p) memcpy(p, s, n); return p; }
static wchar_t* dup_w(const char* s) {
    size_t n = strlen(s) + 1;
    wchar_t* p = (wchar_t*)malloc(n * sizeof(wchar_t));
    if (p) for (size_t i = 0; i < n; i++) p[i] = (uint8_t)s[i];
    return p;
}
#define PX_DAYS ":Sun:Sunday:Mon:Monday:Tue:Tuesday:Wed:Wednesday:Thu:Thursday:Fri:Friday:Sat:Saturday"
#define PX_MONTHS ":Jan:January:Feb:February:Mar:March:Apr:April:May:May:Jun:June:Jul:July:Aug:August:Sep:September:Oct:October:Nov:November:Dec:December"
EXPORT char* _Getdays(void) { return dup_s(PX_DAYS); }
EXPORT char* _Getmonths(void) { return dup_s(PX_MONTHS); }
EXPORT wchar_t* _W_Getdays(void) { return dup_w(PX_DAYS); }
EXPORT wchar_t* _W_Getmonths(void) { return dup_w(PX_MONTHS); }
// Opaque to the STL: passed back to strftime-like calls (which use the "C" names) and freed
EXPORT void* _Gettnames(void) { return calloc(1, 64); }
EXPORT void* _W_Gettnames(void) { return calloc(1, 64); }
EXPORT size_t _Strftime(char* s, size_t n, const char* f, const struct tm_* t, void* names) { (void)names; return strftime(s, n, f, t); }

// The STL's filebuf may work straight in a FILE's buffer; Proxima's FILEs keep theirs
// elsewhere, so it is given an empty one (and goes through fread/fwrite/fgetc)
typedef struct { char* base; char* ptr; int cnt; } sbp_t;
static sbp_t sbp[NIOB];
EXPORT int _get_stream_buffer_pointers(MSFILE* f, char*** base, char*** ptr, int** cnt) {
    if (!is_iob(f)) return EINVAL;
    sbp_t* b = &sbp[f - _iob];
    b->base = b->ptr = 0;
    b->cnt = 0;
    if (base) *base = &b->base;
    if (ptr) *ptr = &b->ptr;
    if (cnt) *cnt = &b->cnt;
    return 0;
}

EXPORT wchar_t* _wgetcwd(wchar_t* buf, int n) {
    char tmp[260];
    if (!_getcwd(tmp, sizeof tmp)) return 0;
    size_t len = strlen(tmp);
    if (!buf) { n = (int)len + 1; buf = (wchar_t*)malloc((size_t)n * sizeof(wchar_t)); if (!buf) return 0; }
    if ((int)len + 1 > n) { seterr(ERANGE); return 0; }
    for (size_t i = 0; i <= len; i++) buf[i] = (uint8_t)tmp[i];
    return buf;
}
EXPORT int _wrmdir(const wchar_t* p) { char* s = w2u(p); int r = s ? _rmdir(s) : -1; free(s); return r; }
EXPORT int _wsopen_dispatch(const wchar_t* path, int flags, int share, int pm, int* fd, int secure) {
    (void)share; (void)pm; (void)secure;
    *fd = _wopen(path, flags);
    return *fd < 0 ? td()->err : 0;
}
EXPORT int _sopen_dispatch(const char* path, int flags, int share, int pm, int* fd, int secure) {
    (void)share; (void)pm; (void)secure;
    *fd = _open(path, flags);
    return *fd < 0 ? td()->err : 0;
}
// Sign bits (the UCRT's _dsign family)
EXPORT int _dsign(double x) { uint64_t u; memcpy(&u, &x, 8); return (int)(u >> 63) ? 0x8000 : 0; }
EXPORT int _fdsign(float x) { uint32_t u; memcpy(&u, &x, 4); return (int)(u >> 31) ? 0x8000 : 0; }
EXPORT int _ldsign(long double x) { return _dsign((double)x); }
EXPORT size_t _Wcsftime(wchar_t* s, size_t n, const wchar_t* f, const struct tm_* t, void* names) { (void)names; return wcsftime(s, n, f, t); }
EXPORT float wcstof(const wchar_t* s, wchar_t** e) { return (float)wcstod(s, e); }
EXPORT long double wcstold(const wchar_t* s, wchar_t** e) { return wcstod(s, e); }
double lgamma(double);
EXPORT long double lgammal(long double x) { return lgamma((double)x); }

// Stage 74 (SwiftShader's C++ runtime asks for these)
EXPORT size_t wcsxfrm(wchar_t* d, const wchar_t* s, size_t n) {
    size_t l = wcslen(s);
    if (n) { size_t k = l < n - 1 ? l : n - 1; memcpy(d, s, k * sizeof(wchar_t)); d[k] = 0; }
    return l;
}
EXPORT int _heapwalk(void* entry) { (void)entry; return -5; }   // _HEAPEND: nothing to walk
