// Stage 66 (Win Hop): Proxima's kernel32.dll, the Win32 calls console
// programs use, on Proxima's system calls. Paths: "C:\dir\file" and
// "\dir\file" both mean /dir/file on the Proxima disk.
#define PXW_KERNEL32
#include "pxw.h"

#define ERROR_SUCCESS 0
#define ERROR_FILE_NOT_FOUND 2
#define ERROR_PATH_NOT_FOUND 3
#define ERROR_ACCESS_DENIED 5
#define ERROR_INVALID_HANDLE 6
#define ERROR_NOT_ENOUGH_MEMORY 8
#define ERROR_NO_MORE_FILES 18
#define ERROR_HANDLE_EOF 38
#define ERROR_NOT_SUPPORTED 50
#define ERROR_FILE_EXISTS 80
#define ERROR_INVALID_PARAMETER 87
#define ERROR_INSUFFICIENT_BUFFER 122
#define ERROR_MOD_NOT_FOUND 126
#define ERROR_PROC_NOT_FOUND 127
#define ERROR_ALREADY_EXISTS 183
#define ERROR_ENVVAR_NOT_FOUND 203
#define ERROR_BROKEN_PIPE 109
#define ERROR_NO_DATA 232
#define STILL_ACTIVE 259
#define WAIT_OBJECT_0 0
#define WAIT_TIMEOUT 258
#define WAIT_FAILED 0xFFFFFFFFu
#define INFINITE 0xFFFFFFFFu

EXPORT DWORD GetLastError(void) { return *(DWORD*)(pxw_teb() + TEB_LAST_ERROR); }
EXPORT void SetLastError(DWORD e) { *(DWORD*)(pxw_teb() + TEB_LAST_ERROR) = e; }
static BOOL fail(DWORD e) { SetLastError(e); return FALSE; }

static void* zalloc(size_t n) { return PxHeapAlloc(n, 1); }

// --- Objects behind handles -------------------------------------------------------

enum { K_FILE = 1, K_CONSOLE, K_EVENT, K_MUTEX, K_SEM, K_THREAD, K_FIND, K_PROCESS, K_PIPE };   // K_PIPE: stage 72
typedef struct kobj {
    uint32_t magic, kind;
    int64_t fd;                // files
    int write, append;
    volatile int32_t word;     // events (signalled), mutex (owner count), semaphore (count), thread (done)
    int32_t manual, max;
    uint32_t owner, depth;     // mutex
    uint32_t exit_code, tid;   // thread
    void* (*start)(void*);
    void* param;
    char pattern[64];          // find: what to match
    int64_t dirfd;
    char path[264];            // files: the Proxima path it was opened by
    uint64_t due;              // waitable timers: when (ms of uptime)
    uint8_t* dbuf;             // find: records read from the folder and not yet used
    int32_t dpos, dlen;
} kobj_t;
#define KMAGIC 0x4B4F424Au

static kobj_t std_obj[3];

static kobj_t* obj(HANDLE h) {
    if (h == (HANDLE)(intptr_t)-10 || h == (HANDLE)(intptr_t)-11 || h == (HANDLE)(intptr_t)-12)
        return &std_obj[-(intptr_t)h - 10];
    kobj_t* o = (kobj_t*)h;
    if (!o || o == INVALID_HANDLE_VALUE || ((uintptr_t)o & 7) || o->magic != KMAGIC) return NULL;
    return o;
}

static kobj_t* new_obj(uint32_t kind) {
    kobj_t* o = (kobj_t*)zalloc(sizeof(kobj_t));
    if (!o) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    o->magic = KMAGIC;
    o->kind = kind;
    o->fd = -1;
    o->dirfd = -1;
    return o;
}

// stage 72: a program started by another can have pipes for these
static HANDLE std_h[3] = { &std_obj[0], &std_obj[1], &std_obj[2] };
EXPORT HANDLE GetStdHandle(DWORD which) {
    int i = (int)(-(int32_t)which) - 10;           // STD_INPUT_HANDLE -10, OUTPUT -11, ERROR -12
    if (i < 0 || i > 2) return INVALID_HANDLE_VALUE;
    return std_h[i];
}
EXPORT BOOL SetStdHandle(DWORD which, HANDLE h) {
    int i = (int)(-(int32_t)which) - 10;
    if (i < 0 || i > 2) return fail(ERROR_INVALID_PARAMETER);
    std_h[i] = h;
    return TRUE;
}

#define FMAP_MAGIC_ 0x50414D46u
EXPORT BOOL CloseHandle(HANDLE h) {
    // stage 67: a file mapping (CreateFileMapping) is closed like any handle
    if ((uint64_t)h > 0x10000 && (uint64_t)h < (1ULL << 47) && !((uint64_t)h & 7) && *(const uint32_t*)h == FMAP_MAGIC_) {
        *(uint32_t*)h = 0;
        PxHeapFree(h);
        return TRUE;
    }
    kobj_t* o = obj(h);
    if (!o) return fail(ERROR_INVALID_HANDLE);
    if (o >= std_obj && o < std_obj + 3) return TRUE;
    if (o->kind == K_PIPE || o->kind == K_PROCESS) { if (o->fd >= 0) q1(PXH_CLOSE, o->fd); o->fd = -1; }
    if (o->fd >= 0) q1(PX_CLOSE, o->fd);
    if (o->dirfd >= 0) q1(PX_CLOSE, o->dirfd);
    if (o->dbuf) PxHeapFree(o->dbuf);
    if (o->kind == K_THREAD && !__atomic_load_n(&o->word, __ATOMIC_ACQUIRE)) { o->magic = 0x44454144; return TRUE; }   // still running: it frees nothing
    o->magic = 0;
    PxHeapFree(o);
    return TRUE;
}

EXPORT BOOL DuplicateHandle(HANDLE sp, HANDLE src, HANDLE tp, HANDLE* out, DWORD acc, BOOL inh, DWORD opt) {
    (void)sp; (void)tp; (void)acc; (void)inh; (void)opt;
    if (out) *out = src;
    return TRUE;
}

// --- Paths ------------------------------------------------------------------------------

// "C:\a\b" -> "/a/b" (Proxima's disk is the one drive)
static int px_path(const char* in, char* out, size_t cap) {
    size_t n = 0;
    const char* p = in;
    if (((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) && p[1] == ':') {
        p += 2;
        if (*p != '\\' && *p != '/') { if (n + 1 >= cap) return 0; out[n++] = '/'; }
    }
    if (p[0] == '\\' && p[1] == '\\' && p[2] == '?' && p[3] == '\\') return px_path(p + 4, out, cap);
    for (; *p; p++) {
        if (n + 1 >= cap) return 0;
        out[n++] = *p == '\\' ? '/' : *p;
    }
    out[n] = 0;
    return 1;
}

static int utf8_from_w(const WCHAR* w, char* out, size_t cap) {
    size_t n = 0;
    for (; *w; w++) {
        uint32_t c = *w;
        if (c >= 0xD800 && c < 0xDC00 && w[1] >= 0xDC00 && w[1] < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (w[1] - 0xDC00); w++; }
        if (c < 0x80) { if (n + 1 >= cap) return 0; out[n++] = (char)c; }
        else if (c < 0x800) { if (n + 2 >= cap) return 0; out[n++] = (char)(0xC0 | (c >> 6)); out[n++] = (char)(0x80 | (c & 63)); }
        else if (c < 0x10000) { if (n + 3 >= cap) return 0; out[n++] = (char)(0xE0 | (c >> 12)); out[n++] = (char)(0x80 | ((c >> 6) & 63)); out[n++] = (char)(0x80 | (c & 63)); }
        else { if (n + 4 >= cap) return 0; out[n++] = (char)(0xF0 | (c >> 18)); out[n++] = (char)(0x80 | ((c >> 12) & 63)); out[n++] = (char)(0x80 | ((c >> 6) & 63)); out[n++] = (char)(0x80 | (c & 63)); }
    }
    out[n] = 0;
    return 1;
}

// --- Files ----------------------------------------------------------------------------

#define GENERIC_READ  0x80000000u
#define GENERIC_WRITE 0x40000000u
#define FILE_APPEND_DATA 0x4u

EXPORT HANDLE CreateFileA(LPCSTR name, DWORD access, DWORD share, void* sa, DWORD disp, DWORD flags, HANDLE tmpl) {
    (void)share; (void)sa; (void)flags; (void)tmpl;
    char p[260];
    if (!name || !px_path(name, p, sizeof p)) { SetLastError(ERROR_PATH_NOT_FOUND); return INVALID_HANDLE_VALUE; }
    // Console devices
    if ((pxw_up(name[0]) == 'C' && pxw_up(name[1]) == 'O' && pxw_up(name[2]) == 'N') && (!name[3] || name[3] == '$')) {
        return &std_obj[(access & GENERIC_WRITE) ? 1 : 0];
    }
    px_stat_t st;
    int exists = q2(PX_STAT, (int64_t)p, (int64_t)&st) >= 0;
    if (exists && st.kind == 3 && !(flags & 0x02000000)) { SetLastError(ERROR_ACCESS_DENIED); return INVALID_HANDLE_VALUE; }
    if (disp == 1 && exists) { SetLastError(ERROR_FILE_EXISTS); return INVALID_HANDLE_VALUE; }   // CREATE_NEW
    if ((disp == 3 || disp == 5) && !exists) { SetLastError(ERROR_FILE_NOT_FOUND); return INVALID_HANDLE_VALUE; }
    kobj_t* o = new_obj(K_FILE);
    if (!o) return INVALID_HANDLE_VALUE;
    int64_t fd;
    if (access & (GENERIC_WRITE | FILE_APPEND_DATA | 0x2)) {
        int append = !(disp == 2 || disp == 5 || disp == 1) && exists;   // keep what is there
        fd = q2(PX_CREATE, (int64_t)p, append);
        o->write = 1;
        o->append = append;
    } else {
        fd = q1(PX_OPEN, (int64_t)p);
    }
    if (fd < 0) {
        PxHeapFree(o);
        SetLastError(fd == -13 ? ERROR_ACCESS_DENIED : ERROR_FILE_NOT_FOUND);
        return INVALID_HANDLE_VALUE;
    }
    o->fd = fd;
    pxw_memcpy(o->path, p, pxw_strlen(p) + 1);
    SetLastError((disp == 2 || disp == 4) && exists ? ERROR_ALREADY_EXISTS : 0);
    return o;
}
EXPORT HANDLE CreateFileW(LPCWSTR name, DWORD access, DWORD share, void* sa, DWORD disp, DWORD flags, HANDLE tmpl) {
    char n[520];
    if (!name || !utf8_from_w(name, n, sizeof n)) { SetLastError(ERROR_PATH_NOT_FOUND); return INVALID_HANDLE_VALUE; }
    return CreateFileA(n, access, share, sa, disp, flags, tmpl);
}

// The terminal does not draw colours or move the cursor yet, so the escape codes
// programs send for that (ESC [ ... letter) are left out of what it is given;
// the state carries over between writes
static volatile int32_t con_lock;
static int con_esc;                  // 0 text, 1 after ESC, 2 inside ESC [ ..., 3 inside ESC ] ... (until BEL or ESC \)
static void console_out(const char* s, DWORD n) {
    char out[512];
    DWORD k = 0;
    while (__atomic_exchange_n(&con_lock, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause();
    for (DWORD i = 0; i < n; i++) {
        uint8_t c = (uint8_t)s[i];
        if (con_esc == 1) { con_esc = c == '[' ? 2 : c == ']' ? 3 : 0; continue; }
        if (con_esc == 2) { if (c >= 0x40 && c <= 0x7E) con_esc = 0; continue; }
        if (con_esc == 3) { if (c == 7) con_esc = 0; else if (c == 0x1B) con_esc = 1; continue; }
        if (c == 0x1B) { con_esc = 1; continue; }
        out[k++] = (char)c;
        if (k == sizeof out) { q2(PX_CONSOLE_WRITE, (int64_t)out, k); k = 0; }
    }
    if (k) q2(PX_CONSOLE_WRITE, (int64_t)out, k);
    __atomic_store_n(&con_lock, 0, __ATOMIC_RELEASE);
}

// --- Pipes (stage 72) ------------------------------------------------------------------
// An anonymous pipe is a kernel channel: each write goes as messages of up to
// 4 KB, a read takes one message and keeps what the reader had no room for.
// The writer's end gone (closed, or its program ended) is the end of the pipe.
#define PIPE_MSG 4096
static BOOL pipe_write(kobj_t* o, const uint8_t* b, DWORD n, DWORD* done) {
    DWORD sent = 0;
    while (sent < n) {
        uint32_t k = n - sent > PIPE_MSG ? PIPE_MSG : n - sent;
        pxh_msg_t m = { (uint64_t)(b + sent), k, 0, 0 };
        int64_t r = q4(PXH_SEND, o->fd, (int64_t)&m, 0, 0);
        if (r == -PXE_AGAIN) { q1(PX_SLEEP, 1); continue; }   // the reader is behind: wait for room
        if (r < 0) { if (done) *done = sent; return fail(r == -PXE_PIPE ? ERROR_NO_DATA : ERROR_INVALID_HANDLE); }
        sent += k;
    }
    if (done) *done = sent;
    return TRUE;
}
// got: 0 waits for a message, else only looks (timeout 1 ms)
static int64_t pipe_fill(kobj_t* o, int look) {
    if (o->dpos < o->dlen) return o->dlen - o->dpos;
    if (!o->dbuf && !(o->dbuf = (uint8_t*)PxHeapAlloc(PIPE_MSG, 0))) return -PXE_AGAIN;
    pxh_msg_t m = { (uint64_t)o->dbuf, PIPE_MSG, 0, 0 };
    int64_t r = q4(PXH_RECV, o->fd, (int64_t)&m, look ? 1 : 0, 0);
    if (r < 0) return r;
    o->dpos = 0;
    o->dlen = (int32_t)r;
    return r;
}
static BOOL pipe_read(kobj_t* o, uint8_t* b, DWORD n, DWORD* done) {
    if (!n) return TRUE;
    int64_t r;
    do r = pipe_fill(o, 0); while (r == 0);             // (an empty message is not the end)
    if (r == -PXE_PIPE) return fail(ERROR_BROKEN_PIPE);
    if (r < 0) return fail(ERROR_INVALID_HANDLE);
    DWORD k = (DWORD)(o->dlen - o->dpos) < n ? (DWORD)(o->dlen - o->dpos) : n;
    pxw_memcpy(b, o->dbuf + o->dpos, k);
    o->dpos += (int32_t)k;
    if (done) *done = k;
    return TRUE;
}

EXPORT BOOL WriteFile(HANDLE h, LPCVOID buf, DWORD n, DWORD* done, void* ovl) {
    (void)ovl;
    kobj_t* o = obj(h);
    if (done) *done = 0;
    if (!o) return fail(ERROR_INVALID_HANDLE);
    if (o >= std_obj && o < std_obj + 3) {
        if (n) console_out((const char*)buf, n);
        if (done) *done = n;
        return TRUE;
    }
    if (o->kind == K_PIPE) return pipe_write(o, (const uint8_t*)buf, n, done);
    if (o->kind != K_FILE || !o->write) return fail(ERROR_ACCESS_DENIED);
    int64_t r = q3(PX_FWRITE, o->fd, (int64_t)buf, n);
    if (r < 0) return fail(ERROR_ACCESS_DENIED);
    if (done) *done = (DWORD)r;
    return TRUE;
}

EXPORT BOOL ReadFile(HANDLE h, LPVOID buf, DWORD n, DWORD* done, void* ovl) {
    (void)ovl;
    kobj_t* o = obj(h);
    if (done) *done = 0;
    if (!o) return fail(ERROR_INVALID_HANDLE);
    if (o >= std_obj && o < std_obj + 3) return TRUE;      // no keyboard input for programs yet: end of file
    if (o->kind == K_PIPE) return pipe_read(o, (uint8_t*)buf, n, done);
    if (o->kind != K_FILE || o->write) return fail(ERROR_ACCESS_DENIED);
    int64_t r = q3(PX_READ, o->fd, (int64_t)buf, n);
    if (r < 0) return fail(ERROR_ACCESS_DENIED);
    if (done) *done = (DWORD)r;
    return TRUE;
}

EXPORT BOOL FlushFileBuffers(HANDLE h) {
    kobj_t* o = obj(h);
    if (!o) return fail(ERROR_INVALID_HANDLE);
    if (o->kind == K_FILE && o->fd >= 0) q1(PX_FSYNC, o->fd);
    return TRUE;
}

EXPORT DWORD GetFileType(HANDLE h) {
    kobj_t* o = obj(h);
    if (!o) { SetLastError(ERROR_INVALID_HANDLE); return 0; }
    if (o->kind == K_PIPE) return 3;                         // FILE_TYPE_PIPE
    return (o >= std_obj && o < std_obj + 3) ? 2 : 1;      // FILE_TYPE_CHAR, FILE_TYPE_DISK
}

EXPORT BOOL GetFileSizeEx(HANDLE h, LONGLONG* size) {
    kobj_t* o = obj(h);
    if (!o || o->kind != K_FILE) return fail(ERROR_INVALID_HANDLE);
    px_stat_t st;
    if (q2(PX_FSTAT, o->fd, (int64_t)&st) < 0) return fail(ERROR_INVALID_HANDLE);
    *size = (LONGLONG)st.size;
    return TRUE;
}
EXPORT DWORD GetFileSize(HANDLE h, DWORD* high) {
    LONGLONG s = 0;
    if (!GetFileSizeEx(h, &s)) return 0xFFFFFFFFu;
    if (high) *high = (DWORD)(s >> 32);
    return (DWORD)s;
}

EXPORT BOOL SetFilePointerEx(HANDLE h, LONGLONG dist, LONGLONG* out, DWORD how) {
    kobj_t* o = obj(h);
    if (!o || o->kind != K_FILE) return fail(ERROR_INVALID_HANDLE);
    int64_t r;
    if (o->write) {                                  // files being written only grow at the end
        px_stat_t st;
        if (dist == 0 && (how == 1 || how == 2)) {
            r = q2(PX_FSTAT, o->fd, (int64_t)&st) >= 0 ? (int64_t)st.size : 0;
        } else return fail(ERROR_NOT_SUPPORTED);
    } else {
        r = q3(PX_SEEK, o->fd, dist, how);
        if (r < 0) return fail(ERROR_INVALID_PARAMETER);
    }
    if (out) *out = r;
    return TRUE;
}
EXPORT DWORD SetFilePointer(HANDLE h, LONG dist, LONG* high, DWORD how) {
    LONGLONG d = high ? ((LONGLONG)*high << 32) | (DWORD)dist : dist, r = 0;
    if (!SetFilePointerEx(h, d, &r, how)) return 0xFFFFFFFFu;
    if (high) *high = (LONG)(r >> 32);
    return (DWORD)r;
}
EXPORT BOOL SetEndOfFile(HANDLE h) { (void)h; return TRUE; }

EXPORT BOOL DeleteFileA(LPCSTR name) {
    char p[260];
    if (!px_path(name, p, sizeof p)) return fail(ERROR_PATH_NOT_FOUND);
    return q1(PX_UNLINK, (int64_t)p) >= 0 ? TRUE : fail(ERROR_FILE_NOT_FOUND);
}
EXPORT BOOL DeleteFileW(LPCWSTR name) { char n[520]; return utf8_from_w(name, n, sizeof n) ? DeleteFileA(n) : fail(ERROR_PATH_NOT_FOUND); }
EXPORT BOOL CreateDirectoryA(LPCSTR name, void* sa) {
    (void)sa;
    char p[260];
    if (!px_path(name, p, sizeof p)) return fail(ERROR_PATH_NOT_FOUND);
    int64_t r = q1(PX_MKDIR, (int64_t)p);
    return r >= 0 ? TRUE : fail(r == -17 ? ERROR_ALREADY_EXISTS : ERROR_PATH_NOT_FOUND);
}
EXPORT BOOL CreateDirectoryW(LPCWSTR name, void* sa) { char n[520]; return utf8_from_w(name, n, sizeof n) ? CreateDirectoryA(n, sa) : fail(ERROR_PATH_NOT_FOUND); }
EXPORT BOOL RemoveDirectoryA(LPCSTR name) {
    char p[260];
    if (!px_path(name, p, sizeof p)) return fail(ERROR_PATH_NOT_FOUND);
    return q1(PX_RMDIR, (int64_t)p) >= 0 ? TRUE : fail(ERROR_ACCESS_DENIED);
}
EXPORT BOOL MoveFileA(LPCSTR from, LPCSTR to) {
    char a[260], b[260];
    if (!px_path(from, a, sizeof a) || !px_path(to, b, sizeof b)) return fail(ERROR_PATH_NOT_FOUND);
    return q2(PX_RENAME, (int64_t)a, (int64_t)b) >= 0 ? TRUE : fail(ERROR_ACCESS_DENIED);
}
EXPORT BOOL MoveFileExA(LPCSTR from, LPCSTR to, DWORD flags) {
    if ((flags & 1) && to) DeleteFileA(to);        // MOVEFILE_REPLACE_EXISTING
    return MoveFileA(from, to);
}
EXPORT DWORD GetFileAttributesA(LPCSTR name) {
    char p[260];
    px_stat_t st;
    if (!px_path(name, p, sizeof p) || q2(PX_STAT, (int64_t)p, (int64_t)&st) < 0) { SetLastError(ERROR_FILE_NOT_FOUND); return 0xFFFFFFFFu; }
    DWORD a = st.attr & 0x27;
    if (st.kind == 3) a |= 0x10;
    return a ? a : 0x80;                              // FILE_ATTRIBUTE_NORMAL
}
EXPORT DWORD GetFileAttributesW(LPCWSTR name) { char n[520]; return utf8_from_w(name, n, sizeof n) ? GetFileAttributesA(n) : 0xFFFFFFFFu; }

EXPORT DWORD GetCurrentDirectoryA(DWORD n, LPSTR buf) {
    char cwd[256];
    int64_t len = q2(PX_GETCWD, (int64_t)cwd, sizeof cwd);
    if (len < 0) len = 0;
    cwd[len] = 0;
    // "C:\" + path with backslashes
    char out[260];
    size_t k = 0;
    out[k++] = 'C'; out[k++] = ':';
    const char* s = cwd;
    if (*s != '/') out[k++] = '\\';
    for (; *s && k < 258; s++) out[k++] = *s == '/' ? '\\' : *s;
    out[k] = 0;
    if (!buf || n <= k) return (DWORD)k + 1;
    pxw_memcpy(buf, out, k + 1);
    return (DWORD)k;
}
EXPORT BOOL SetCurrentDirectoryA(LPCSTR name) {
    char p[260];
    if (!px_path(name, p, sizeof p)) return fail(ERROR_PATH_NOT_FOUND);
    return q1(PX_CHDIR, (int64_t)p) >= 0 ? TRUE : fail(ERROR_PATH_NOT_FOUND);
}

// --- Console ----------------------------------------------------------------------------

EXPORT BOOL GetConsoleMode(HANDLE h, DWORD* mode) {
    kobj_t* o = obj(h);
    if (!o || !(o >= std_obj && o < std_obj + 3)) return fail(ERROR_INVALID_HANDLE);
    if (mode) *mode = 3;
    return TRUE;
}
// ENABLE_VIRTUAL_TERMINAL_PROCESSING (0x4 on an output) is refused: the terminal
// does not take escape codes yet, so programs that ask fall back to plain text
EXPORT BOOL SetConsoleMode(HANDLE h, DWORD mode) {
    kobj_t* o = obj(h);
    if (!o || !(o >= std_obj && o < std_obj + 3)) return fail(ERROR_INVALID_HANDLE);
    if (o != std_obj && (mode & 0x4)) return fail(ERROR_INVALID_PARAMETER);
    return TRUE;
}
EXPORT BOOL WriteConsoleA(HANDLE h, const void* buf, DWORD n, DWORD* done, void* r) { (void)r; return WriteFile(h, buf, n, done, NULL); }
EXPORT BOOL WriteConsoleW(HANDLE h, const void* buf, DWORD n, DWORD* done, void* r) {
    (void)r;
    char tmp[1024];
    const WCHAR* w = (const WCHAR*)buf;
    DWORD i = 0;
    while (i < n) {
        WCHAR part[256];
        DWORD k = 0;
        while (i < n && k < 255) part[k++] = w[i++];
        part[k] = 0;
        if (!utf8_from_w(part, tmp, sizeof tmp)) return fail(ERROR_INVALID_PARAMETER);
        WriteFile(h, tmp, (DWORD)pxw_strlen(tmp), NULL, NULL);
    }
    if (done) *done = n;
    return TRUE;
}
EXPORT UINT GetConsoleOutputCP(void) { return 65001; }
EXPORT UINT GetConsoleCP(void) { return 65001; }
EXPORT BOOL SetConsoleOutputCP(UINT cp) { (void)cp; return TRUE; }
EXPORT BOOL SetConsoleCP(UINT cp) { (void)cp; return TRUE; }
EXPORT BOOL SetConsoleCtrlHandler(void* fn, BOOL add) { (void)fn; (void)add; return TRUE; }

// --- Code pages (UTF-8 everywhere: CP_ACP is 65001) --------------------------------------

EXPORT UINT GetACP(void) { return 65001; }
EXPORT UINT GetOEMCP(void) { return 65001; }
EXPORT BOOL IsValidCodePage(UINT cp) { return cp == 65001 || cp == 0 || cp == 1252 || cp == 437 || cp == 20127; }
EXPORT BOOL IsDBCSLeadByteEx(UINT cp, BYTE c) { (void)cp; (void)c; return FALSE; }
EXPORT BOOL IsDBCSLeadByte(BYTE c) { (void)c; return FALSE; }
typedef struct { UINT MaxCharSize; BYTE DefaultChar[2]; BYTE LeadByte[12]; } CPINFO;
EXPORT BOOL GetCPInfo(UINT cp, CPINFO* ci) {
    (void)cp;
    pxw_memset(ci, 0, sizeof *ci);
    ci->MaxCharSize = 4;
    ci->DefaultChar[0] = '?';
    return TRUE;
}

EXPORT int MultiByteToWideChar(UINT cp, DWORD flags, LPCSTR s, int n, LPWSTR w, int wn) {
    (void)cp; (void)flags;
    if (n < 0) n = (int)pxw_strlen(s) + 1;
    int out = 0;
    for (int i = 0; i < n;) {
        uint32_t c = (uint8_t)s[i];
        int len = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        if (c >= 0x80 && c < 0xC0) { c = 0xFFFD; len = 1; }
        else if (len > 1) {
            if (i + len > n) { c = 0xFFFD; len = n - i; }
            else {
                c &= len == 2 ? 0x1F : len == 3 ? 0x0F : 0x07;
                for (int k = 1; k < len; k++) c = (c << 6) | ((uint8_t)s[i + k] & 63);
            }
        }
        i += len;
        int units = c >= 0x10000 ? 2 : 1;
        if (wn) {
            if (out + units > wn) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
            if (units == 2) { c -= 0x10000; w[out] = (WCHAR)(0xD800 + (c >> 10)); w[out + 1] = (WCHAR)(0xDC00 + (c & 0x3FF)); }
            else w[out] = (WCHAR)c;
        }
        out += units;
    }
    return out;
}

EXPORT int WideCharToMultiByte(UINT cp, DWORD flags, LPCWSTR w, int wn, LPSTR s, int n, LPCSTR defc, BOOL* used) {
    (void)cp; (void)flags; (void)defc;
    if (used) *used = FALSE;
    if (wn < 0) wn = (int)pxw_wcslen(w) + 1;
    int out = 0;
    for (int i = 0; i < wn; i++) {
        uint32_t c = w[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < wn && w[i + 1] >= 0xDC00 && w[i + 1] < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (w[i + 1] - 0xDC00); i++; }
        char b[4];
        int len;
        if (c < 0x80) { b[0] = (char)c; len = 1; }
        else if (c < 0x800) { b[0] = (char)(0xC0 | (c >> 6)); b[1] = (char)(0x80 | (c & 63)); len = 2; }
        else if (c < 0x10000) { b[0] = (char)(0xE0 | (c >> 12)); b[1] = (char)(0x80 | ((c >> 6) & 63)); b[2] = (char)(0x80 | (c & 63)); len = 3; }
        else { b[0] = (char)(0xF0 | (c >> 18)); b[1] = (char)(0x80 | ((c >> 12) & 63)); b[2] = (char)(0x80 | ((c >> 6) & 63)); b[3] = (char)(0x80 | (c & 63)); len = 4; }
        if (n) {
            if (out + len > n) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
            pxw_memcpy(s + out, b, (size_t)len);
        }
        out += len;
    }
    return out;
}

// --- Memory --------------------------------------------------------------------------

#define MEM_COMMIT 0x1000
#define MEM_RESERVE 0x2000
#define MEM_RELEASE 0x8000
#define PAGE_NOACCESS 0x01
#define PAGE_READONLY 0x02
#define PAGE_READWRITE 0x04
#define PAGE_EXECUTE 0x10
#define PAGE_EXECUTE_READ 0x20
#define PAGE_EXECUTE_READWRITE 0x40

static int px_prot(DWORD p) {
    if (p & (PAGE_READWRITE | 0x08)) return PXV_WRITE;
    if (p & PAGE_EXECUTE_READWRITE) return PXV_WRITE;       // W^X: writable, not runnable (VirtualProtect makes it runnable)
    if (p & (PAGE_EXECUTE | PAGE_EXECUTE_READ | 0x80)) return PXV_EXEC;
    return 0;
}

// Sizes of what VirtualAlloc handed out (VirtualFree takes 0 for "all of it")
typedef struct { uint64_t at, len; } vblk_t;
static vblk_t vblk[512];
static volatile int vlock;
static void vb_lock(void) { while (__atomic_exchange_n(&vlock, 1, __ATOMIC_ACQUIRE)) q0(PX_YIELD); }
static void vb_unlock(void) { __atomic_store_n(&vlock, 0, __ATOMIC_RELEASE); }

EXPORT LPVOID VirtualAlloc(LPVOID addr, SIZE_T size, DWORD type, DWORD prot) {
    if (!size) { SetLastError(ERROR_INVALID_PARAMETER); return NULL; }
    size = (size + 4095) & ~(SIZE_T)4095;
    if (addr && (type & MEM_COMMIT) && !(type & MEM_RESERVE)) {
        // Committing what was reserved: reserved memory is already there (zero on first touch)
        int64_t r = q3(PX_VM_PROTECT, (int64_t)((uint64_t)addr & ~4095ULL), (int64_t)size, px_prot(prot));
        if (r < 0) { SetLastError(ERROR_INVALID_PARAMETER); return NULL; }
        return addr;
    }
    int64_t r = q3(PX_VM_MAP, (int64_t)addr, (int64_t)size, px_prot(prot) | (addr ? PXV_FIXED : 0));
    if (r < 0) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    vb_lock();
    for (int i = 0; i < 512; i++) if (!vblk[i].at) { vblk[i].at = (uint64_t)r; vblk[i].len = size; break; }
    vb_unlock();
    return (LPVOID)r;
}

EXPORT BOOL VirtualFree(LPVOID addr, SIZE_T size, DWORD type) {
    if (!(type & MEM_RELEASE)) return TRUE;          // decommit: keep it (it is zero only after a release)
    uint64_t len = size;
    vb_lock();
    for (int i = 0; i < 512; i++)
        if (vblk[i].at == (uint64_t)addr) { if (!len) len = vblk[i].len; vblk[i].at = 0; break; }
    vb_unlock();
    if (!len) return fail(ERROR_INVALID_PARAMETER);
    return q2(PX_VM_UNMAP, (int64_t)addr, (int64_t)len) >= 0 ? TRUE : fail(ERROR_INVALID_PARAMETER);
}

// The module an address is in, and the protection its section gives it
static const pxwin_mod_t* mod_at(uint64_t a) { return PxModuleOf(a); }
static DWORD image_prot(const pxwin_mod_t* m, uint64_t a, uint64_t* sec_start, uint64_t* sec_len) {
    const uint8_t* img = (const uint8_t*)m->base;
    uint32_t nt; pxw_memcpy(&nt, img + 0x3C, 4);
    uint16_t nsec, ohs; pxw_memcpy(&nsec, img + nt + 6, 2); pxw_memcpy(&ohs, img + nt + 20, 2);
    const uint8_t* sh = img + nt + 24 + ohs;
    uint64_t rva = a - m->base;
    for (int i = 0; i < nsec; i++) {
        uint32_t vs, va, ch;
        pxw_memcpy(&vs, sh + i * 40 + 8, 4); pxw_memcpy(&va, sh + i * 40 + 12, 4); pxw_memcpy(&ch, sh + i * 40 + 36, 4);
        if (rva >= va && rva < va + ((vs + 4095) & ~4095u)) {
            *sec_start = m->base + va;
            *sec_len = (vs + 4095) & ~4095u;
            if (ch & 0x20000000) return (ch & 0x80000000) ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ;
            return (ch & 0x80000000) ? PAGE_READWRITE : PAGE_READONLY;
        }
    }
    *sec_start = m->base;
    *sec_len = 4096;
    return PAGE_READONLY;
}

typedef struct {
    void* BaseAddress; void* AllocationBase; DWORD AllocationProtect; WORD PartitionId;
    SIZE_T RegionSize; DWORD State; DWORD Protect; DWORD Type;
} MBI;

EXPORT SIZE_T VirtualQuery(LPCVOID addr, MBI* mi, SIZE_T len) {
    if (len < sizeof(MBI)) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
    uint64_t a = (uint64_t)addr & ~4095ULL;
    pxw_memset(mi, 0, sizeof *mi);
    const pxwin_mod_t* m = mod_at(a);
    if (m) {
        uint64_t s, l;
        DWORD p = image_prot(m, a, &s, &l);
        mi->BaseAddress = (void*)s;
        mi->AllocationBase = (void*)m->base;
        mi->AllocationProtect = PAGE_EXECUTE_READWRITE;
        mi->RegionSize = l;
        mi->State = MEM_COMMIT;
        mi->Protect = p;
        mi->Type = 0x1000000;                            // MEM_IMAGE
        return sizeof(MBI);
    }
    mi->BaseAddress = (void*)a;
    mi->AllocationBase = (void*)a;
    mi->AllocationProtect = PAGE_READWRITE;
    mi->RegionSize = 4096;
    mi->State = MEM_COMMIT;
    mi->Protect = PAGE_READWRITE;
    mi->Type = 0x20000;                                  // MEM_PRIVATE
    vb_lock();
    for (int i = 0; i < 512; i++)
        if (vblk[i].at && a >= vblk[i].at && a < vblk[i].at + vblk[i].len) {
            mi->AllocationBase = (void*)vblk[i].at;
            mi->RegionSize = vblk[i].at + vblk[i].len - a;
            break;
        }
    vb_unlock();
    return sizeof(MBI);
}

EXPORT BOOL VirtualProtect(LPVOID addr, SIZE_T size, DWORD prot, DWORD* old) {
    uint64_t a = (uint64_t)addr & ~4095ULL;
    uint64_t end = ((uint64_t)addr + size + 4095) & ~4095ULL;
    const pxwin_mod_t* m = mod_at(a);
    if (m) {                                             // a program's or library's own pages: as they are
        uint64_t s, l;
        if (old) *old = image_prot(m, a, &s, &l);
        return TRUE;
    }
    if (old) *old = PAGE_READWRITE;
    return q3(PX_VM_PROTECT, (int64_t)a, (int64_t)(end - a), px_prot(prot)) >= 0 ? TRUE : fail(ERROR_INVALID_PARAMETER);
}

EXPORT HANDLE GetProcessHeap(void) { return *(HANDLE*)((uint8_t*)*(uint64_t*)(pxw_teb() + TEB_PEB) + PEB_HEAP); }
EXPORT HANDLE HeapCreate(DWORD o, SIZE_T i, SIZE_T m) { (void)o; (void)i; (void)m; return GetProcessHeap(); }
EXPORT BOOL HeapDestroy(HANDLE h) { (void)h; return TRUE; }
EXPORT LPVOID HeapAlloc(HANDLE h, DWORD flags, SIZE_T n) {
    (void)h;
    void* p = PxHeapAlloc(n, (flags & 8) != 0);
    if (!p) SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return p;
}
EXPORT BOOL HeapFree(HANDLE h, DWORD flags, LPVOID p) { (void)h; (void)flags; PxHeapFree(p); return TRUE; }
EXPORT LPVOID HeapReAlloc(HANDLE h, DWORD flags, LPVOID p, SIZE_T n) {
    (void)h;
    size_t old = PxHeapSize(p);
    void* q = PxHeapReAlloc(p, n);
    if (q && (flags & 8) && n > old) pxw_memset((uint8_t*)q + old, 0, n - old);
    return q;
}
EXPORT SIZE_T HeapSize(HANDLE h, DWORD flags, LPCVOID p) { (void)h; (void)flags; return PxHeapSize(p); }
EXPORT BOOL HeapValidate(HANDLE h, DWORD f, LPCVOID p) { (void)h; (void)f; (void)p; return TRUE; }
EXPORT BOOL HeapSetInformation(HANDLE h, int c, void* i, SIZE_T n) { (void)h; (void)c; (void)i; (void)n; return TRUE; }
EXPORT HANDLE LocalAlloc(UINT flags, SIZE_T n) { return PxHeapAlloc(n, (flags & 0x40) != 0); }
EXPORT HANDLE LocalFree(HANDLE p) { PxHeapFree(p); return NULL; }
EXPORT HANDLE GlobalAlloc(UINT flags, SIZE_T n) { return PxHeapAlloc(n, (flags & 0x40) != 0); }
EXPORT HANDLE GlobalFree(HANDLE p) { PxHeapFree(p); return NULL; }

// --- Process and modules ---------------------------------------------------------------

EXPORT __attribute__((noreturn)) void ExitProcess(UINT code) { PxExit(code); }
EXPORT BOOL TerminateProcess(HANDLE h, UINT code) {
    if (h == (HANDLE)(intptr_t)-1) PxExit(code);
    kobj_t* o = obj(h);
    if (!o || o->kind != K_PROCESS) return fail(ERROR_INVALID_HANDLE);
    if (q1(PXH_KILL, o->fd) < 0) return fail(ERROR_ACCESS_DENIED);
    o->exit_code = code;
    o->word = 2;
    return TRUE;
}
EXPORT HANDLE GetCurrentProcess(void) { return (HANDLE)(intptr_t)-1; }
EXPORT HANDLE GetCurrentThread(void) { return (HANDLE)(intptr_t)-2; }
EXPORT DWORD GetCurrentProcessId(void) { return (DWORD)*(uint64_t*)(pxw_teb() + TEB_PID); }
EXPORT DWORD GetCurrentThreadId(void) { return (DWORD)*(uint64_t*)(pxw_teb() + TEB_TID); }
// 1 once the program behind o ended (its code in o->exit_code)
static int proc_done(kobj_t* o) {
    if (o->word) return 1;
    int64_t r = q2(SYS_WIN, PXWIN_CODE, o->fd);
    if (r == -PXE_AGAIN) return 0;
    if (o->word) return 1;                              // (killed here meanwhile: keep that code)
    o->exit_code = r < 0 ? 1 : (uint32_t)r;
    o->word = 1;
    return 1;
}
EXPORT BOOL GetExitCodeProcess(HANDLE h, DWORD* c) {
    kobj_t* o = obj(h);
    if (h == (HANDLE)(intptr_t)-1 || !o || o->kind != K_PROCESS) { if (c) *c = STILL_ACTIVE; return TRUE; }
    if (c) *c = proc_done(o) ? o->exit_code : STILL_ACTIVE;
    return TRUE;
}
EXPORT DWORD GetProcessId(HANDLE h) {
    kobj_t* o = obj(h);
    if (h == (HANDLE)(intptr_t)-1 || !o || o->kind != K_PROCESS) return GetCurrentProcessId();
    return o->tid;
}

static char cmd_a[512];
static WCHAR cmd_w[512];
EXPORT LPSTR GetCommandLineA(void) { return cmd_a; }
EXPORT LPWSTR GetCommandLineW(void) { return cmd_w; }

EXPORT HMODULE GetModuleHandleA(LPCSTR name) {
    if (!name) return (HMODULE)PxModule(NULL)->base;
    const char* b = name;
    for (const char* q = name; *q; q++) if (*q == '\\' || *q == '/') b = q + 1;
    const pxwin_mod_t* m = PxModule(b);
    if (!m) { SetLastError(ERROR_MOD_NOT_FOUND); return NULL; }
    return (HMODULE)m->base;
}
EXPORT HMODULE GetModuleHandleW(LPCWSTR name) {
    if (!name) return GetModuleHandleA(NULL);
    char n[260];
    return utf8_from_w(name, n, sizeof n) ? GetModuleHandleA(n) : NULL;
}
EXPORT BOOL GetModuleHandleExW(DWORD flags, LPCWSTR name, HMODULE* out) {
    if (flags & 4) {                                     // GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
        const pxwin_mod_t* m = mod_at((uint64_t)name);
        *out = m ? (HMODULE)m->base : NULL;
        return m != NULL;
    }
    *out = GetModuleHandleW(name);
    return *out != NULL;
}
// Stage 67: libraries are loaded for real (ntdll's PxLoad): Proxima's own from
// /EFI/WIN, others from the program's folder or the path given
EXPORT HMODULE LoadLibraryA(LPCSTR name) {
    if (!name || !*name) { SetLastError(ERROR_INVALID_PARAMETER); return NULL; }
    char p[260];
    if (!px_path(name, p, sizeof p)) { SetLastError(ERROR_MOD_NOT_FOUND); return NULL; }
    int slash = 0;
    for (const char* q = p; *q; q++) if (*q == '/') slash = 1;
    if (slash && p[0] != '/') {                                   // relative with folders: from the working folder
        char full[260];
        if (q2(PX_GETCWD, (int64_t)full, sizeof full) < 0) { SetLastError(ERROR_MOD_NOT_FOUND); return NULL; }
        size_t n = pxw_strlen(full), k = pxw_strlen(p);
        if (n + k + 2 > sizeof full) { SetLastError(ERROR_MOD_NOT_FOUND); return NULL; }
        if (!n || full[n - 1] != '/') full[n++] = '/';
        pxw_memcpy(full + n, p, k + 1);
        pxw_memcpy(p, full, n + k + 1);
    }
    void* h = PxLoad(p);
    if (!h) SetLastError(ERROR_MOD_NOT_FOUND);
    return (HMODULE)h;
}
EXPORT HMODULE LoadLibraryW(LPCWSTR name) {
    char n[260];
    if (!name || !utf8_from_w(name, n, sizeof n)) { SetLastError(ERROR_INVALID_PARAMETER); return NULL; }
    return LoadLibraryA(n);
}
EXPORT HMODULE LoadLibraryExA(LPCSTR name, HANDLE f, DWORD fl) {
    (void)f;
    if (fl & 0x22) return GetModuleHandleA(name);   // LOAD_LIBRARY_AS_DATAFILE(_EXCLUSIVE): only if loaded
    return LoadLibraryA(name);
}
EXPORT HMODULE LoadLibraryExW(LPCWSTR name, HANDLE f, DWORD fl) {
    char n[260];
    if (!name || !utf8_from_w(name, n, sizeof n)) { SetLastError(ERROR_INVALID_PARAMETER); return NULL; }
    return LoadLibraryExA(n, f, fl);
}
EXPORT BOOL FreeLibrary(HMODULE h) { (void)h; return TRUE; }       // libraries stay until the program ends
EXPORT BOOL DisableThreadLibraryCalls(HMODULE h) { PxNoThreadCalls((uint64_t)h); return TRUE; }
EXPORT BOOL GetModuleHandleExA(DWORD flags, LPCSTR name, HMODULE* out) {
    if (flags & 4) {
        const pxwin_mod_t* m = mod_at((uint64_t)name);
        *out = m ? (HMODULE)m->base : NULL;
        return m != NULL;
    }
    *out = GetModuleHandleA(name);
    return *out != NULL;
}
EXPORT void* GetProcAddress(HMODULE h, LPCSTR name) {
    if (!h) { SetLastError(ERROR_INVALID_HANDLE); return NULL; }
    void* p = (uintptr_t)name < 0x10000 ? PxExport((uint64_t)h, NULL, (uint32_t)(uintptr_t)name) : PxExport((uint64_t)h, name, 0);
    if (!p) SetLastError(ERROR_PROC_NOT_FOUND);
    return p;
}

static DWORD exe_path_a(char* out, DWORD n) {
    const pxwin_boot_t* b = pxw_boot();
    char p[260];
    size_t k = 0;
    p[k++] = 'C'; p[k++] = ':';
    for (const char* s = b->exe_path; *s && k < 258; s++) p[k++] = *s == '/' ? '\\' : *s;
    p[k] = 0;
    if (!n) return 0;
    size_t c = k < n - 1 ? k : n - 1;
    pxw_memcpy(out, p, c);
    out[c] = 0;
    if (k >= n) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return n; }
    return (DWORD)k;
}
EXPORT DWORD GetModuleFileNameA(HMODULE h, LPSTR out, DWORD n) {
    if (h && h != (HMODULE)PxModule(NULL)->base) {
        const pxwin_mod_t* m = mod_at((uint64_t)h);
        if (!m) { SetLastError(ERROR_MOD_NOT_FOUND); return 0; }
        char p[260];
        const char* sys = "C:\\WINDOWS\\SYSTEM32\\";
        size_t k = pxw_strlen(sys);
        pxw_memcpy(p, sys, k + 1);
        if (m->pad & 1) {                                // from the program's folder: beside the exe
            k = exe_path_a(p, sizeof p);
            while (k && p[k - 1] != '\\') k--;
        }
        for (const char* s = m->name; *s && k < 258; s++) p[k++] = *s;
        p[k] = 0;
        size_t c = k < n - 1 ? k : n - 1;
        pxw_memcpy(out, p, c);
        out[c] = 0;
        return (DWORD)c;
    }
    return exe_path_a(out, n);
}
EXPORT DWORD GetModuleFileNameW(HMODULE h, LPWSTR out, DWORD n) {
    char a[260];
    DWORD k = GetModuleFileNameA(h, a, sizeof a);
    DWORD i = 0;
    for (; i < k && i + 1 < n; i++) out[i] = (uint8_t)a[i];
    if (n) out[i] = 0;
    return i;
}

typedef struct {
    DWORD cb; LPSTR lpReserved, lpDesktop, lpTitle;
    DWORD dwX, dwY, dwXSize, dwYSize, dwXCountChars, dwYCountChars, dwFillAttribute, dwFlags;
    WORD wShowWindow, cbReserved2; BYTE* lpReserved2; HANDLE hStdInput, hStdOutput, hStdError;
} STARTUPINFOA;
EXPORT void GetStartupInfoA(STARTUPINFOA* si) {
    pxw_memset(si, 0, sizeof *si);
    si->cb = sizeof *si;
    si->hStdInput = &std_obj[0]; si->hStdOutput = &std_obj[1]; si->hStdError = &std_obj[2];
}
EXPORT void GetStartupInfoW(STARTUPINFOA* si) { GetStartupInfoA(si); }

// Environment: a small table of its own (Proxima programs start with none)
static char* env[64];
EXPORT DWORD GetEnvironmentVariableA(LPCSTR name, LPSTR buf, DWORD n) {
    size_t nl = pxw_strlen(name);
    for (int i = 0; i < 64; i++) {
        if (!env[i]) continue;
        int same = 1;
        for (size_t k = 0; k < nl; k++) if (pxw_up(env[i][k]) != pxw_up(name[k])) { same = 0; break; }
        if (!same || env[i][nl] != '=') continue;
        const char* v = env[i] + nl + 1;
        size_t vl = pxw_strlen(v);
        if (!buf || n <= vl) return (DWORD)vl + 1;
        pxw_memcpy(buf, v, vl + 1);
        return (DWORD)vl;
    }
    SetLastError(ERROR_ENVVAR_NOT_FOUND);
    return 0;
}
EXPORT DWORD GetEnvironmentVariableW(LPCWSTR name, LPWSTR buf, DWORD n) {
    char a[256], v[1024];
    if (!utf8_from_w(name, a, sizeof a)) return 0;
    DWORD k = GetEnvironmentVariableA(a, v, sizeof v);
    if (!k || k >= sizeof v) return k;
    if (!buf || n <= k) return k + 1;
    for (DWORD i = 0; i <= k; i++) buf[i] = (uint8_t)v[i];
    return k;
}
EXPORT BOOL SetEnvironmentVariableA(LPCSTR name, LPCSTR value) {
    size_t nl = pxw_strlen(name);
    int slot = -1;
    for (int i = 0; i < 64; i++) {
        if (!env[i]) { if (slot < 0) slot = i; continue; }
        int same = 1;
        for (size_t k = 0; k < nl; k++) if (pxw_up(env[i][k]) != pxw_up(name[k])) { same = 0; break; }
        if (same && env[i][nl] == '=') { PxHeapFree(env[i]); env[i] = NULL; slot = i; break; }
    }
    if (!value) return TRUE;
    if (slot < 0) return fail(ERROR_NOT_ENOUGH_MEMORY);
    size_t vl = pxw_strlen(value);
    char* e = (char*)PxHeapAlloc(nl + vl + 2, 0);
    if (!e) return fail(ERROR_NOT_ENOUGH_MEMORY);
    pxw_memcpy(e, name, nl); e[nl] = '='; pxw_memcpy(e + nl + 1, value, vl + 1);
    env[slot] = e;
    return TRUE;
}
EXPORT BOOL SetEnvironmentVariableW(LPCWSTR name, LPCWSTR value) {
    char a[256], v[1024];
    if (!utf8_from_w(name, a, sizeof a) || (value && !utf8_from_w(value, v, sizeof v))) return FALSE;
    return SetEnvironmentVariableA(a, value ? v : NULL);
}
// "A=1\0B=2\0\0"
EXPORT LPSTR GetEnvironmentStringsA(void) {
    size_t n = 2;
    for (int i = 0; i < 64; i++) if (env[i]) n += pxw_strlen(env[i]) + 1;
    char* out = (char*)PxHeapAlloc(n, 1);
    if (!out) return NULL;
    size_t k = 0;
    for (int i = 0; i < 64; i++) if (env[i]) { size_t l = pxw_strlen(env[i]); pxw_memcpy(out + k, env[i], l + 1); k += l + 1; }
    return out;
}
EXPORT LPWSTR GetEnvironmentStringsW(void) {
    char* a = GetEnvironmentStringsA();
    if (!a) return NULL;
    size_t n = 0;
    while (a[n] || a[n + 1]) n++;
    n += 2;
    WCHAR* w = (WCHAR*)PxHeapAlloc(n * 2 + 2, 1);
    if (w) MultiByteToWideChar(65001, 0, a, (int)n, w, (int)n);
    PxHeapFree(a);
    return w;
}
EXPORT BOOL FreeEnvironmentStringsA(LPSTR p) { PxHeapFree(p); return TRUE; }
EXPORT BOOL FreeEnvironmentStringsW(LPWSTR p) { PxHeapFree(p); return TRUE; }

// --- Errors and exceptions -------------------------------------------------------------

typedef long (*filter_t)(void*);
static filter_t top_filter;
EXPORT filter_t SetUnhandledExceptionFilter(filter_t f) { filter_t o = top_filter; top_filter = f; return o; }
EXPORT long UnhandledExceptionFilter(void* info) { (void)info; return 1; }
EXPORT UINT SetErrorMode(UINT m) { (void)m; return 0; }
EXPORT UINT GetErrorMode(void) { return 0; }
EXPORT BOOL IsDebuggerPresent(void) { return FALSE; }
EXPORT void OutputDebugStringA(LPCSTR s) { (void)s; }
EXPORT void OutputDebugStringW(LPCWSTR s) { (void)s; }
EXPORT void DebugBreak(void) { PxSay("\n[kernel32] DebugBreak\n"); PxExit(0x80000003); }

static void say_hex(uint64_t v) {
    char b[19];
    b[0] = '0'; b[1] = 'x';
    for (int i = 0; i < 16; i++) b[2 + i] = "0123456789abcdef"[(v >> (60 - 4 * i)) & 15];
    b[18] = 0;
    PxSay(b);
}

// --- Threads, waits and locks -------------------------------------------------------------

static int fx_wait(volatile int32_t* w, int32_t expected, DWORD ms) {
    int64_t r = q3(PX_FUTEX_WAIT, (int64_t)w, expected, ms == INFINITE ? 0 : (ms ? ms : 1));
    return r == -110 ? 0 : 1;                                   // timed out
}
static void fx_wake(volatile int32_t* w, int n) { q2(PX_FUTEX_WAKE, (int64_t)w, n); }

EXPORT void Sleep(DWORD ms) {
    if (!ms) q0(PX_YIELD);
    else q1(PX_SLEEP, ms == INFINITE ? 0x7FFFFFFF : ms);
}
EXPORT DWORD SleepEx(DWORD ms, BOOL alert) { (void)alert; Sleep(ms); return 0; }
EXPORT BOOL SwitchToThread(void) { q0(PX_YIELD); return TRUE; }

#define TEB_THREAD_OBJ 0x28                    // ArbitraryUserPointer: our thread object

typedef DWORD (*thread_fn_t)(void*);
EXPORT __attribute__((noreturn)) void ExitThread(DWORD code);
__attribute__((used)) void thread_main(kobj_t* o) {
    uint8_t* teb = PxThreadSetup();
    if (!teb) q0(PX_THREAD_EXIT);
    uint64_t v = (uint64_t)o; pxw_memcpy(teb + TEB_THREAD_OBJ, &v, 8);
    v = o->tid; pxw_memcpy(teb + TEB_TID, &v, 8);
    DWORD code = ((thread_fn_t)o->start)(o->param);
    ExitThread(code);
}
// The kernel starts a thread with its argument in RDI and the stack as given
__attribute__((naked)) static void thread_tramp(void) {
    __asm__ volatile("movq %rdi, %rcx\n\tandq $-16, %rsp\n\tsubq $32, %rsp\n\tcall thread_main\n\tud2\n\t");
}

EXPORT HANDLE CreateThread(void* sa, SIZE_T stack, thread_fn_t fn, LPVOID param, DWORD flags, DWORD* tid) {
    (void)sa; (void)flags;
    kobj_t* o = new_obj(K_THREAD);
    if (!o) return NULL;
    if (!stack || stack < (64u << 10)) stack = 1u << 20;
    stack = (stack + 4095) & ~(SIZE_T)4095;
    int64_t s = q3(PX_VM_MAP, 0, (int64_t)stack, PXV_WRITE | PXV_SMALL);
    if (s < 0) { PxHeapFree(o); SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    o->start = (void* (*)(void*))fn;
    o->param = param;
    int64_t id = q3(PX_THREAD_CREATE, (int64_t)thread_tramp, s + (int64_t)stack, (int64_t)o);
    if (id < 0) { q2(PX_VM_UNMAP, s, (int64_t)stack); PxHeapFree(o); SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    o->tid = (uint32_t)id;
    if (tid) *tid = (DWORD)id;
    return o;
}

EXPORT __attribute__((noreturn)) void ExitThread(DWORD code) {
    uint8_t* teb = pxw_teb();
    kobj_t* o = *(kobj_t**)(teb + TEB_THREAD_OBJ);
    PxThreadGone(teb);
    if (o) {
        o->exit_code = code;
        __atomic_store_n(&o->word, 1, __ATOMIC_RELEASE);
        fx_wake(&o->word, 0x7FFFFFFF);
    } else PxExit(code);                     // the first thread
    for (;;) q0(PX_THREAD_EXIT);
}
EXPORT BOOL GetExitCodeThread(HANDLE h, DWORD* code) {
    kobj_t* o = obj(h);
    if (!o || o->kind != K_THREAD) return fail(ERROR_INVALID_HANDLE);
    *code = __atomic_load_n(&o->word, __ATOMIC_ACQUIRE) ? o->exit_code : 259;
    return TRUE;
}
EXPORT DWORD GetThreadId(HANDLE h) { kobj_t* o = obj(h); return o && o->kind == K_THREAD ? o->tid : GetCurrentThreadId(); }
EXPORT DWORD ResumeThread(HANDLE h) { (void)h; return 0; }
EXPORT BOOL SetThreadPriority(HANDLE h, int p) { (void)h; (void)p; return TRUE; }
EXPORT int GetThreadPriority(HANDLE h) { (void)h; return 0; }

EXPORT HANDLE CreateEventA(void* sa, BOOL manual, BOOL init, LPCSTR name) {
    (void)sa; (void)name;
    kobj_t* o = new_obj(K_EVENT);
    if (!o) return NULL;
    o->manual = manual;
    o->word = init ? 1 : 0;
    return o;
}
EXPORT HANDLE CreateEventW(void* sa, BOOL manual, BOOL init, LPCWSTR name) { (void)name; return CreateEventA(sa, manual, init, NULL); }
EXPORT HANDLE CreateEventExW(void* sa, LPCWSTR name, DWORD flags, DWORD acc) { (void)acc; (void)name; return CreateEventA(sa, (flags & 1) != 0, (flags & 2) != 0, NULL); }
EXPORT BOOL SetEvent(HANDLE h) {
    kobj_t* o = obj(h);
    if (!o || o->kind != K_EVENT) return fail(ERROR_INVALID_HANDLE);
    __atomic_store_n(&o->word, 1, __ATOMIC_RELEASE);
    fx_wake(&o->word, o->manual ? 0x7FFFFFFF : 1);
    return TRUE;
}
EXPORT BOOL ResetEvent(HANDLE h) {
    kobj_t* o = obj(h);
    if (!o || o->kind != K_EVENT) return fail(ERROR_INVALID_HANDLE);
    __atomic_store_n(&o->word, 0, __ATOMIC_RELEASE);
    return TRUE;
}
EXPORT HANDLE CreateMutexA(void* sa, BOOL own, LPCSTR name) {
    (void)sa; (void)name;
    kobj_t* o = new_obj(K_MUTEX);
    if (!o) return NULL;
    if (own) { o->word = 1; o->owner = GetCurrentThreadId(); o->depth = 1; }
    return o;
}
EXPORT HANDLE CreateMutexW(void* sa, BOOL own, LPCWSTR name) { (void)name; return CreateMutexA(sa, own, NULL); }
EXPORT BOOL ReleaseMutex(HANDLE h) {
    kobj_t* o = obj(h);
    if (!o || o->kind != K_MUTEX || o->owner != GetCurrentThreadId()) return fail(ERROR_ACCESS_DENIED);
    if (--o->depth) return TRUE;
    o->owner = 0;
    __atomic_store_n(&o->word, 0, __ATOMIC_RELEASE);
    fx_wake(&o->word, 1);
    return TRUE;
}
EXPORT HANDLE CreateSemaphoreA(void* sa, LONG init, LONG max, LPCSTR name) {
    (void)sa; (void)name;
    kobj_t* o = new_obj(K_SEM);
    if (!o) return NULL;
    o->word = init;
    o->max = max;
    return o;
}
EXPORT HANDLE CreateSemaphoreW(void* sa, LONG init, LONG max, LPCWSTR name) { (void)name; return CreateSemaphoreA(sa, init, max, NULL); }
EXPORT HANDLE CreateSemaphoreExW(void* sa, LONG init, LONG max, LPCWSTR name, DWORD f, DWORD a) { (void)f; (void)a; (void)name; return CreateSemaphoreA(sa, init, max, NULL); }
EXPORT BOOL ReleaseSemaphore(HANDLE h, LONG n, LONG* prev) {
    kobj_t* o = obj(h);
    if (!o || o->kind != K_SEM) return fail(ERROR_INVALID_HANDLE);
    int32_t was = __atomic_fetch_add(&o->word, n, __ATOMIC_RELEASE);
    if (prev) *prev = was;
    fx_wake(&o->word, n);
    return TRUE;
}

// One try: 1 if h is signalled (and taken, for those that are taken)
static int take(kobj_t* o) {
    switch (o->kind) {
    case K_EVENT:
        if (o->manual) return __atomic_load_n(&o->word, __ATOMIC_ACQUIRE) != 0;
        { int32_t one = 1; return __atomic_compare_exchange_n(&o->word, &one, 0, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED); }
    case K_THREAD: return __atomic_load_n(&o->word, __ATOMIC_ACQUIRE) != 0;
    case K_PROCESS: return proc_done(o);
    case K_PIPE: return pipe_fill(o, 1) != 0;
    case K_MUTEX: {
        uint32_t me = GetCurrentThreadId();
        if (o->owner == me) { o->depth++; return 1; }
        int32_t z = 0;
        if (__atomic_compare_exchange_n(&o->word, &z, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) { o->owner = me; o->depth = 1; return 1; }
        return 0;
    }
    case K_SEM: {
        int32_t c = __atomic_load_n(&o->word, __ATOMIC_RELAXED);
        while (c > 0) if (__atomic_compare_exchange_n(&o->word, &c, c - 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return 1;
        return 0;
    }
    default: return 1;
    }
}
static int32_t want_value(kobj_t* o) { return o->kind == K_MUTEX ? 1 : 0; }   // the value meaning "not yet"

EXPORT DWORD WaitForSingleObject(HANDLE h, DWORD ms) {
    if (h == (HANDLE)(intptr_t)-1) { Sleep(INFINITE); return WAIT_FAILED; }
    kobj_t* o = obj(h);
    if (!o) { SetLastError(ERROR_INVALID_HANDLE); return WAIT_FAILED; }
    if (o >= std_obj && o < std_obj + 3) return WAIT_OBJECT_0;
    if (o->kind == K_PROCESS) {                          // stage 72: the kernel waits for it
        if (proc_done(o)) return WAIT_OBJECT_0;
        if (!ms) return WAIT_TIMEOUT;
        int64_t r = q2(PXH_WAIT, o->fd, ms == INFINITE ? 0 : ms);
        if (r == -PXE_TIMEDOUT) return WAIT_TIMEOUT;
        proc_done(o);
        return WAIT_OBJECT_0;
    }
    uint64_t start = (uint64_t)q0(PX_UPTIME_MS);
    for (;;) {
        if (take(o)) return WAIT_OBJECT_0;
        if (!ms) return WAIT_TIMEOUT;
        DWORD left = INFINITE;
        if (ms != INFINITE) {
            uint64_t now = (uint64_t)q0(PX_UPTIME_MS);
            if (now - start >= ms) return WAIT_TIMEOUT;
            left = (DWORD)(ms - (now - start));
        }
        int32_t v = __atomic_load_n(&o->word, __ATOMIC_ACQUIRE);
        if (v == want_value(o) || (o->kind == K_MUTEX && v != 0)) fx_wait(&o->word, v, left > 100 ? 100 : left);
    }
}
EXPORT DWORD WaitForSingleObjectEx(HANDLE h, DWORD ms, BOOL a) { (void)a; return WaitForSingleObject(h, ms); }
EXPORT DWORD WaitForMultipleObjects(DWORD n, const HANDLE* hs, BOOL all, DWORD ms) {
    uint64_t start = (uint64_t)q0(PX_UPTIME_MS);
    for (;;) {
        DWORD got = 0;
        for (DWORD i = 0; i < n; i++) {
            kobj_t* o = obj(hs[i]);
            if (!o) { SetLastError(ERROR_INVALID_HANDLE); return WAIT_FAILED; }
            if (all) { if (o->kind == K_THREAD ? __atomic_load_n(&o->word, __ATOMIC_ACQUIRE) : 0) got++; }
            else if (take(o)) return WAIT_OBJECT_0 + i;
        }
        if (all && got == n) return WAIT_OBJECT_0;
        if (all && got < n) {                            // (waiting for all: threads, the common case)
            int ready = 1;
            for (DWORD i = 0; i < n; i++) { kobj_t* o = obj(hs[i]); if (o->kind != K_THREAD) { ready = 0; break; } }
            if (!ready) { for (DWORD i = 0; i < n; i++) WaitForSingleObject(hs[i], ms); return WAIT_OBJECT_0; }
        }
        if (!ms) return WAIT_TIMEOUT;
        if (ms != INFINITE && (uint64_t)q0(PX_UPTIME_MS) - start >= ms) return WAIT_TIMEOUT;
        q1(PX_SLEEP, 1);
    }
}
EXPORT DWORD WaitForMultipleObjectsEx(DWORD n, const HANDLE* hs, BOOL all, DWORD ms, BOOL a) { (void)a; return WaitForMultipleObjects(n, hs, all, ms); }

// CRITICAL_SECTION (40 bytes): LockCount is the lock word, OwningThread the owner
typedef struct { void* DebugInfo; volatile int32_t LockCount; int32_t RecursionCount; HANDLE OwningThread; HANDLE LockSemaphore; ULONG_PTR SpinCount; } CS;
EXPORT void InitializeCriticalSection(CS* c) { pxw_memset(c, 0, sizeof *c); }
EXPORT BOOL InitializeCriticalSectionAndSpinCount(CS* c, DWORD n) { InitializeCriticalSection(c); c->SpinCount = n; return TRUE; }
EXPORT BOOL InitializeCriticalSectionEx(CS* c, DWORD n, DWORD f) { (void)f; return InitializeCriticalSectionAndSpinCount(c, n); }
EXPORT void DeleteCriticalSection(CS* c) { (void)c; }
EXPORT BOOL TryEnterCriticalSection(CS* c) {
    uintptr_t me = GetCurrentThreadId();
    if ((uintptr_t)c->OwningThread == me) { c->RecursionCount++; return TRUE; }
    int32_t z = 0;
    if (!__atomic_compare_exchange_n(&c->LockCount, &z, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return FALSE;
    c->OwningThread = (HANDLE)me;
    c->RecursionCount = 1;
    return TRUE;
}
EXPORT void EnterCriticalSection(CS* c) {
    uintptr_t me = GetCurrentThreadId();
    if ((uintptr_t)c->OwningThread == me) { c->RecursionCount++; return; }
    // 0 free, 1 held, 2 held and someone may sleep on it (Drepper's mutex)
    int32_t z = 0;
    if (!__atomic_compare_exchange_n(&c->LockCount, &z, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        int got = 0;
        for (int spin = 0; spin < 200 && !got; spin++) {
            __builtin_ia32_pause();
            z = 0;
            if (__atomic_load_n(&c->LockCount, __ATOMIC_RELAXED) == 0)
                got = __atomic_compare_exchange_n(&c->LockCount, &z, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
        }
        // Once it has slept, it takes the lock as 2: others may still be asleep
        if (!got) while (__atomic_exchange_n(&c->LockCount, 2, __ATOMIC_ACQUIRE) != 0) fx_wait(&c->LockCount, 2, INFINITE);
    }
    c->OwningThread = (HANDLE)me;
    c->RecursionCount = 1;
}
EXPORT void LeaveCriticalSection(CS* c) {
    if (--c->RecursionCount) return;
    c->OwningThread = 0;
    if (__atomic_exchange_n(&c->LockCount, 0, __ATOMIC_RELEASE) == 2) fx_wake(&c->LockCount, 1);
}

// SRW locks: the pointer-sized lock as two words, the state (-1 a writer, n > 0
// readers) and how many sleep on it (release wakes only when someone does)
typedef struct { void* p; } SRWLOCK;
static volatile int32_t* srw(SRWLOCK* l) { return (volatile int32_t*)&l->p; }
static volatile int32_t* srw_wait(SRWLOCK* l) { return (volatile int32_t*)&l->p + 1; }
EXPORT void InitializeSRWLock(SRWLOCK* l) { l->p = 0; }
EXPORT BOOL TryAcquireSRWLockExclusive(SRWLOCK* l) { int32_t z = 0; return __atomic_compare_exchange_n(srw(l), &z, -1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED); }
EXPORT void AcquireSRWLockExclusive(SRWLOCK* l) {
    volatile int32_t* w = srw(l);
    for (int spin = 0; spin < 200; spin++) {
        if (!__atomic_load_n(w, __ATOMIC_RELAXED) && TryAcquireSRWLockExclusive(l)) return;
        __builtin_ia32_pause();
    }
    __atomic_add_fetch(srw_wait(l), 1, __ATOMIC_ACQ_REL);
    for (;;) {
        int32_t z = 0;
        if (__atomic_compare_exchange_n(w, &z, -1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) break;
        fx_wait(w, z, INFINITE);
    }
    __atomic_sub_fetch(srw_wait(l), 1, __ATOMIC_ACQ_REL);
}
EXPORT void ReleaseSRWLockExclusive(SRWLOCK* l) {
    __atomic_store_n(srw(l), 0, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(srw_wait(l), __ATOMIC_SEQ_CST)) fx_wake(srw(l), 0x7FFFFFFF);
}
EXPORT BOOL TryAcquireSRWLockShared(SRWLOCK* l) {
    int32_t c = __atomic_load_n(srw(l), __ATOMIC_RELAXED);
    while (c >= 0)
        if (__atomic_compare_exchange_n(srw(l), &c, c + 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return TRUE;
    return FALSE;
}
EXPORT void AcquireSRWLockShared(SRWLOCK* l) {
    for (int spin = 0; spin < 200; spin++) {
        if (TryAcquireSRWLockShared(l)) return;
        __builtin_ia32_pause();
    }
    __atomic_add_fetch(srw_wait(l), 1, __ATOMIC_ACQ_REL);
    for (;;) {
        if (TryAcquireSRWLockShared(l)) break;
        int32_t c = __atomic_load_n(srw(l), __ATOMIC_RELAXED);
        if (c < 0) fx_wait(srw(l), c, INFINITE);
    }
    __atomic_sub_fetch(srw_wait(l), 1, __ATOMIC_ACQ_REL);
}
EXPORT void ReleaseSRWLockShared(SRWLOCK* l) {
    if (__atomic_sub_fetch(srw(l), 1, __ATOMIC_SEQ_CST) == 0 && __atomic_load_n(srw_wait(l), __ATOMIC_SEQ_CST))
        fx_wake(srw(l), 0x7FFFFFFF);
}

// Condition variables: a sequence number to sleep on
typedef struct { void* p; } CONDVAR;
EXPORT void InitializeConditionVariable(CONDVAR* c) { c->p = 0; }
EXPORT BOOL SleepConditionVariableCS(CONDVAR* c, CS* cs, DWORD ms) {
    volatile int32_t* w = (volatile int32_t*)&c->p;
    int32_t seq = __atomic_load_n(w, __ATOMIC_ACQUIRE);
    LeaveCriticalSection(cs);
    int ok = fx_wait(w, seq, ms);
    EnterCriticalSection(cs);
    if (!ok) { SetLastError(1460); return FALSE; }           // ERROR_TIMEOUT
    return TRUE;
}
EXPORT BOOL SleepConditionVariableSRW(CONDVAR* c, SRWLOCK* l, DWORD ms, DWORD flags) {
    volatile int32_t* w = (volatile int32_t*)&c->p;
    int32_t seq = __atomic_load_n(w, __ATOMIC_ACQUIRE);
    if (flags & 1) ReleaseSRWLockShared(l); else ReleaseSRWLockExclusive(l);
    int ok = fx_wait(w, seq, ms);
    if (flags & 1) AcquireSRWLockShared(l); else AcquireSRWLockExclusive(l);
    if (!ok) { SetLastError(1460); return FALSE; }
    return TRUE;
}
EXPORT void WakeConditionVariable(CONDVAR* c) { __atomic_add_fetch((volatile int32_t*)&c->p, 1, __ATOMIC_RELEASE); fx_wake((volatile int32_t*)&c->p, 1); }
EXPORT void WakeAllConditionVariable(CONDVAR* c) { __atomic_add_fetch((volatile int32_t*)&c->p, 1, __ATOMIC_RELEASE); fx_wake((volatile int32_t*)&c->p, 0x7FFFFFFF); }

typedef BOOL (*once_fn_t)(void* once, void* param, void** ctx);
EXPORT BOOL InitOnceExecuteOnce(void** once, once_fn_t fn, void* param, void** ctx) {
    volatile int32_t* w = (volatile int32_t*)once;
    for (;;) {
        int32_t v = __atomic_load_n(w, __ATOMIC_ACQUIRE);
        if (v == 2) return TRUE;
        int32_t z = 0;
        if (v == 0 && __atomic_compare_exchange_n(w, &z, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            BOOL ok = fn(once, param, ctx);
            __atomic_store_n(w, ok ? 2 : 0, __ATOMIC_RELEASE);
            fx_wake(w, 0x7FFFFFFF);
            return ok;
        }
        fx_wait(w, 1, 10);
    }
}

// TLS slots (64 in the TEB) and fiber-local storage (the same, no callbacks)
static volatile uint64_t tls_used;
EXPORT DWORD TlsAlloc(void) {
    for (int i = 0; i < 64; i++) {
        uint64_t bit = 1ULL << i, old = __atomic_fetch_or(&tls_used, bit, __ATOMIC_ACQ_REL);
        if (!(old & bit)) return (DWORD)i;
    }
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return 0xFFFFFFFFu;
}
EXPORT BOOL TlsFree(DWORD i) { if (i >= 64) return fail(ERROR_INVALID_PARAMETER); __atomic_fetch_and(&tls_used, ~(1ULL << i), __ATOMIC_ACQ_REL); return TRUE; }
EXPORT LPVOID TlsGetValue(DWORD i) {
    if (i >= 64) { SetLastError(ERROR_INVALID_PARAMETER); return NULL; }
    SetLastError(0);
    return ((void**)(pxw_teb() + TEB_TLS_SLOTS))[i];
}
EXPORT BOOL TlsSetValue(DWORD i, LPVOID v) {
    if (i >= 64) return fail(ERROR_INVALID_PARAMETER);
    ((void**)(pxw_teb() + TEB_TLS_SLOTS))[i] = v;
    return TRUE;
}
EXPORT DWORD FlsAlloc(void* cb) { (void)cb; return TlsAlloc(); }
EXPORT BOOL FlsFree(DWORD i) { return TlsFree(i); }
EXPORT LPVOID FlsGetValue(DWORD i) { return TlsGetValue(i); }
EXPORT BOOL FlsSetValue(DWORD i, LPVOID v) { return TlsSetValue(i, v); }

// --- Time ---------------------------------------------------------------------------

typedef struct { DWORD lo, hi; } FILETIME;
typedef struct { WORD wYear, wMonth, wDayOfWeek, wDay, wHour, wMinute, wSecond, wMilliseconds; } SYSTEMTIME;
#define EPOCH_1601 116444736000000000ULL

EXPORT DWORD GetTickCount(void) { return (DWORD)q0(PX_UPTIME_MS); }
EXPORT ULONGLONG GetTickCount64(void) { return (ULONGLONG)q0(PX_UPTIME_MS); }
EXPORT BOOL QueryPerformanceFrequency(LONGLONG* f) { *f = 10000000; return TRUE; }
EXPORT BOOL QueryPerformanceCounter(LONGLONG* c) { *c = q1(PX_CLOCK, 1) / 100; return TRUE; }
EXPORT void GetSystemTimeAsFileTime(FILETIME* ft) {
    uint64_t t = (uint64_t)q1(PX_CLOCK, 0) / 100 + EPOCH_1601;
    ft->lo = (DWORD)t; ft->hi = (DWORD)(t >> 32);
}
EXPORT void GetSystemTimePreciseAsFileTime(FILETIME* ft) { GetSystemTimeAsFileTime(ft); }
EXPORT BOOL FileTimeToSystemTime(const FILETIME* ft, SYSTEMTIME* st) {
    uint64_t t = ((uint64_t)ft->hi << 32) | ft->lo;
    uint64_t ms = t / 10000;
    st->wMilliseconds = (WORD)(ms % 1000);
    uint64_t s = ms / 1000;
    st->wSecond = (WORD)(s % 60); s /= 60;
    st->wMinute = (WORD)(s % 60); s /= 60;
    st->wHour = (WORD)(s % 24);
    int64_t days = (int64_t)(s / 24);                  // since 1601-01-01 (a Monday)
    st->wDayOfWeek = (WORD)((days + 1) % 7);
    // Civil from days (Howard Hinnant's algorithm), shifted to 1601
    int64_t z = days - 134774 + 719468;                 // days since 0000-03-01
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    uint64_t doe = (uint64_t)(z - era * 146097);
    uint64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = (int64_t)yoe + era * 400;
    uint64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    uint64_t mp = (5 * doy + 2) / 153;
    st->wDay = (WORD)(doy - (153 * mp + 2) / 5 + 1);
    st->wMonth = (WORD)(mp < 10 ? mp + 3 : mp - 9);
    st->wYear = (WORD)(y + (st->wMonth <= 2));
    return TRUE;
}
EXPORT BOOL SystemTimeToFileTime(const SYSTEMTIME* st, FILETIME* ft) {
    int64_t y = st->wYear, m = st->wMonth, d = st->wDay;
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    uint64_t yoe = (uint64_t)(y - era * 400);
    uint64_t doy = (153 * (uint64_t)(m > 2 ? m - 3 : m + 9) + 2) / 5 + (uint64_t)d - 1;
    uint64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = era * 146097 + (int64_t)doe - 719468 + 134774;
    uint64_t t = ((((uint64_t)days * 24 + st->wHour) * 60 + st->wMinute) * 60 + st->wSecond) * 10000000ULL + st->wMilliseconds * 10000ULL;
    ft->lo = (DWORD)t; ft->hi = (DWORD)(t >> 32);
    return TRUE;
}
EXPORT void GetSystemTime(SYSTEMTIME* st) { FILETIME ft; GetSystemTimeAsFileTime(&ft); FileTimeToSystemTime(&ft, st); }
EXPORT void GetLocalTime(SYSTEMTIME* st) { GetSystemTime(st); }         // (the machine keeps UTC)
EXPORT BOOL FileTimeToLocalFileTime(const FILETIME* a, FILETIME* b) { *b = *a; return TRUE; }
EXPORT BOOL LocalFileTimeToFileTime(const FILETIME* a, FILETIME* b) { *b = *a; return TRUE; }
typedef struct { LONG Bias; WCHAR StandardName[32]; SYSTEMTIME StandardDate; LONG StandardBias; WCHAR DaylightName[32]; SYSTEMTIME DaylightDate; LONG DaylightBias; } TZI;
EXPORT DWORD GetTimeZoneInformation(TZI* z) {
    pxw_memset(z, 0, sizeof *z);
    const char* n = "Coordinated Universal Time";
    for (int i = 0; n[i]; i++) z->StandardName[i] = z->DaylightName[i] = (WCHAR)n[i];
    return 0;                                            // TIME_ZONE_ID_UNKNOWN
}

// --- System ------------------------------------------------------------------------

typedef struct {
    WORD wProcessorArchitecture, wReserved; DWORD dwPageSize; void* lpMinimumApplicationAddress; void* lpMaximumApplicationAddress;
    DWORD_PTR dwActiveProcessorMask; DWORD dwNumberOfProcessors, dwProcessorType, dwAllocationGranularity; WORD wProcessorLevel, wProcessorRevision;
} SYSINFO;
EXPORT void GetSystemInfo(SYSINFO* s) {
    pxw_memset(s, 0, sizeof *s);
    s->wProcessorArchitecture = 9;                          // AMD64
    s->dwPageSize = 4096;
    s->lpMinimumApplicationAddress = (void*)0x10000;
    s->lpMaximumApplicationAddress = (void*)0x7FFFFFFEFFFFULL;
    int64_t n = q0(PX_NCPU);
    if (n < 1) n = 1;
    s->dwNumberOfProcessors = (DWORD)n;
    s->dwActiveProcessorMask = n >= 64 ? ~0ULL : (1ULL << n) - 1;
    s->dwProcessorType = 8664;
    s->dwAllocationGranularity = 65536;
    s->wProcessorLevel = 6;
}
EXPORT void GetNativeSystemInfo(SYSINFO* s) { GetSystemInfo(s); }
EXPORT BOOL IsProcessorFeaturePresent(DWORD f) { return f == 6 || f == 7 || f == 10 || f == 13 || f == 3; }   // SSE, SSE2, SSE3, cmpxchg
EXPORT DWORD GetVersion(void) { return (19045u << 16) | (0u << 8) | 10u; }
typedef struct { DWORD size, major, minor, build, platform; char csd[128]; } OSVA;
EXPORT BOOL GetVersionExA(OSVA* v) { v->major = 10; v->minor = 0; v->build = 19045; v->platform = 2; v->csd[0] = 0; return TRUE; }
EXPORT BOOL GetVersionExW(OSVA* v) { v->major = 10; v->minor = 0; v->build = 19045; v->platform = 2; ((WCHAR*)v->csd)[0] = 0; return TRUE; }
EXPORT UINT GetSystemDirectoryA(LPSTR b, UINT n) { const char* s = "C:\\WINDOWS\\SYSTEM32"; UINT k = (UINT)pxw_strlen(s); if (n <= k) return k + 1; pxw_memcpy(b, s, k + 1); return k; }
EXPORT UINT GetWindowsDirectoryA(LPSTR b, UINT n) { const char* s = "C:\\WINDOWS"; UINT k = (UINT)pxw_strlen(s); if (n <= k) return k + 1; pxw_memcpy(b, s, k + 1); return k; }
EXPORT DWORD GetTempPathA(DWORD n, LPSTR b) { const char* s = "C:\\TMP\\"; DWORD k = (DWORD)pxw_strlen(s); if (n <= k) return k + 1; pxw_memcpy(b, s, k + 1); return k; }
EXPORT BOOL GetComputerNameA(LPSTR b, DWORD* n) { const char* s = "PROXIMA"; DWORD k = (DWORD)pxw_strlen(s); if (*n <= k) { *n = k + 1; return fail(ERROR_INSUFFICIENT_BUFFER); } pxw_memcpy(b, s, k + 1); *n = k; return TRUE; }
EXPORT UINT GetUserDefaultLCID(void) { return 0x409; }
EXPORT UINT GetThreadLocale(void) { return 0x409; }
EXPORT UINT GetUserDefaultLangID(void) { return 0x409; }
EXPORT BOOL Beep(DWORD f, DWORD d) { (void)f; (void)d; return TRUE; }

// --- Finding files ---------------------------------------------------------------------

typedef struct {
    DWORD attr; FILETIME c, a, w; DWORD size_hi, size_lo, r0, r1; char name[260]; char alt[14];
} FINDA;

static int wild(const char* pat, const char* s) {
    if (!*pat) return !*s;
    if (*pat == '*') { for (;; s++) { if (wild(pat + 1, s)) return 1; if (!*s) return 0; } }
    if (!*s) return 0;
    if (*pat != '?' && pxw_up(*pat) != pxw_up(*s)) return 0;
    return wild(pat + 1, s + 1);
}

static int find_next(kobj_t* o, FINDA* f) {
    // SYS_READDIR gives as many records as fit: they are used one by one
    if (!o->dbuf && !(o->dbuf = (uint8_t*)PxHeapAlloc(4096, 0))) return 0;
    for (;;) {
        if (o->dpos >= o->dlen) {
            int64_t n = q3(PX_READDIR, o->dirfd, (int64_t)o->dbuf, 4096);
            if (n <= 0) return 0;
            o->dlen = (int32_t)n;
            o->dpos = 0;
        }
        px_dirent_t* d = (px_dirent_t*)(o->dbuf + o->dpos);
        if (!d->reclen || o->dpos + d->reclen > o->dlen) { o->dpos = o->dlen; continue; }
        o->dpos += d->reclen;
        if (!wild(o->pattern, d->name)) continue;
        pxw_memset(f, 0, sizeof *f);
        f->attr = d->type == 3 ? 0x10 : 0x80;
        size_t l = d->namelen;
        pxw_memcpy(f->name, d->name, l);
        f->name[l] = 0;
        if (d->type != 3 && o->path[0]) {
            // its size, from the folder's path and its name
            char full[264 + 260];
            size_t k = pxw_strlen(o->path);
            pxw_memcpy(full, o->path, k);
            if (k && full[k - 1] != '/') full[k++] = '/';
            pxw_memcpy(full + k, f->name, l + 1);
            px_stat_t st;
            if (q2(PX_STAT, (int64_t)full, (int64_t)&st) >= 0) { f->size_hi = (DWORD)(st.size >> 32); f->size_lo = (DWORD)st.size; }
        }
        FILETIME t; GetSystemTimeAsFileTime(&t);
        f->c = f->a = f->w = t;
        return 1;
    }
}

EXPORT HANDLE FindFirstFileA(LPCSTR spec, FINDA* f) {
    char p[260];
    if (!px_path(spec, p, sizeof p)) { SetLastError(ERROR_PATH_NOT_FOUND); return INVALID_HANDLE_VALUE; }
    char* slash = NULL;
    for (char* q = p; *q; q++) if (*q == '/') slash = q;
    kobj_t* o = new_obj(K_FIND);
    if (!o) return INVALID_HANDLE_VALUE;
    const char* pat = slash ? slash + 1 : p;
    size_t l = pxw_strlen(pat);
    if (l > 63) l = 63;
    pxw_memcpy(o->pattern, pat, l);
    o->pattern[l] = 0;
    if (slash) { if (slash == p) slash[1] = 0; else *slash = 0; }
    o->dirfd = q1(PX_OPEN, (int64_t)(slash ? p : "."));
    if (slash) { size_t k = pxw_strlen(p); if (k < sizeof o->path) pxw_memcpy(o->path, p, k + 1); }
    if (o->dirfd < 0 || !find_next(o, f)) {
        if (o->dbuf) PxHeapFree(o->dbuf);
        if (o->dirfd >= 0) q1(PX_CLOSE, o->dirfd);
        PxHeapFree(o);
        SetLastError(ERROR_FILE_NOT_FOUND);
        return INVALID_HANDLE_VALUE;
    }
    return o;
}
EXPORT BOOL FindNextFileA(HANDLE h, FINDA* f) {
    kobj_t* o = obj(h);
    if (!o || o->kind != K_FIND) return fail(ERROR_INVALID_HANDLE);
    return find_next(o, f) ? TRUE : fail(ERROR_NO_MORE_FILES);
}
EXPORT BOOL FindClose(HANDLE h) { return CloseHandle(h); }

// --- Start -----------------------------------------------------------------------------

EXPORT BOOL DllMain(void* inst, DWORD reason, void* reserved) {
    (void)inst; (void)reserved;
    if (reason == 1) {
        for (int i = 0; i < 3; i++) { std_obj[i].magic = KMAGIC; std_obj[i].kind = K_CONSOLE; std_obj[i].fd = -1; std_obj[i].dirfd = -1; }
        std_obj[1].write = std_obj[2].write = 1;
        // stage 72: started by another program with pipes for the standard handles
        int64_t h0 = q1(PXH_START, 0);
        pxh_info_t hi;
        if (h0 >= 0 && q2(PXH_INFO, h0, (int64_t)&hi) >= 0 && hi.kind == PXH_KO_CHAN) {
            uint8_t msg[8];
            int32_t hs[3];
            pxh_msg_t m = { (uint64_t)msg, sizeof msg, 3, (uint64_t)hs };
            if (q4(PXH_RECV, h0, (int64_t)&m, 1, 0) == 8 && !pxw_memcmp(msg, "PXSTD1", 6)) {
                uint32_t k = 0;
                for (int i = 0; i < 3 && k < m.nh; i++) {
                    if (!(msg[6] & (1 << i))) continue;
                    kobj_t* p = new_obj(K_PIPE);
                    if (!p) break;
                    p->fd = hs[k++];
                    p->write = i > 0;
                    std_h[i] = p;
                }
            }
            q1(PXH_CLOSE, h0);
        }
        const pxwin_boot_t* b = pxw_boot();
        size_t n = pxw_strlen(b->cmdline);
        if (n > sizeof cmd_a - 1) n = sizeof cmd_a - 1;
        pxw_memcpy(cmd_a, b->cmdline, n);
        cmd_a[n] = 0;
        MultiByteToWideChar(65001, 0, cmd_a, -1, cmd_w, sizeof cmd_w / 2);
        // The variables Windows programs look for (PATH: where programs are, the root)
        static const char* const defaults[][2] = {
            { "OS", "Windows_NT" }, { "PATH", "C:\\" }, { "PATHEXT", ".EXE" }, { "SystemRoot", "C:\\WINDOWS" },
            { "windir", "C:\\WINDOWS" }, { "SystemDrive", "C:" }, { "ComSpec", "C:\\WINDOWS\\SYSTEM32\\cmd.exe" },
            { "TEMP", "C:\\TMP" }, { "TMP", "C:\\TMP" }, { "USERPROFILE", "C:\\HOME" }, { "HOMEDRIVE", "C:" },
            { "HOMEPATH", "\\HOME" }, { "USERNAME", "user" }, { "COMPUTERNAME", "PROXIMA" },
            { "PROCESSOR_ARCHITECTURE", "AMD64" },
        };
        for (size_t i = 0; i < sizeof defaults / sizeof *defaults; i++) SetEnvironmentVariableA(defaults[i][0], defaults[i][1]);
        char np[8];
        int64_t ncpu = q0(PX_NCPU);
        if (ncpu < 1) ncpu = 1;
        int k = 0;
        if (ncpu >= 10) np[k++] = (char)('0' + ncpu / 10 % 10);
        np[k++] = (char)('0' + ncpu % 10);
        np[k] = 0;
        SetEnvironmentVariableA("NUMBER_OF_PROCESSORS", np);
        // stage 67: the user's folders, under the folder the program starts in (its
        // home; /APPS/UNSIGNED for a program without a signature)
        char home[300];
        DWORD hl = GetCurrentDirectoryA(240, home);
        if (hl && hl < 240) {
            if (home[hl - 1] == '\\') home[--hl] = 0;
            SetEnvironmentVariableA("USERPROFILE", home);
            SetEnvironmentVariableA("HOMEPATH", home + 2);
            pxw_memcpy(home + hl, "\\AppData\\Roaming", 17);
            SetEnvironmentVariableA("APPDATA", home);
            pxw_memcpy(home + hl, "\\AppData\\Local", 15);
            SetEnvironmentVariableA("LOCALAPPDATA", home);
        }
    }
    return TRUE;
}

// Messages for error codes (FORMAT_MESSAGE_FROM_SYSTEM): a short English line
static const struct { DWORD code; const char* text; } win_msgs[] = {
    { 0, "The operation completed successfully." }, { 2, "The system cannot find the file specified." },
    { 3, "The system cannot find the path specified." }, { 5, "Access is denied." },
    { 6, "The handle is invalid." }, { 8, "Not enough memory resources are available to process this command." },
    { 18, "There are no more files." }, { 32, "The process cannot access the file because it is being used by another process." },
    { 80, "The file exists." }, { 87, "The parameter is incorrect." }, { 122, "The data area passed to a system call is too small." },
    { 126, "The specified module could not be found." }, { 127, "The specified procedure could not be found." },
    { 183, "Cannot create a file when that file already exists." }, { 1460, "This operation returned because the timeout period expired." },
};
EXPORT DWORD FormatMessageA(DWORD flags, LPCVOID src, DWORD id, DWORD lang, LPSTR buf, DWORD n, va_list* args) {
    (void)lang; (void)args;
    char tmp[160];
    const char* t = NULL;
    if (flags & 0x2000) {                    // FORMAT_MESSAGE_FROM_HMODULE: we keep no message tables
        SetLastError(1813); return 0;        // ERROR_RESOURCE_TYPE_NOT_FOUND
    }
    if (flags & 0x400) t = (const char*)src; // FORMAT_MESSAGE_FROM_STRING (inserts are not filled in)
    else {
        for (size_t i = 0; i < sizeof win_msgs / sizeof *win_msgs; i++) if (win_msgs[i].code == id) t = win_msgs[i].text;
        if (!t) {
            // "Error 1234."
            char d[12]; int k = 0; DWORD v = id;
            do { d[k++] = (char)('0' + v % 10); v /= 10; } while (v);
            int o = 0; const char* e = "Error ";
            while (*e) tmp[o++] = *e++;
            while (k) tmp[o++] = d[--k];
            tmp[o++] = '.'; tmp[o] = 0;
            t = tmp;
        }
    }
    size_t l = pxw_strlen(t);
    char* out;
    if (flags & 0x100) {                     // FORMAT_MESSAGE_ALLOCATE_BUFFER
        out = (char*)LocalAlloc(0, l + 3);
        if (!out) { SetLastError(8); return 0; }
        *(char**)buf = out;
    } else {
        if (l + 3 > n) { SetLastError(122); return 0; }
        out = buf;
    }
    pxw_memcpy(out, t, l);
    if (!(flags & 0x400)) { out[l++] = '\r'; out[l++] = '\n'; }
    out[l] = 0;
    return (DWORD)l;
}
EXPORT DWORD FormatMessageW(DWORD flags, LPCVOID src, DWORD id, DWORD lang, LPWSTR buf, DWORD n, va_list* args) {
    char tmp[256];
    char* a = tmp;
    DWORD l = FormatMessageA(flags & ~0x100u & ~0x400u, (flags & 0x400) ? NULL : src, id, lang, a, sizeof tmp, args);
    if (!l) return 0;
    WCHAR* out;
    if (flags & 0x100) {
        out = (WCHAR*)LocalAlloc(0, (l + 1) * 2);
        if (!out) { SetLastError(8); return 0; }
        *(WCHAR**)buf = out;
    } else {
        if (l + 1 > n) { SetLastError(122); return 0; }
        out = buf;
    }
    for (DWORD i = 0; i <= l; i++) out[i] = (uint8_t)a[i];
    return l;
}

// --- More of Win32 (stage 66, for real programs: jq, ripgrep) -------------------------
typedef intptr_t LPARAM_UNUSED_T;
typedef unsigned long ULONG;
typedef uint64_t ULONG64;
typedef unsigned short USHORT_T;

static int w2a(const WCHAR* w, char* out, size_t cap) { return w && utf8_from_w(w, out, cap); }
static DWORD a2w_out(const char* s, WCHAR* out, DWORD n) {
    // UTF-8 to UTF-16 into out (n chars): the length, or the size needed (with the NUL)
    WCHAR tmp[520];
    int k = MultiByteToWideChar(65001, 0, s, -1, tmp, 520);
    if (k <= 0) return 0;
    if (!out || n < (DWORD)k) return (DWORD)k;
    pxw_memcpy(out, tmp, (size_t)k * 2);
    return (DWORD)k - 1;
}
EXPORT int lstrlenA(LPCSTR s) { return s ? (int)pxw_strlen(s) : 0; }
EXPORT int lstrlenW(LPCWSTR s) { return s ? (int)pxw_wcslen(s) : 0; }
EXPORT LPSTR lstrcpyA(LPSTR d, LPCSTR s) { pxw_memcpy(d, s, pxw_strlen(s) + 1); return d; }
EXPORT LPWSTR lstrcpyW(LPWSTR d, LPCWSTR s) { pxw_memcpy(d, s, (pxw_wcslen(s) + 1) * 2); return d; }
EXPORT LPSTR lstrcatA(LPSTR d, LPCSTR s) { lstrcpyA(d + pxw_strlen(d), s); return d; }
EXPORT LPWSTR lstrcatW(LPWSTR d, LPCWSTR s) { lstrcpyW(d + pxw_wcslen(d), s); return d; }
EXPORT int lstrcmpA(LPCSTR a, LPCSTR b) { while (*a && *a == *b) a++, b++; return *a < *b ? -1 : *a > *b; }
EXPORT int lstrcmpiA(LPCSTR a, LPCSTR b) {
    for (;; a++, b++) { int x = pxw_up((uint8_t)*a), y = pxw_up((uint8_t)*b); if (x != y || !x) return x < y ? -1 : x > y; }
}
EXPORT int lstrcmpW(LPCWSTR a, LPCWSTR b) { while (*a && *a == *b) a++, b++; return *a < *b ? -1 : *a > *b; }
EXPORT int lstrcmpiW(LPCWSTR a, LPCWSTR b) {
    for (;; a++, b++) { int x = *a < 128 ? pxw_up(*a) : *a, y = *b < 128 ? pxw_up(*b) : *b; if (x != y || !x) return x < y ? -1 : x > y; }
}

// Strings compared and mapped (the invariant, "C"-like rules)
static int cmp_w(LPCWSTR a, int na, LPCWSTR b, int nb, int icase) {
    if (na < 0) na = (int)pxw_wcslen(a);
    if (nb < 0) nb = (int)pxw_wcslen(b);
    for (int i = 0; i < na && i < nb; i++) {
        WCHAR x = a[i], y = b[i];
        if (icase) { if (x < 128) x = (WCHAR)pxw_up(x); if (y < 128) y = (WCHAR)pxw_up(y); }
        if (x != y) return x < y ? 1 : 3;
    }
    return na < nb ? 1 : na > nb ? 3 : 2;              // CSTR_LESS_THAN, CSTR_EQUAL, CSTR_GREATER_THAN
}
EXPORT int CompareStringOrdinal(LPCWSTR a, int na, LPCWSTR b, int nb, BOOL icase) { return cmp_w(a, na, b, nb, icase); }
EXPORT int CompareStringW(DWORD lcid, DWORD flags, LPCWSTR a, int na, LPCWSTR b, int nb) { (void)lcid; return cmp_w(a, na, b, nb, flags & 1); }
EXPORT int CompareStringEx(LPCWSTR loc, DWORD flags, LPCWSTR a, int na, LPCWSTR b, int nb, void* v, void* r, LPARAM_UNUSED_T p) {
    (void)loc; (void)v; (void)r; (void)p;
    return cmp_w(a, na, b, nb, flags & 1);
}
EXPORT int CompareStringA(DWORD lcid, DWORD flags, LPCSTR a, int na, LPCSTR b, int nb) {
    (void)lcid;
    if (na < 0) na = (int)pxw_strlen(a);
    if (nb < 0) nb = (int)pxw_strlen(b);
    for (int i = 0; i < na && i < nb; i++) {
        int x = (uint8_t)a[i], y = (uint8_t)b[i];
        if (flags & 1) { x = pxw_up(x); y = pxw_up(y); }
        if (x != y) return x < y ? 1 : 3;
    }
    return na < nb ? 1 : na > nb ? 3 : 2;
}
EXPORT int LCMapStringW(DWORD lcid, DWORD flags, LPCWSTR src, int n, LPWSTR dst, int m) {
    (void)lcid;
    if (n < 0) n = (int)pxw_wcslen(src) + 1;
    if (!m) return n;
    if (m < n) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
    for (int i = 0; i < n; i++) {
        WCHAR c = src[i];
        if ((flags & 0x100) && c >= 'A' && c <= 'Z') c += 32;      // LCMAP_LOWERCASE
        if ((flags & 0x200) && c >= 'a' && c <= 'z') c -= 32;      // LCMAP_UPPERCASE
        dst[i] = c;
    }
    return n;
}
EXPORT int LCMapStringEx(LPCWSTR loc, DWORD flags, LPCWSTR src, int n, LPWSTR dst, int m, void* v, void* r, LPARAM_UNUSED_T p) {
    (void)loc; (void)v; (void)r; (void)p;
    return LCMapStringW(0, flags, src, n, dst, m);
}
EXPORT BOOL GetStringTypeW(DWORD type, LPCWSTR s, int n, WORD* out) {
    if (n < 0) n = (int)pxw_wcslen(s) + 1;
    for (int i = 0; i < n; i++) {
        WCHAR c = s[i];
        WORD f = 0;
        if (type == 1) {                                            // CT_CTYPE1
            if (c >= 'A' && c <= 'Z') f |= 0x1 | 0x100;
            if (c >= 'a' && c <= 'z') f |= 0x2 | 0x100;
            if (c >= '0' && c <= '9') f |= 0x4;
            if ((c >= 9 && c <= 13) || c == ' ') f |= 0x8;
            if (c == ' ' || c == '\t') f |= 0x40;
            if (c < 32 || c == 127) f |= 0x20;
            if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) f |= 0x80;
            if (c > 32 && c < 127 && !(f & 0x104)) f |= 0x10;
            if (c >= 0xC0) f |= 0x100;                              // letters beyond ASCII, roughly
            if (f) f |= 0x200;                                      // C1_DEFINED
        }
        out[i] = f;
    }
    return TRUE;
}
EXPORT BOOL GetStringTypeExW(DWORD lcid, DWORD type, LPCWSTR s, int n, WORD* out) { (void)lcid; return GetStringTypeW(type, s, n, out); }
EXPORT BOOL GetStringTypeA(DWORD lcid, DWORD type, LPCSTR s, int n, WORD* out) {
    (void)lcid;
    WCHAR w[1024];
    if (n < 0) n = (int)pxw_strlen(s) + 1;
    if (n > 1024) n = 1024;
    for (int i = 0; i < n; i++) w[i] = (uint8_t)s[i];
    return GetStringTypeW(type, w, n, out);
}
EXPORT BOOL AreFileApisANSI(void) { return TRUE; }
EXPORT void SetFileApisToANSI(void) {}
EXPORT void SetFileApisToOEM(void) {}

// Pointers kept "encoded": Proxima keeps them as they are
EXPORT void* EncodePointer(void* p) { return p; }
EXPORT void* DecodePointer(void* p) { return p; }
EXPORT void* EncodeSystemPointer(void* p) { return p; }
EXPORT void* DecodeSystemPointer(void* p) { return p; }

// Handles and processes
EXPORT BOOL GetHandleInformation(HANDLE h, DWORD* flags) { if (!obj(h)) return fail(ERROR_INVALID_HANDLE); if (flags) *flags = 0; return TRUE; }
EXPORT BOOL SetHandleInformation(HANDLE h, DWORD mask, DWORD flags) { (void)mask; (void)flags; return obj(h) ? TRUE : fail(ERROR_INVALID_HANDLE); }
EXPORT BOOL GetProcessAffinityMask(HANDLE h, ULONG_PTR* pm, ULONG_PTR* sm) {
    (void)h;
    int64_t n = q0(PX_NCPU);
    if (n < 1) n = 1;
    ULONG_PTR m = n >= 64 ? ~(ULONG_PTR)0 : (((ULONG_PTR)1 << n) - 1);
    if (pm) *pm = m;
    if (sm) *sm = m;
    return TRUE;
}
EXPORT BOOL SetProcessAffinityMask(HANDLE h, ULONG_PTR m) { (void)h; (void)m; return TRUE; }
EXPORT ULONG_PTR SetThreadAffinityMask(HANDLE h, ULONG_PTR m) { (void)h; (void)m; ULONG_PTR p; GetProcessAffinityMask(0, &p, 0); return p; }
EXPORT HANDLE OpenProcess(DWORD acc, BOOL inh, DWORD pid) {
    (void)acc; (void)inh;
    if (pid == GetCurrentProcessId()) return (HANDLE)(intptr_t)-1;
    SetLastError(ERROR_ACCESS_DENIED);
    return NULL;
}
EXPORT BOOL GetThreadContext(HANDLE h, void* ctx) { (void)h; (void)ctx; return fail(ERROR_NOT_SUPPORTED); }
EXPORT BOOL SetThreadContext(HANDLE h, const void* ctx) { (void)h; (void)ctx; return fail(ERROR_NOT_SUPPORTED); }
EXPORT DWORD SuspendThread(HANDLE h) { (void)h; SetLastError(ERROR_NOT_SUPPORTED); return 0xFFFFFFFFu; }
EXPORT BOOL SetThreadStackGuarantee(ULONG* size) { if (size) *size = 0; return TRUE; }
// --- Starting programs (stage 72) ------------------------------------------------------
// The kernel starts the program (SYS_H_SPAWN: a Windows .exe or a Proxima
// program) and hands back a handle to wait for it, read its exit code and
// stop it. The child's standard handles that are pipes travel in its first
// start handle, a channel holding one "PXSTD1" message with them; without it
// the child writes to the console as before.
static int has_ext(const char* p) {
    const char* dot = 0;
    for (; *p; p++) { if (*p == '.') dot = p; else if (*p == '/') dot = 0; }
    return dot != 0;
}
static int file_there(const char* p) { px_stat_t st; return q2(PX_STAT, (int64_t)p, (int64_t)&st) >= 0 && st.kind != 3; }
// name (Windows spelling) -> a Proxima path to an existing program: as given
// (beside the current folder), else in the program's own folder
static int find_program(const char* name, char* out, size_t cap) {
    char p[300], q[300];
    if (!px_path(name, p, sizeof p - 5)) return 0;
    if (!has_ext(p)) { size_t k = pxw_strlen(p); pxw_memcpy(p + k, ".exe", 5); }
    if (file_there(p)) { size_t k = pxw_strlen(p); if (k >= cap) return 0; pxw_memcpy(out, p, k + 1); return 1; }
    if (p[0] != '/') {
        const char* ep = pxw_boot()->exe_path;
        size_t k = pxw_strlen(ep);
        while (k && ep[k - 1] != '/') k--;
        size_t n = pxw_strlen(p);
        if (k + n + 1 > sizeof q) return 0;
        pxw_memcpy(q, ep, k);
        pxw_memcpy(q + k, p, n + 1);
        if (file_there(q)) { if (k + n >= cap) return 0; pxw_memcpy(out, q, k + n + 1); return 1; }
    }
    return 0;
}
static kobj_t* pipe_of(HANDLE h) { kobj_t* o = obj(h); return o && o->kind == K_PIPE ? o : NULL; }
static BOOL start_program(const char* app, const char* cmd, BOOL inherit, DWORD flags, const char* dir, const uint8_t* si, uint8_t* pi) {
    (void)flags;
    if (!cmd && !app) return fail(ERROR_INVALID_PARAMETER);
    // the program: app, else the command line's first word (quoted or not)
    char first[300];
    const char* rest = "";
    if (cmd) {
        const char* c = cmd;
        while (*c == ' ' || *c == '\t') c++;
        size_t k = 0;
        if (*c == '"') { c++; while (*c && *c != '"' && k < sizeof first - 1) first[k++] = *c++; if (*c == '"') c++; }
        else while (*c && *c != ' ' && *c != '\t' && k < sizeof first - 1) first[k++] = *c++;
        first[k] = 0;
        while (*c == ' ' || *c == '\t') c++;
        rest = c;
    }
    char path[300];
    if (!find_program(app ? app : first, path, sizeof path)) return fail(ERROR_FILE_NOT_FOUND);
    // the standard handles that are pipes
    HANDLE sh[3] = { std_h[0], std_h[1], std_h[2] };
    if (si && (*(const DWORD*)(si + 60) & 0x100)) {    // STARTF_USESTDHANDLES
        for (int i = 0; i < 3; i++) sh[i] = *(HANDLE const*)(si + 80 + 8 * i);
    } else if (!inherit) {
        sh[0] = sh[1] = sh[2] = 0;                       // (the console ones go anyway)
    }
    int32_t ends[2];
    if (q1(PXH_CHAN, (int64_t)ends) < 0) return fail(ERROR_NOT_ENOUGH_MEMORY);
    int32_t hs[3];
    uint8_t msg[8] = { 'P', 'X', 'S', 'T', 'D', '1', 0, 0 };
    uint32_t nh = 0;
    for (int i = 0; i < 3; i++) {
        kobj_t* p = pipe_of(sh[i]);
        if (!p) continue;
        int64_t d = q3(PXH_RESTRICT, p->fd, PXH_R_READ | PXH_R_WRITE | PXH_R_TRANSFER | PXH_R_DUP, 0);
        if (d < 0) continue;
        hs[nh++] = (int32_t)d;
        msg[6] |= (uint8_t)(1 << i);
    }
    pxh_msg_t m = { (uint64_t)msg, 8, nh, (uint64_t)hs };
    q4(PXH_SEND, ends[0], (int64_t)&m, 0, 0);          // waits in the channel for the child
    pxh_spawn_t o;
    pxw_memset(&o, 0, sizeof o);
    o.flags = PXH_SPAWN_ARGS;
    o.caps = 0xFFFFFFFFu;                              // (the kernel keeps only the parent's own)
    o.nh = 1;
    o.handles[0] = ends[1];
    o.rights[0] = PXH_R_READ | PXH_R_WRITE;
    o.args = (uint64_t)rest;
    // the folder it starts in: the one asked for, else ours
    char here[300], there[300];
    int moved = 0;
    if (dir && px_path(dir, there, sizeof there) && q2(PX_GETCWD, (int64_t)here, sizeof here) >= 0) moved = q1(PX_CHDIR, (int64_t)there) >= 0;
    int64_t ph = q2(PXH_SPAWN, (int64_t)path, (int64_t)&o);
    if (moved) q1(PX_CHDIR, (int64_t)here);
    q1(PXH_CLOSE, ends[1]);
    q1(PXH_CLOSE, ends[0]);                            // (the message stays queued for the child)
    if (ph < 0) return fail(ph == -13 ? ERROR_ACCESS_DENIED : ERROR_FILE_NOT_FOUND);
    kobj_t* po = new_obj(K_PROCESS);
    kobj_t* to = new_obj(K_PROCESS);
    int64_t th = q3(PXH_RESTRICT, ph, PXH_R_WAIT | PXH_R_KILL | PXH_R_DUP | PXH_R_TRANSFER, 0);
    if (!po || !to) { q1(PXH_KILL, ph); q1(PXH_CLOSE, ph); return fail(ERROR_NOT_ENOUGH_MEMORY); }
    static volatile int32_t next_id = 1000;
    DWORD id = (DWORD)__atomic_add_fetch(&next_id, 4, __ATOMIC_RELAXED);
    po->fd = ph; po->tid = id;
    to->fd = th; to->tid = id;
    if (pi) {
        *(HANDLE*)(pi + 0) = po;
        *(HANDLE*)(pi + 8) = to;                          // the "main thread": the same program
        *(DWORD*)(pi + 16) = id;
        *(DWORD*)(pi + 20) = id + 1;
    } else {
        CloseHandle(po);
        CloseHandle(to);
    }
    return TRUE;
}
EXPORT BOOL CreateProcessA(LPCSTR app, LPSTR cmd, void* pa, void* ta, BOOL inh, DWORD fl, void* env, LPCSTR dir, void* si, void* pi) {
    (void)pa; (void)ta; (void)env;
    return start_program(app, cmd, inh, fl, dir, (const uint8_t*)si, (uint8_t*)pi);
}
EXPORT BOOL CreateProcessW(LPCWSTR app, LPWSTR cmd, void* pa, void* ta, BOOL inh, DWORD fl, void* env, LPCWSTR dir, void* si, void* pi) {
    (void)pa; (void)ta; (void)env;
    char a[300], c[1024], d[300];
    if (app && !utf8_from_w(app, a, sizeof a)) return fail(ERROR_INVALID_PARAMETER);
    if (cmd && !utf8_from_w(cmd, c, sizeof c)) return fail(ERROR_INVALID_PARAMETER);
    if (dir && !utf8_from_w(dir, d, sizeof d)) return fail(ERROR_INVALID_PARAMETER);
    return start_program(app ? a : 0, cmd ? c : 0, inh, fl, dir ? d : 0, (const uint8_t*)si, (uint8_t*)pi);
}
EXPORT BOOL InitializeProcThreadAttributeList(void* l, DWORD n, DWORD f, SIZE_T* size) {
    (void)f;
    SIZE_T need = 64 + (SIZE_T)n * 32;
    if (!l || !size || *size < need) { if (size) *size = need; return fail(ERROR_INSUFFICIENT_BUFFER); }
    return TRUE;
}
EXPORT BOOL UpdateProcThreadAttribute(void* l, DWORD f, ULONG_PTR a, void* v, SIZE_T n, void* pv, SIZE_T* rs) {
    (void)l; (void)f; (void)a; (void)v; (void)n; (void)pv; (void)rs;
    return TRUE;
}
EXPORT void DeleteProcThreadAttributeList(void* l) { (void)l; }
EXPORT HANDLE CreateNamedPipeW(LPCWSTR n, DWORD om, DWORD pm, DWORD mi, DWORD ob, DWORD ib, DWORD to, void* sa) {
    (void)n; (void)om; (void)pm; (void)mi; (void)ob; (void)ib; (void)to; (void)sa;
    SetLastError(ERROR_NOT_SUPPORTED);
    return INVALID_HANDLE_VALUE;
}
EXPORT BOOL CreatePipe(HANDLE* r, HANDLE* w, void* sa, DWORD n) {
    (void)sa; (void)n;
    int32_t ends[2];
    if (!r || !w) return fail(ERROR_INVALID_PARAMETER);
    if (q1(PXH_CHAN, (int64_t)ends) < 0) return fail(ERROR_NOT_ENOUGH_MEMORY);
    kobj_t* a = new_obj(K_PIPE);
    kobj_t* b = new_obj(K_PIPE);
    if (!a || !b) { q1(PXH_CLOSE, ends[0]); q1(PXH_CLOSE, ends[1]); return fail(ERROR_NOT_ENOUGH_MEMORY); }
    a->fd = ends[0];
    b->fd = ends[1]; b->write = 1;
    *r = a;
    *w = b;
    return TRUE;
}
EXPORT BOOL ReadFileEx(HANDLE h, LPVOID b, DWORD n, void* o, void* cb) { (void)h; (void)b; (void)n; (void)o; (void)cb; return fail(ERROR_NOT_SUPPORTED); }
EXPORT BOOL WriteFileEx(HANDLE h, LPCVOID b, DWORD n, void* o, void* cb) { (void)h; (void)b; (void)n; (void)o; (void)cb; return fail(ERROR_NOT_SUPPORTED); }
EXPORT BOOL GetOverlappedResult(HANDLE h, void* o, DWORD* n, BOOL w) { (void)h; (void)o; (void)n; (void)w; return fail(ERROR_NOT_SUPPORTED); }
EXPORT BOOL CancelIo(HANDLE h) { (void)h; return TRUE; }

// Exceptions are not delivered to programs yet: handlers are taken and never called
EXPORT void* AddVectoredExceptionHandler(ULONG first, void* fn) { (void)first; return fn ? fn : (void*)1; }
EXPORT ULONG RemoveVectoredExceptionHandler(void* h) { (void)h; return 1; }
EXPORT void* AddVectoredContinueHandler(ULONG first, void* fn) { (void)first; return fn ? fn : (void*)1; }
EXPORT ULONG RemoveVectoredContinueHandler(void* h) { (void)h; return 1; }

// Waitable timers: Proxima has none yet, so callers take their fallback (Sleep)
EXPORT HANDLE CreateWaitableTimerExW(void* sa, LPCWSTR n, DWORD f, DWORD acc) { (void)sa; (void)n; (void)f; (void)acc; SetLastError(ERROR_NOT_SUPPORTED); return NULL; }
EXPORT HANDLE CreateWaitableTimerW(void* sa, BOOL m, LPCWSTR n) { (void)sa; (void)m; (void)n; SetLastError(ERROR_NOT_SUPPORTED); return NULL; }
EXPORT BOOL SetWaitableTimer(HANDLE h, const LONGLONG* due, LONG per, void* cb, void* arg, BOOL r) { (void)h; (void)due; (void)per; (void)cb; (void)arg; (void)r; return fail(ERROR_INVALID_HANDLE); }

// WaitOnAddress: a futex on the aligned word that holds the address
EXPORT BOOL WaitOnAddress(volatile void* addr, void* cmp, SIZE_T size, DWORD ms) {
    volatile int32_t* w = (volatile int32_t*)((uintptr_t)addr & ~(uintptr_t)3);
    int32_t cur = __atomic_load_n(w, __ATOMIC_ACQUIRE);
    int same;
    if (size == 8) same = *(volatile uint64_t*)addr == *(uint64_t*)cmp;
    else if (size == 4) same = *(volatile uint32_t*)addr == *(uint32_t*)cmp;
    else if (size == 2) same = *(volatile uint16_t*)addr == *(uint16_t*)cmp;
    else same = *(volatile uint8_t*)addr == *(uint8_t*)cmp;
    if (!same) return TRUE;
    if (!fx_wait(w, cur, ms)) return fail(1460);
    return TRUE;
}
EXPORT void WakeByAddressSingle(void* addr) { fx_wake((volatile int32_t*)((uintptr_t)addr & ~(uintptr_t)3), 0x7FFFFFFF); }
EXPORT void WakeByAddressAll(void* addr) { fx_wake((volatile int32_t*)((uintptr_t)addr & ~(uintptr_t)3), 0x7FFFFFFF); }

// Interlocked singly linked lists (one lock for all: they are rare)
typedef struct slist_entry { struct slist_entry* next; } SLIST_ENTRY;
typedef struct { SLIST_ENTRY* first; uint64_t depth; } SLIST_HEADER;
static volatile int32_t slist_lock;
static void sl_take(void) { while (__atomic_exchange_n(&slist_lock, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause(); }
static void sl_give(void) { __atomic_store_n(&slist_lock, 0, __ATOMIC_RELEASE); }
EXPORT void InitializeSListHead(SLIST_HEADER* h) { h->first = NULL; h->depth = 0; }
EXPORT SLIST_ENTRY* InterlockedPushEntrySList(SLIST_HEADER* h, SLIST_ENTRY* e) {
    sl_take(); SLIST_ENTRY* old = h->first; e->next = old; h->first = e; h->depth++; sl_give(); return old;
}
EXPORT SLIST_ENTRY* InterlockedPopEntrySList(SLIST_HEADER* h) {
    sl_take(); SLIST_ENTRY* e = h->first; if (e) { h->first = e->next; h->depth--; } sl_give(); return e;
}
EXPORT SLIST_ENTRY* InterlockedFlushSList(SLIST_HEADER* h) {
    sl_take(); SLIST_ENTRY* e = h->first; h->first = NULL; h->depth = 0; sl_give(); return e;
}
EXPORT WORD QueryDepthSList(SLIST_HEADER* h) { return (WORD)h->depth; }

// Folders and names, wide
EXPORT DWORD GetCurrentDirectoryW(DWORD n, LPWSTR buf) {
    char a[264];
    DWORD k = GetCurrentDirectoryA(sizeof a, a);
    if (!k || k >= sizeof a) return 0;
    return a2w_out(a, buf, n);
}
EXPORT BOOL SetCurrentDirectoryW(LPCWSTR p) { char a[520]; return w2a(p, a, sizeof a) ? SetCurrentDirectoryA(a) : fail(ERROR_PATH_NOT_FOUND); }
EXPORT UINT GetSystemDirectoryW(LPWSTR b, UINT n) { return a2w_out("C:\\WINDOWS\\SYSTEM32", b, n); }
EXPORT UINT GetWindowsDirectoryW(LPWSTR b, UINT n) { return a2w_out("C:\\WINDOWS", b, n); }
EXPORT UINT GetSystemWindowsDirectoryW(LPWSTR b, UINT n) { return a2w_out("C:\\WINDOWS", b, n); }
EXPORT DWORD GetTempPathW(DWORD n, LPWSTR b) { return a2w_out("C:\\TMP\\", b, n); }
EXPORT BOOL GetUserProfileDirectoryW(HANDLE t, LPWSTR b, DWORD* n) {
    (void)t;
    DWORD k = a2w_out("C:\\HOME", NULL, 0);
    if (!n) return fail(ERROR_INVALID_PARAMETER);
    if (!b || *n < k) { *n = k; return fail(ERROR_INSUFFICIENT_BUFFER); }
    a2w_out("C:\\HOME", b, *n);
    *n = k;
    return TRUE;
}
EXPORT BOOL GetComputerNameExW(int type, LPWSTR b, DWORD* n) {
    (void)type;
    DWORD k = a2w_out("PROXIMA", NULL, 0);
    if (!b || *n < k) { *n = k; return fail(234); }      // ERROR_MORE_DATA
    a2w_out("PROXIMA", b, *n);
    *n = k - 1;
    return TRUE;
}
EXPORT BOOL GetComputerNameW(LPWSTR b, DWORD* n) { return GetComputerNameExW(0, b, n); }
EXPORT BOOL GetUserNameA(LPSTR b, DWORD* n) {
    const char* s = "user";
    DWORD k = (DWORD)pxw_strlen(s) + 1;
    if (!b || *n < k) { *n = k; return fail(ERROR_INSUFFICIENT_BUFFER); }
    pxw_memcpy(b, s, k);
    *n = k;
    return TRUE;
}
EXPORT BOOL GetUserNameW(LPWSTR b, DWORD* n) {
    DWORD k = a2w_out("user", NULL, 0);
    if (!b || *n < k) { *n = k; return fail(ERROR_INSUFFICIENT_BUFFER); }
    a2w_out("user", b, *n);
    *n = k;
    return TRUE;
}

// Full paths: C:\ + the folder, with . and .. taken out
static DWORD full_path(const char* in, char* out, size_t cap) {
    char t[600];
    size_t k = 0;
    if (((in[0] | 32) >= 'a' && (in[0] | 32) <= 'z') && in[1] == ':' && (in[2] == '\\' || in[2] == '/')) {
        for (const char* p = in; *p && k < sizeof t - 1; p++) t[k++] = *p == '/' ? '\\' : *p;
    } else if (in[0] == '\\' || in[0] == '/') {
        if (in[1] == '\\' && in[2] == '?' && in[3] == '\\') return full_path(in + 4, out, cap);
        t[k++] = 'C'; t[k++] = ':';
        for (const char* p = in; *p && k < sizeof t - 1; p++) t[k++] = *p == '/' ? '\\' : *p;
    } else {
        k = GetCurrentDirectoryA(sizeof t, t);
        if (!k || k >= sizeof t - 2) return 0;
        if (t[k - 1] != '\\') t[k++] = '\\';
        for (const char* p = in; *p && k < sizeof t - 1; p++) t[k++] = *p == '/' ? '\\' : *p;
    }
    t[k] = 0;
    // fold . and ..
    char o[600];
    size_t n = 0;
    for (size_t i = 0; i < k;) {
        if (t[i] == '\\') {
            if (t[i + 1] == '.' && (t[i + 2] == '\\' || !t[i + 2])) { i += 2; continue; }
            if (t[i + 1] == '.' && t[i + 2] == '.' && (t[i + 3] == '\\' || !t[i + 3])) {
                while (n > 2 && o[n - 1] != '\\') n--;
                if (n > 2) n--;
                i += 3;
                continue;
            }
        }
        o[n++] = t[i++];
    }
    if (n == 2) o[n++] = '\\';
    o[n] = 0;
    if (n + 1 > cap) return (DWORD)n + 1;
    pxw_memcpy(out, o, n + 1);
    return (DWORD)n;
}
EXPORT DWORD GetFullPathNameA(LPCSTR in, DWORD n, LPSTR buf, LPSTR* file) {
    char o[600];
    DWORD k = full_path(in, o, sizeof o);
    if (!k) return 0;
    if (!buf || n <= k) return k + 1;
    pxw_memcpy(buf, o, k + 1);
    if (file) { char* f = buf; for (char* p = buf; *p; p++) if (*p == '\\') f = p + 1; *file = *f ? f : NULL; }
    return k;
}
EXPORT DWORD GetFullPathNameW(LPCWSTR in, DWORD n, LPWSTR buf, LPWSTR* file) {
    char a[600], o[600];
    if (!w2a(in, a, sizeof a)) return 0;
    DWORD k = full_path(a, o, sizeof o);
    if (!k) return 0;
    DWORD w = a2w_out(o, buf, n);
    if (buf && w < n && file) { LPWSTR f = buf; for (LPWSTR p = buf; *p; p++) if (*p == '\\') f = p + 1; *file = *f ? f : NULL; }
    return w;
}
EXPORT DWORD GetLongPathNameW(LPCWSTR in, LPWSTR out, DWORD n) {
    DWORD l = (DWORD)pxw_wcslen(in);
    if (!out || n <= l) return l + 1;
    pxw_memcpy(out, in, (l + 1) * 2);
    return l;
}
EXPORT DWORD GetShortPathNameW(LPCWSTR in, LPWSTR out, DWORD n) { return GetLongPathNameW(in, out, n); }
EXPORT DWORD GetFinalPathNameByHandleW(HANDLE h, LPWSTR buf, DWORD n, DWORD flags) {
    (void)flags;
    kobj_t* o = obj(h);
    if (!o || o->kind != K_FILE || !o->path[0]) { SetLastError(ERROR_INVALID_HANDLE); return 0; }
    char a[300];
    size_t k = 0;
    const char* pre = "\\\\?\\C:";
    while (*pre) a[k++] = *pre++;
    for (const char* p = o->path; *p && k < sizeof a - 1; p++) a[k++] = *p == '/' ? '\\' : *p;
    a[k] = 0;
    return a2w_out(a, buf, n);
}
EXPORT DWORD GetFinalPathNameByHandleA(HANDLE h, LPSTR buf, DWORD n, DWORD flags) {
    WCHAR w[300];
    DWORD k = GetFinalPathNameByHandleW(h, w, 300, flags);
    if (!k || k >= 300) return 0;
    if (!buf || n <= k) return k + 1;
    return (DWORD)WideCharToMultiByte(65001, 0, w, -1, buf, (int)n, NULL, NULL) - 1;
}

// File information by handle
typedef struct {
    DWORD attr; FILETIME c, a, w; DWORD serial, size_hi, size_lo, links, index_hi, index_lo;
} BYHANDLE_INFO;
static uint64_t now_ft(void) { FILETIME t; GetSystemTimeAsFileTime(&t); return ((uint64_t)t.hi << 32) | t.lo; }
EXPORT BOOL GetFileInformationByHandle(HANDLE h, BYHANDLE_INFO* i) {
    kobj_t* o = obj(h);
    if (!o) return fail(ERROR_INVALID_HANDLE);
    pxw_memset(i, 0, sizeof *i);
    uint64_t t = now_ft();
    i->c.lo = i->a.lo = i->w.lo = (DWORD)t; i->c.hi = i->a.hi = i->w.hi = (DWORD)(t >> 32);
    i->links = 1;
    i->serial = 0x12345678;
    if (o >= std_obj && o < std_obj + 3) { i->attr = 0x80; return TRUE; }
    LONGLONG sz = 0;
    if (o->kind == K_FILE) GetFileSizeEx(h, &sz);
    i->attr = o->kind == K_FILE ? (o->path[0] ? GetFileAttributesA(o->path) : 0x80) : 0x10;
    if (i->attr == 0xFFFFFFFFu) i->attr = 0x80;
    i->size_hi = (DWORD)((uint64_t)sz >> 32); i->size_lo = (DWORD)sz;
    // an index from the path, so two opens of one file match
    uint64_t hsh = 1469598103934665603ULL;
    for (const char* p = o->path; *p; p++) hsh = (hsh ^ (uint8_t)pxw_up((uint8_t)*p)) * 1099511628211ULL;
    i->index_hi = (DWORD)(hsh >> 32); i->index_lo = (DWORD)hsh;
    return TRUE;
}
EXPORT BOOL GetFileInformationByHandleEx(HANDLE h, int cls, void* buf, DWORD n) {
    BYHANDLE_INFO bi;
    if (!GetFileInformationByHandle(h, &bi)) return FALSE;
    uint8_t* b = (uint8_t*)buf;
    uint64_t t = ((uint64_t)bi.w.hi << 32) | bi.w.lo, sz = ((uint64_t)bi.size_hi << 32) | bi.size_lo;
    if (cls == 0) {                                   // FileBasicInfo: four times, attributes
        if (n < 40) return fail(ERROR_INSUFFICIENT_BUFFER);
        pxw_memset(b, 0, 40);
        for (int k = 0; k < 4; k++) pxw_memcpy(b + k * 8, &t, 8);
        pxw_memcpy(b + 32, &bi.attr, 4);
        return TRUE;
    }
    if (cls == 1) {                                   // FileStandardInfo
        if (n < 24) return fail(ERROR_INSUFFICIENT_BUFFER);
        pxw_memset(b, 0, 24);
        uint64_t alloc = (sz + 4095) & ~4095ULL;
        pxw_memcpy(b, &alloc, 8); pxw_memcpy(b + 8, &sz, 8);
        DWORD links = 1; pxw_memcpy(b + 16, &links, 4);
        b[21] = (bi.attr & 0x10) ? 1 : 0;             // Directory
        return TRUE;
    }
    if (cls == 9) {                                   // FileAttributeTagInfo
        if (n < 8) return fail(ERROR_INSUFFICIENT_BUFFER);
        pxw_memcpy(b, &bi.attr, 4); pxw_memset(b + 4, 0, 4);
        return TRUE;
    }
    if (cls == 18) {                                  // FileIdInfo: volume serial, 128-bit id
        if (n < 24) return fail(ERROR_INSUFFICIENT_BUFFER);
        pxw_memset(b, 0, 24);
        uint64_t ser = bi.serial; pxw_memcpy(b, &ser, 8);
        pxw_memcpy(b + 8, &bi.index_lo, 4); pxw_memcpy(b + 12, &bi.index_hi, 4);
        return TRUE;
    }
    return fail(ERROR_INVALID_PARAMETER);
}
EXPORT BOOL SetFileInformationByHandle(HANDLE h, int cls, void* buf, DWORD n) {
    kobj_t* o = obj(h);
    if (!o || o->kind != K_FILE) return fail(ERROR_INVALID_HANDLE);
    if (cls == 0) return TRUE;                        // times and attributes: kept as they are
    if (cls == 6 && n >= 8) {                         // FileEndOfFileInfo
        LONGLONG at; pxw_memcpy(&at, buf, 8);
        LONGLONG cur = 0;
        SetFilePointerEx(h, 0, &cur, 1);
        SetFilePointerEx(h, at, NULL, 0);
        BOOL ok = SetEndOfFile(h);
        SetFilePointerEx(h, cur, NULL, 0);
        return ok;
    }
    if (cls == 4 && n >= 1) {                         // FileDispositionInfo: delete when closed (now, here)
        if (((uint8_t*)buf)[0] && o->path[0]) return DeleteFileA(o->path);
        return TRUE;
    }
    return fail(ERROR_INVALID_PARAMETER);
}
EXPORT BOOL GetFileTime(HANDLE h, FILETIME* c, FILETIME* a, FILETIME* w) {
    BYHANDLE_INFO bi;
    if (!GetFileInformationByHandle(h, &bi)) return FALSE;
    if (c) *c = bi.c; if (a) *a = bi.a; if (w) *w = bi.w;
    return TRUE;
}
EXPORT BOOL SetFileTime(HANDLE h, const FILETIME* c, const FILETIME* a, const FILETIME* w) { (void)c; (void)a; (void)w; return obj(h) ? TRUE : fail(ERROR_INVALID_HANDLE); }
EXPORT BOOL GetFileAttributesExA(LPCSTR name, int lvl, void* out) {
    (void)lvl;
    DWORD at = GetFileAttributesA(name);
    if (at == 0xFFFFFFFFu) return FALSE;
    uint8_t* b = (uint8_t*)out;
    pxw_memset(b, 0, 36);
    pxw_memcpy(b, &at, 4);
    uint64_t t = now_ft();
    for (int k = 0; k < 3; k++) pxw_memcpy(b + 4 + k * 8, &t, 8);
    if (!(at & 0x10)) {
        char p[264];
        px_stat_t st;
        if (px_path(name, p, sizeof p) && q2(PX_STAT, (int64_t)p, (int64_t)&st) >= 0) {
            DWORD hi = (DWORD)(st.size >> 32), lo = (DWORD)st.size;
            pxw_memcpy(b + 28, &hi, 4); pxw_memcpy(b + 32, &lo, 4);
        }
    }
    return TRUE;
}
EXPORT BOOL GetFileAttributesExW(LPCWSTR name, int lvl, void* out) { char a[520]; return w2a(name, a, sizeof a) ? GetFileAttributesExA(a, lvl, out) : FALSE; }
EXPORT BOOL SetFileAttributesA(LPCSTR n, DWORD a) { (void)a; return GetFileAttributesA(n) != 0xFFFFFFFFu ? TRUE : FALSE; }
EXPORT BOOL SetFileAttributesW(LPCWSTR n, DWORD a) { (void)a; return GetFileAttributesW(n) != 0xFFFFFFFFu ? TRUE : FALSE; }

// File mappings: a copy of the file in memory (changes are not written back)
typedef struct { uint32_t magic; HANDLE file; uint64_t size; } fmap_t;
#define FMAP_MAGIC 0x50414D46u
EXPORT HANDLE CreateFileMappingW(HANDLE f, void* sa, DWORD prot, DWORD hi, DWORD lo, LPCWSTR name) {
    (void)sa; (void)prot; (void)name;
    kobj_t* o = obj(f);
    if (!o || o->kind != K_FILE) { SetLastError(ERROR_INVALID_HANDLE); return NULL; }
    fmap_t* m = (fmap_t*)zalloc(sizeof *m);
    if (!m) return NULL;
    m->magic = FMAP_MAGIC;
    m->file = f;
    LONGLONG sz = 0;
    GetFileSizeEx(f, &sz);
    uint64_t want = ((uint64_t)hi << 32) | lo;
    m->size = want ? want : (uint64_t)sz;
    if (!m->size) { PxHeapFree(m); SetLastError(1006); return NULL; }   // ERROR_FILE_INVALID: an empty file
    return m;
}
EXPORT HANDLE CreateFileMappingA(HANDLE f, void* sa, DWORD prot, DWORD hi, DWORD lo, LPCSTR name) { (void)name; return CreateFileMappingW(f, sa, prot, hi, lo, NULL); }
EXPORT LPVOID MapViewOfFile(HANDLE h, DWORD acc, DWORD hi, DWORD lo, SIZE_T n) {
    (void)acc;
    fmap_t* m = (fmap_t*)h;
    if (!m || m->magic != FMAP_MAGIC) { SetLastError(ERROR_INVALID_HANDLE); return NULL; }
    uint64_t off = ((uint64_t)hi << 32) | lo;
    if (off > m->size) { SetLastError(ERROR_INVALID_PARAMETER); return NULL; }
    if (!n) n = m->size - off;
    int64_t base = q3(PX_VM_MAP, 0, (int64_t)((n + 4095) & ~(SIZE_T)4095), PXV_WRITE);
    if (base < 0) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    kobj_t* o = obj(m->file);
    if (!o) return NULL;
    int64_t cur = q3(PX_SEEK, o->fd, 0, 1);
    q3(PX_SEEK, o->fd, (int64_t)off, 0);
    for (SIZE_T got = 0; got < n;) {
        int64_t r = q3(PX_READ, o->fd, base + (int64_t)got, (int64_t)(n - got > (1u << 24) ? (1u << 24) : n - got));
        if (r <= 0) break;
        got += (SIZE_T)r;
    }
    if (cur >= 0) q3(PX_SEEK, o->fd, cur, 0);
    // stage 67: remembered like VirtualAlloc's blocks, so UnmapViewOfFile can give it back
    vb_lock();
    for (int i = 0; i < 512; i++) if (!vblk[i].at) { vblk[i].at = (uint64_t)base; vblk[i].len = (n + 4095) & ~(SIZE_T)4095; break; }
    vb_unlock();
    return (LPVOID)base;
}
EXPORT LPVOID MapViewOfFileEx(HANDLE h, DWORD acc, DWORD hi, DWORD lo, SIZE_T n, LPVOID at) { (void)at; return MapViewOfFile(h, acc, hi, lo, n); }
EXPORT BOOL UnmapViewOfFile(LPCVOID p) {
    if (!p) return fail(ERROR_INVALID_PARAMETER);
    return VirtualFree((LPVOID)p, 0, 0x8000);         // MEM_RELEASE
}
EXPORT BOOL FlushViewOfFile(LPCVOID p, SIZE_T n) { (void)p; (void)n; return TRUE; }

// Console looks
typedef struct { short x, y; } COORD_T;
typedef struct { COORD_T size, cursor; WORD attr; short l, t, r, b; COORD_T max; } CSBI_T;
EXPORT BOOL GetConsoleScreenBufferInfo(HANDLE h, CSBI_T* i) {
    if (!obj(h)) return fail(ERROR_INVALID_HANDLE);
    pxw_memset(i, 0, sizeof *i);
    i->size.x = 80; i->size.y = 25; i->attr = 7; i->r = 79; i->b = 24; i->max.x = 80; i->max.y = 25;
    return TRUE;
}
EXPORT BOOL SetConsoleTextAttribute(HANDLE h, WORD a) { (void)a; return obj(h) ? TRUE : fail(ERROR_INVALID_HANDLE); }
EXPORT BOOL SetConsoleTitleA(LPCSTR t) { (void)t; return TRUE; }
EXPORT BOOL SetConsoleTitleW(LPCWSTR t) { (void)t; return TRUE; }
EXPORT BOOL ReadConsoleW(HANDLE h, LPVOID b, DWORD n, DWORD* got, void* c) { (void)b; (void)n; (void)c; if (got) *got = 0; return obj(h) ? TRUE : fail(ERROR_INVALID_HANDLE); }
EXPORT BOOL ReadConsoleA(HANDLE h, LPVOID b, DWORD n, DWORD* got, void* c) { return ReadConsoleW(h, b, n, got, c); }
EXPORT BOOL FlushConsoleInputBuffer(HANDLE h) { (void)h; return TRUE; }
EXPORT BOOL GetNumberOfConsoleInputEvents(HANDLE h, DWORD* n) { (void)h; if (n) *n = 0; return TRUE; }

// Wide finding
typedef struct {
    DWORD attr; FILETIME c, a, w; DWORD size_hi, size_lo, r0, r1; WCHAR name[260]; WCHAR alt[14];
} FINDW;
static void find_a2w(const FINDA* a, FINDW* w) {
    pxw_memset(w, 0, sizeof *w);
    w->attr = a->attr; w->c = a->c; w->a = a->a; w->w = a->w; w->size_hi = a->size_hi; w->size_lo = a->size_lo;
    MultiByteToWideChar(65001, 0, a->name, -1, w->name, 260);
}
EXPORT HANDLE FindFirstFileW(LPCWSTR spec, FINDW* f) {
    char a[520];
    if (!w2a(spec, a, sizeof a)) { SetLastError(ERROR_PATH_NOT_FOUND); return INVALID_HANDLE_VALUE; }
    FINDA fa;
    HANDLE h = FindFirstFileA(a, &fa);
    if (h != INVALID_HANDLE_VALUE) find_a2w(&fa, f);
    return h;
}
EXPORT BOOL FindNextFileW(HANDLE h, FINDW* f) {
    FINDA fa;
    if (!FindNextFileA(h, &fa)) return FALSE;
    find_a2w(&fa, f);
    return TRUE;
}
EXPORT HANDLE FindFirstFileExW(LPCWSTR spec, int lvl, FINDW* f, int op, void* filter, DWORD fl) { (void)lvl; (void)op; (void)filter; (void)fl; return FindFirstFileW(spec, f); }
EXPORT HANDLE FindFirstFileExA(LPCSTR spec, int lvl, FINDA* f, int op, void* filter, DWORD fl) { (void)lvl; (void)op; (void)filter; (void)fl; return FindFirstFileA(spec, f); }

// ntdll-level calls some programs make directly (they are found here too)
typedef struct { int64_t status; uint64_t info; } IOSB_T;
EXPORT int32_t NtWriteFile(HANDLE h, HANDLE ev, void* apc, void* ctx, IOSB_T* io, LPCVOID buf, ULONG n, LONGLONG* off, ULONG* key) {
    (void)ev; (void)apc; (void)ctx; (void)key;
    if (off && *off >= 0) SetFilePointerEx(h, *off, NULL, 0);
    DWORD done = 0;
    BOOL ok = WriteFile(h, buf, n, &done, NULL);
    int32_t st = ok ? 0 : (int32_t)0xC0000008;           // STATUS_INVALID_HANDLE
    if (io) { io->status = st; io->info = done; }
    return st;
}
EXPORT int32_t NtReadFile(HANDLE h, HANDLE ev, void* apc, void* ctx, IOSB_T* io, LPVOID buf, ULONG n, LONGLONG* off, ULONG* key) {
    (void)ev; (void)apc; (void)ctx; (void)key;
    if (off && *off >= 0) SetFilePointerEx(h, *off, NULL, 0);
    DWORD done = 0;
    BOOL ok = ReadFile(h, buf, n, &done, NULL);
    int32_t st = !ok ? (int32_t)0xC0000008 : (!done && n) ? (int32_t)0xC0000011 : 0;   // STATUS_END_OF_FILE
    if (io) { io->status = st; io->info = done; }
    return st;
}
EXPORT ULONG RtlNtStatusToDosError(int32_t st) {
    switch ((uint32_t)st) {
    case 0: return 0;
    case 0xC0000008: return ERROR_INVALID_HANDLE;
    case 0xC0000011: return 38;                              // ERROR_HANDLE_EOF
    case 0xC0000017: return ERROR_NOT_ENOUGH_MEMORY;
    case 0xC0000022: return ERROR_ACCESS_DENIED;
    case 0xC0000034: return ERROR_FILE_NOT_FOUND;
    case 0xC000003A: return ERROR_PATH_NOT_FOUND;
    case 0xC000000D: return ERROR_INVALID_PARAMETER;
    case 0xC00000BB: return ERROR_NOT_SUPPORTED;
    case 0x00000103: return 997;                             // ERROR_IO_PENDING
    default: return 317;                                     // ERROR_MR_MID_NOT_FOUND
    }
}
// The module a code address is in
EXPORT void* RtlPcToFileHeader(void* pc, void** base) {
    const pxwin_mod_t* m = mod_at((uint64_t)pc);
    *base = m ? (void*)m->base : NULL;
    return *base;
}
// Stage 69: unwinding and exception dispatch
#include "unwind.c"

// Random numbers: the kernel's
EXPORT BOOL ProcessPrng(void* buf, SIZE_T n) {
    uint8_t* p = (uint8_t*)buf;
    while (n) {
        SIZE_T k = n > 256 ? 256 : n;
        if (q2(PX_GETRANDOM, (int64_t)p, (int64_t)k) < 0) return FALSE;
        p += k; n -= k;
    }
    return TRUE;
}
EXPORT BOOL SystemFunction036(void* buf, ULONG n) { return ProcessPrng(buf, n); }     // RtlGenRandom (advapi32)
EXPORT int32_t BCryptGenRandom(void* alg, void* buf, ULONG n, ULONG flags) { (void)alg; (void)flags; return ProcessPrng(buf, n) ? 0 : (int32_t)0xC0000001; }
EXPORT BOOL CryptAcquireContextA(ULONG_PTR* p, LPCSTR c, LPCSTR v, DWORD t, DWORD f) { (void)c; (void)v; (void)t; (void)f; *p = 1; return TRUE; }
EXPORT BOOL CryptAcquireContextW(ULONG_PTR* p, LPCWSTR c, LPCWSTR v, DWORD t, DWORD f) { (void)c; (void)v; (void)t; (void)f; *p = 1; return TRUE; }
EXPORT BOOL CryptGenRandom(ULONG_PTR p, DWORD n, BYTE* buf) { (void)p; return ProcessPrng(buf, n); }
EXPORT BOOL CryptReleaseContext(ULONG_PTR p, DWORD f) { (void)p; (void)f; return TRUE; }

// The registry: empty (nothing is found)
EXPORT LONG RegOpenKeyExA(HANDLE k, LPCSTR s, DWORD o, DWORD m, HANDLE* r) { (void)k; (void)s; (void)o; (void)m; if (r) *r = NULL; return ERROR_FILE_NOT_FOUND; }
EXPORT LONG RegOpenKeyExW(HANDLE k, LPCWSTR s, DWORD o, DWORD m, HANDLE* r) { (void)k; (void)s; (void)o; (void)m; if (r) *r = NULL; return ERROR_FILE_NOT_FOUND; }
EXPORT LONG RegQueryValueExA(HANDLE k, LPCSTR n, DWORD* r, DWORD* t, BYTE* d, DWORD* c) { (void)k; (void)n; (void)r; (void)t; (void)d; (void)c; return ERROR_FILE_NOT_FOUND; }
EXPORT LONG RegQueryValueExW(HANDLE k, LPCWSTR n, DWORD* r, DWORD* t, BYTE* d, DWORD* c) { (void)k; (void)n; (void)r; (void)t; (void)d; (void)c; return ERROR_FILE_NOT_FOUND; }
EXPORT LONG RegCloseKey(HANDLE k) { (void)k; return 0; }
EXPORT LONG RegGetValueW(HANDLE k, LPCWSTR s, LPCWSTR v, DWORD f, DWORD* t, void* d, DWORD* c) { (void)k; (void)s; (void)v; (void)f; (void)t; (void)d; (void)c; return ERROR_FILE_NOT_FOUND; }

// shlwapi's path helpers (found here when a program imports SHLWAPI.DLL)
static int is_sep(int c) { return c == '\\' || c == '/'; }
EXPORT BOOL PathIsRelativeA(LPCSTR p) { return !(p && (is_sep(p[0]) || (p[0] && p[1] == ':'))); }
EXPORT BOOL PathIsRelativeW(LPCWSTR p) { return !(p && (is_sep(p[0]) || (p[0] && p[1] == ':'))); }
EXPORT BOOL PathFileExistsA(LPCSTR p) { return GetFileAttributesA(p) != 0xFFFFFFFFu; }
EXPORT BOOL PathFileExistsW(LPCWSTR p) { return GetFileAttributesW(p) != 0xFFFFFFFFu; }
EXPORT LPSTR PathFindFileNameA(LPCSTR p) { LPCSTR f = p; for (; *p; p++) if (is_sep(*p) || *p == ':') f = p + 1; return (LPSTR)f; }
EXPORT LPWSTR PathFindFileNameW(LPCWSTR p) { LPCWSTR f = p; for (; *p; p++) if (is_sep(*p) || *p == ':') f = p + 1; return (LPWSTR)f; }
EXPORT LPSTR PathFindExtensionA(LPCSTR p) { LPCSTR d = NULL; for (; *p; p++) { if (*p == '.') d = p; else if (is_sep(*p)) d = NULL; } return (LPSTR)(d ? d : p); }
EXPORT LPWSTR PathFindExtensionW(LPCWSTR p) { LPCWSTR d = NULL; for (; *p; p++) { if (*p == '.') d = p; else if (is_sep(*p)) d = NULL; } return (LPWSTR)(d ? d : p); }
EXPORT BOOL PathRemoveFileSpecA(LPSTR p) { LPSTR f = PathFindFileNameA(p); if (f == p) return FALSE; if (f > p && is_sep(f[-1]) && f - 1 > p && f[-2] != ':') f[-1] = 0; else *f = 0; return TRUE; }
EXPORT BOOL PathRemoveFileSpecW(LPWSTR p) { LPWSTR f = PathFindFileNameW(p); if (f == p) return FALSE; if (f > p && is_sep(f[-1]) && f - 1 > p && f[-2] != ':') f[-1] = 0; else *f = 0; return TRUE; }
EXPORT BOOL PathAppendA(LPSTR p, LPCSTR m) {
    size_t n = pxw_strlen(p);
    if (n && !is_sep(p[n - 1]) && *m && !is_sep(*m)) p[n++] = '\\';
    pxw_memcpy(p + n, m, pxw_strlen(m) + 1);
    return TRUE;
}
EXPORT BOOL PathAppendW(LPWSTR p, LPCWSTR m) {
    size_t n = pxw_wcslen(p);
    if (n && !is_sep(p[n - 1]) && *m && !is_sep(*m)) p[n++] = '\\';
    pxw_memcpy(p + n, m, (pxw_wcslen(m) + 1) * 2);
    return TRUE;
}
EXPORT LPSTR PathCombineA(LPSTR d, LPCSTR a, LPCSTR b) { if (!b || PathIsRelativeA(b) == FALSE) { lstrcpyA(d, b ? b : a); return d; } lstrcpyA(d, a ? a : ""); PathAppendA(d, b); return d; }
EXPORT LPWSTR PathCombineW(LPWSTR d, LPCWSTR a, LPCWSTR b) { if (!b || PathIsRelativeW(b) == FALSE) { lstrcpyW(d, b ? b : a); return d; } lstrcpyW(d, a ? a : (LPCWSTR)L""); PathAppendW(d, b); return d; }

// user32's message box, for console programs: printed
EXPORT int MessageBoxA(HANDLE w, LPCSTR text, LPCSTR cap, UINT t) {
    (void)w; (void)t;
    PxSay("\n[");
    PxSay(cap ? cap : "Message");
    PxSay("] ");
    PxSay(text ? text : "");
    PxSay("\n");
    return 1;                                            // IDOK
}
EXPORT int MessageBoxW(HANDLE w, LPCWSTR text, LPCWSTR cap, UINT t) {
    char a[1024], c[256];
    if (!w2a(text, a, sizeof a)) a[0] = 0;
    if (!cap || !w2a(cap, c, sizeof c)) { c[0] = 0; }
    return MessageBoxA(w, a, c[0] ? c : NULL, t);
}

// --- Stage 67: what msvcp140 and MSVC C++ programs (llama.cpp's) ask kernel32 for ----

// Processor layout: one package, one NUMA node, one group, a core per processor
EXPORT BOOL GetLogicalProcessorInformationEx(DWORD rel, void* buf, DWORD* len) {
    int64_t n = q0(PX_NCPU);
    if (n < 1) n = 1;
    if (n > 64) n = 64;
    uint64_t mask = n == 64 ? ~0ULL : ((1ULL << n) - 1);
    int all = rel == 0xFFFF;
    DWORD need = 0;
    if (all || rel == 0) need += (DWORD)n * 48;          // RelationProcessorCore
    if (all || rel == 1) need += 48;                      // RelationNumaNode
    if (all || rel == 3) need += 48;                      // RelationProcessorPackage
    if (all || rel == 4) need += 80;                      // RelationGroup
    if (!len) return fail(ERROR_INVALID_PARAMETER);
    if (!buf || *len < need) { *len = need; return fail(ERROR_INSUFFICIENT_BUFFER); }
    uint8_t* p = (uint8_t*)buf;
    pxw_memset(p, 0, need);
    if (all || rel == 0)
        for (int i = 0; i < n; i++, p += 48) {
            *(DWORD*)p = 0; *(DWORD*)(p + 4) = 48;
            *(uint16_t*)(p + 8 + 22) = 1;                 // GroupCount
            uint64_t m = 1ULL << i; pxw_memcpy(p + 8 + 24, &m, 8);
        }
    if (all || rel == 1) {
        *(DWORD*)p = 1; *(DWORD*)(p + 4) = 48;
        *(uint16_t*)(p + 8 + 22) = 1;
        pxw_memcpy(p + 8 + 24, &mask, 8);
        p += 48;
    }
    if (all || rel == 3) {
        *(DWORD*)p = 3; *(DWORD*)(p + 4) = 48;
        *(uint16_t*)(p + 8 + 22) = 1;
        pxw_memcpy(p + 8 + 24, &mask, 8);
        p += 48;
    }
    if (all || rel == 4) {
        *(DWORD*)p = 4; *(DWORD*)(p + 4) = 80;
        *(uint16_t*)(p + 8) = 1; *(uint16_t*)(p + 10) = 1;
        p[8 + 24] = (uint8_t)n; p[8 + 25] = (uint8_t)n;
        pxw_memcpy(p + 8 + 24 + 40, &mask, 8);
        p += 80;
    }
    *len = need;
    return TRUE;
}
EXPORT DWORD GetActiveProcessorCount(uint16_t group) {
    (void)group;
    int64_t n = q0(PX_NCPU);
    return n < 1 ? 1 : (DWORD)n;
}
EXPORT DWORD GetMaximumProcessorCount(uint16_t group) { return GetActiveProcessorCount(group); }
EXPORT uint16_t GetActiveProcessorGroupCount(void) { return 1; }

// Memory: a program may hold up to 1 GB of its own (the kernel's limit per process)
typedef struct { DWORD len, load; uint64_t total, avail, tpage, apage, tvirt, avirt, aext; } memstatus_t;
EXPORT BOOL GlobalMemoryStatusEx(memstatus_t* m) {
    if (!m) return fail(ERROR_INVALID_PARAMETER);
    m->load = 25;
    m->total = 1ULL << 30; m->avail = 768ULL << 20;
    m->tpage = m->total; m->apage = m->avail;
    m->tvirt = 1ULL << 40; m->avirt = (1ULL << 40) - (256ULL << 20);
    m->aext = 0;
    return TRUE;
}
EXPORT BOOL GetPhysicallyInstalledSystemMemory(uint64_t* kb) { if (!kb) return fail(ERROR_INVALID_PARAMETER); *kb = 1ULL << 20; return TRUE; }
EXPORT BOOL GetProcessWorkingSetSize(HANDLE h, SIZE_T* mn, SIZE_T* mx) { (void)h; if (mn) *mn = 200u << 10; if (mx) *mx = 1380u << 10; return TRUE; }
EXPORT BOOL SetProcessWorkingSetSize(HANDLE h, SIZE_T mn, SIZE_T mx) { (void)h; (void)mn; (void)mx; return TRUE; }
EXPORT BOOL SetProcessWorkingSetSizeEx(HANDLE h, SIZE_T mn, SIZE_T mx, DWORD f) { (void)h; (void)mn; (void)mx; (void)f; return TRUE; }
EXPORT BOOL VirtualLock(LPVOID a, SIZE_T n) { (void)a; (void)n; return TRUE; }
EXPORT BOOL VirtualUnlock(LPVOID a, SIZE_T n) { (void)a; (void)n; return TRUE; }
EXPORT BOOL HeapQueryInformation(HANDLE h, int cls, void* info, SIZE_T len, SIZE_T* ret) {
    (void)h; (void)cls;
    if (info && len >= 4) *(ULONG*)info = 2;                  // a low-fragmentation heap
    if (ret) *ret = 4;
    return TRUE;
}

// One-time initialization in two steps (InitOnceBeginInitialize / InitOnceComplete):
// the word is 0 (not yet), 1 (someone is at it) or the context with bit 1 set (done)
EXPORT BOOL InitOnceBeginInitialize(void** once, DWORD flags, BOOL* pending, void** ctx) {
    volatile uint64_t* w = (volatile uint64_t*)once;
    for (;;) {
        uint64_t v = __atomic_load_n(w, __ATOMIC_ACQUIRE);
        if ((v & 3) == 2) { if (pending) *pending = FALSE; if (ctx) *ctx = (void*)(v & ~3ULL); return TRUE; }
        if (flags & 1) { if (pending) *pending = TRUE; return TRUE; }            // INIT_ONCE_CHECK_ONLY
        uint64_t z = 0;
        if (v == 0 && __atomic_compare_exchange_n(w, &z, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            if (pending) *pending = TRUE;
            return TRUE;
        }
        fx_wait((volatile int32_t*)w, 1, 10);
    }
}
EXPORT BOOL InitOnceComplete(void** once, DWORD flags, void* ctx) {
    volatile uint64_t* w = (volatile uint64_t*)once;
    __atomic_store_n(w, (flags & 4) ? 0 : (((uint64_t)ctx & ~3ULL) | 2), __ATOMIC_RELEASE);   // INIT_ONCE_INIT_FAILED
    fx_wake((volatile int32_t*)w, 0x7FFFFFFF);
    return TRUE;
}

// Thread pool work (std::async through msvcp140): each submission runs on a thread of its own
typedef void (*tp_work_cb)(void* inst, void* ctx, void* work);
typedef struct { tp_work_cb cb; void* ctx; volatile int32_t running; } tp_work_t;
typedef struct { tp_work_t* w; } tp_run_t;
static DWORD tp_main(void* p) {
    tp_work_t* w = (tp_work_t*)p;
    w->cb(NULL, w->ctx, w);
    if (__atomic_sub_fetch(&w->running, 1, __ATOMIC_ACQ_REL) == 0) fx_wake(&w->running, 0x7FFFFFFF);
    return 0;
}
EXPORT void* CreateThreadpoolWork(tp_work_cb cb, void* ctx, void* env) {
    (void)env;
    tp_work_t* w = (tp_work_t*)PxHeapAlloc(sizeof *w, 1);
    if (!w) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    w->cb = cb;
    w->ctx = ctx;
    return w;
}
EXPORT void SubmitThreadpoolWork(void* work) {
    tp_work_t* w = (tp_work_t*)work;
    __atomic_add_fetch(&w->running, 1, __ATOMIC_ACQ_REL);
    HANDLE t = CreateThread(NULL, 0, (thread_fn_t)tp_main, w, 0, NULL);
    if (t) CloseHandle(t);
    else if (__atomic_sub_fetch(&w->running, 1, __ATOMIC_ACQ_REL) == 0) fx_wake(&w->running, 0x7FFFFFFF);
}
EXPORT void WaitForThreadpoolWorkCallbacks(void* work, BOOL cancel) {
    (void)cancel;
    tp_work_t* w = (tp_work_t*)work;
    for (;;) {
        int32_t r = __atomic_load_n(&w->running, __ATOMIC_ACQUIRE);
        if (!r) return;
        fx_wait(&w->running, r, 50);
    }
}
EXPORT void CloseThreadpoolWork(void* work) { WaitForThreadpoolWorkCallbacks(work, FALSE); PxHeapFree(work); }
EXPORT void FreeLibraryWhenCallbackReturns(void* inst, HMODULE h) { (void)inst; (void)h; }
EXPORT void* CreateThreadpoolTimer(void* cb, void* ctx, void* env) { (void)cb; (void)ctx; (void)env; SetLastError(ERROR_NOT_SUPPORTED); return NULL; }
EXPORT void* CreateThreadpoolWait(void* cb, void* ctx, void* env) { (void)cb; (void)ctx; (void)env; SetLastError(ERROR_NOT_SUPPORTED); return NULL; }

// Files: the newer entry points on the older ones
typedef struct { DWORD size, attrs, flags, sqos; void* sa; HANDLE tmpl; } cf2_t;
EXPORT HANDLE CreateFile2(LPCWSTR name, DWORD access, DWORD share, DWORD disp, cf2_t* x) {
    return CreateFileW(name, access, share, x ? x->sa : NULL, disp, x ? (x->attrs | x->flags) : 0x80, x ? x->tmpl : NULL);
}
EXPORT HANDLE CreateFileMappingFromApp(HANDLE f, void* sa, ULONG prot, uint64_t size, LPCWSTR name) {
    return CreateFileMappingW(f, sa, prot, (DWORD)(size >> 32), (DWORD)size, name);
}
EXPORT LPVOID MapViewOfFileFromApp(HANDLE h, ULONG acc, uint64_t off, SIZE_T n) {
    return MapViewOfFile(h, acc, (DWORD)(off >> 32), (DWORD)off, n);
}
EXPORT BOOL MoveFileExW(LPCWSTR from, LPCWSTR to, DWORD flags) {
    char a[260], b[260];
    if (!utf8_from_w(from, a, sizeof a) || !utf8_from_w(to, b, sizeof b)) return fail(ERROR_INVALID_PARAMETER);
    return MoveFileExA(a, b, flags);
}
EXPORT BOOL MoveFileW(LPCWSTR from, LPCWSTR to) { return MoveFileExW(from, to, 0); }
EXPORT LONG CopyFile2(LPCWSTR from, LPCWSTR to, void* params) {
    (void)params;
    HANDLE s = CreateFileW(from, 0x80000000u, 1, NULL, 3, 0x80, NULL);
    if (s == INVALID_HANDLE_VALUE) return (LONG)(0x80070000u | GetLastError());
    HANDLE d = CreateFileW(to, 0x40000000u, 0, NULL, 2, 0x80, NULL);
    if (d == INVALID_HANDLE_VALUE) { DWORD e = GetLastError(); CloseHandle(s); return (LONG)(0x80070000u | e); }
    static char buf[65536];
    DWORD r = 0, w = 0;
    BOOL ok = TRUE;
    while (ok && ReadFile(s, buf, sizeof buf, &r, NULL) && r) ok = WriteFile(d, buf, r, &w, NULL) && w == r;
    CloseHandle(s); CloseHandle(d);
    return ok ? 0 : (LONG)0x80004005;
}
EXPORT BOOL CopyFileW(LPCWSTR from, LPCWSTR to, BOOL fail_if) {
    if (fail_if && GetFileAttributesW(to) != 0xFFFFFFFFu) return fail(ERROR_FILE_EXISTS);
    LONG hr = CopyFile2(from, to, NULL);
    return hr == 0 ? TRUE : fail((DWORD)hr & 0xFFFF);
}
EXPORT BOOL CreateHardLinkW(LPCWSTR a, LPCWSTR b, void* sa) { (void)a; (void)b; (void)sa; return fail(ERROR_NOT_SUPPORTED); }
EXPORT uint8_t CreateSymbolicLinkW(LPCWSTR a, LPCWSTR b, DWORD f) { (void)a; (void)b; (void)f; SetLastError(ERROR_NOT_SUPPORTED); return 0; }
EXPORT HANDLE ReOpenFile(HANDLE h, DWORD a, DWORD s, DWORD f) { (void)h; (void)a; (void)s; (void)f; SetLastError(ERROR_NOT_SUPPORTED); return INVALID_HANDLE_VALUE; }
EXPORT BOOL LockFileEx(HANDLE h, DWORD f, DWORD r, DWORD lo, DWORD hi, void* ov) { (void)h; (void)f; (void)r; (void)lo; (void)hi; (void)ov; return TRUE; }
EXPORT BOOL UnlockFileEx(HANDLE h, DWORD r, DWORD lo, DWORD hi, void* ov) { (void)h; (void)r; (void)lo; (void)hi; (void)ov; return TRUE; }
EXPORT BOOL DeviceIoControl(HANDLE h, DWORD code, void* in, DWORD inn, void* out, DWORD outn, DWORD* ret, void* ov) {
    (void)h; (void)code; (void)in; (void)inn; (void)out; (void)outn; (void)ov;
    if (ret) *ret = 0;
    return fail(1);                                          // ERROR_INVALID_FUNCTION
}
EXPORT BOOL CancelIoEx(HANDLE h, void* ov) { (void)h; (void)ov; return fail(1168); }   // ERROR_NOT_FOUND
EXPORT BOOL CancelSynchronousIo(HANDLE h) { (void)h; return fail(1168); }
EXPORT BOOL SetFileCompletionNotificationModes(HANDLE h, uint8_t f) { (void)h; (void)f; return TRUE; }
EXPORT HANDLE CreateIoCompletionPort(HANDLE f, HANDLE port, ULONG_PTR key, DWORD n) { (void)f; (void)port; (void)key; (void)n; SetLastError(ERROR_NOT_SUPPORTED); return NULL; }
EXPORT BOOL GetQueuedCompletionStatusEx(HANDLE p, void* e, ULONG n, ULONG* got, DWORD ms, BOOL al) { (void)p; (void)e; (void)n; (void)ms; (void)al; if (got) *got = 0; return fail(ERROR_NOT_SUPPORTED); }
EXPORT BOOL PostQueuedCompletionStatus(HANDLE p, DWORD n, ULONG_PTR key, void* ov) { (void)p; (void)n; (void)key; (void)ov; return fail(ERROR_NOT_SUPPORTED); }
EXPORT HANDLE CreateNamedPipeA(LPCSTR n, DWORD o, DWORD m, DWORD mi, DWORD ob, DWORD ib, DWORD to, void* sa) {
    (void)n; (void)o; (void)m; (void)mi; (void)ob; (void)ib; (void)to; (void)sa;
    SetLastError(ERROR_NOT_SUPPORTED); return INVALID_HANDLE_VALUE;
}
EXPORT BOOL PeekNamedPipe(HANDLE h, void* b, DWORD n, DWORD* r, DWORD* a, DWORD* l) {
    kobj_t* o = obj(h);
    if (r) *r = 0;
    if (a) *a = 0;
    if (l) *l = 0;
    if (!o || o->kind != K_PIPE) return fail(ERROR_INVALID_HANDLE);
    int64_t got = pipe_fill(o, 1);
    if (got == -PXE_PIPE) return fail(ERROR_BROKEN_PIPE);
    DWORD have = got > 0 ? (DWORD)got : 0;
    if (b && n) { DWORD k = have < n ? have : n; pxw_memcpy(b, o->dbuf + o->dpos, k); if (r) *r = k; }
    if (a) *a = have;
    return TRUE;
}
EXPORT BOOL SetNamedPipeHandleState(HANDLE h, DWORD* m, DWORD* c, DWORD* t) { (void)h; (void)m; (void)c; (void)t; return fail(ERROR_INVALID_HANDLE); }
EXPORT DWORD GetLogicalDrives(void) { return 1u << 2; }                 // C:
EXPORT DWORD QueryDosDeviceW(LPCWSTR d, LPWSTR o, DWORD n) { (void)d; (void)o; (void)n; SetLastError(ERROR_FILE_NOT_FOUND); return 0; }
EXPORT DWORD SearchPathA(LPCSTR p, LPCSTR f, LPCSTR e, DWORD n, LPSTR o, LPSTR* part) { (void)p; (void)f; (void)e; (void)n; (void)o; (void)part; SetLastError(ERROR_FILE_NOT_FOUND); return 0; }
EXPORT DWORD GetTempPath2W(DWORD n, LPWSTR o) { return GetTempPathW(n, o); }

// Jobs (process groups) are not here
EXPORT HANDLE CreateJobObjectW(void* sa, LPCWSTR n) { (void)sa; (void)n; SetLastError(ERROR_NOT_SUPPORTED); return NULL; }
EXPORT BOOL AssignProcessToJobObject(HANDLE j, HANDLE p) { (void)j; (void)p; return fail(ERROR_NOT_SUPPORTED); }
EXPORT BOOL SetInformationJobObject(HANDLE j, int c, void* i, DWORD n) { (void)j; (void)c; (void)i; (void)n; return fail(ERROR_NOT_SUPPORTED); }
EXPORT BOOL TerminateJobObject(HANDLE j, UINT c) { (void)j; (void)c; return fail(ERROR_NOT_SUPPORTED); }

// Console and process odds and ends
EXPORT BOOL AllocConsole(void) { return TRUE; }
EXPORT BOOL SetConsoleCursorPosition(HANDLE h, DWORD pos) { (void)h; (void)pos; return TRUE; }
EXPORT BOOL ReadConsoleInputW(HANDLE h, void* b, DWORD n, DWORD* got) { (void)h; (void)b; (void)n; if (got) *got = 0; return fail(ERROR_NOT_SUPPORTED); }
EXPORT BOOL SetPriorityClass(HANDLE h, DWORD c) { (void)h; (void)c; return TRUE; }
EXPORT DWORD GetPriorityClass(HANDLE h) { (void)h; return 0x20; }       // NORMAL_PRIORITY_CLASS
EXPORT BOOL SetThreadInformation(HANDLE h, int c, void* i, DWORD n) { (void)h; (void)c; (void)i; (void)n; return TRUE; }
// (IsThreadAFiber: with the fibers, stage 74)
EXPORT int GetLocaleInfoEx(LPCWSTR loc, DWORD type, LPWSTR out, int n) { (void)loc; (void)type; (void)out; (void)n; SetLastError(ERROR_INVALID_PARAMETER); return 0; }
// psapi: the modules are ntdll's list
EXPORT BOOL K32EnumProcessModules(HANDLE p, HMODULE* out, DWORD n, DWORD* need) {
    (void)p;
    DWORD k = 0;
    const pxwin_mod_t* exe = PxModule(NULL);
    if (exe) { if (n >= sizeof(HMODULE)) out[0] = (HMODULE)exe->base; k = 1; }
    if (need) *need = k * (DWORD)sizeof(HMODULE);
    return TRUE;
}
EXPORT BOOL EnumProcessModules(HANDLE p, HMODULE* out, DWORD n, DWORD* need) { return K32EnumProcessModules(p, out, n, need); }
// Native calls a few programs make straight (no driver interface here)
EXPORT LONG NtCreateFile(void** h, ...) { if (h) *h = NULL; return (LONG)0xC0000002; }          // STATUS_NOT_IMPLEMENTED
EXPORT LONG NtDeviceIoControlFile(void* h, ...) { (void)h; return (LONG)0xC0000002; }
EXPORT LONG NtCancelIoFileEx(void* h, void* a, void* b) { (void)h; (void)a; (void)b; return (LONG)0xC0000002; }
// Disk space: the disk's size is not asked of the file system yet; a big figure keeps programs going
EXPORT BOOL GetDiskFreeSpaceExW(LPCWSTR d, uint64_t* avail, uint64_t* total, uint64_t* freeb) {
    (void)d;
    if (avail) *avail = 16ULL << 30;
    if (total) *total = 32ULL << 30;
    if (freeb) *freeb = 16ULL << 30;
    return TRUE;
}
EXPORT BOOL GetDiskFreeSpaceExA(LPCSTR d, uint64_t* avail, uint64_t* total, uint64_t* freeb) { (void)d; return GetDiskFreeSpaceExW(NULL, avail, total, freeb); }
EXPORT void SetThreadpoolTimer(void* t, void* due, DWORD period, DWORD win) { (void)t; (void)due; (void)period; (void)win; }
EXPORT void WaitForThreadpoolTimerCallbacks(void* t, BOOL cancel) { (void)t; (void)cancel; }
EXPORT void CloseThreadpoolTimer(void* t) { (void)t; }
EXPORT void SetThreadpoolWait(void* w, HANDLE h, void* to) { (void)w; (void)h; (void)to; }
EXPORT void WaitForThreadpoolWaitCallbacks(void* w, BOOL cancel) { (void)w; (void)cancel; }
EXPORT void CloseThreadpoolWait(void* w) { (void)w; }
EXPORT void FlushProcessWriteBuffers(void) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
EXPORT DWORD GetCurrentProcessorNumber(void) { int64_t c = q0(PX_GETCPU); return c < 0 ? 0 : (DWORD)c; }
EXPORT LPSTR GetEnvironmentStrings(void) { return GetEnvironmentStringsA(); }

// --- Stage 74: fibers (marl, which SwiftShader schedules its work with, runs on them) ---------
// A fiber is a stack and the registers the Windows x64 calling convention keeps across calls
// (rbx, rbp, rdi, rsi, r12-r15, xmm6-xmm15, MXCSR, the x87 control word). SwitchToFiber saves
// them on the running fiber's stack and takes up the other's; the TEB's fiber pointer and its
// stack bounds follow (the unwinder reads them).
typedef void (__stdcall *fiber_fn_t)(void*);
typedef struct {
    void* param;                 // GetFiberData reads this first field
    uint64_t rsp;                // where its registers are while it doesn't run
    uint64_t stack_base, stack_limit;
    void* alloc;                 // its stack (NULL: a thread turned into a fiber)
    fiber_fn_t start;
    DWORD flags;
} fiber_t;
#define TEB_FIBER 0x20

__asm__(
    ".globl px_fiber_switch\n"
    "px_fiber_switch:\n"                       // rcx: where to save this rsp, rdx: the new rsp
    "  pushq %rbp\n  pushq %rbx\n  pushq %rdi\n  pushq %rsi\n"
    "  pushq %r12\n  pushq %r13\n  pushq %r14\n  pushq %r15\n"
    "  subq $168, %rsp\n"
    "  movdqu %xmm6, 0(%rsp)\n  movdqu %xmm7, 16(%rsp)\n  movdqu %xmm8, 32(%rsp)\n  movdqu %xmm9, 48(%rsp)\n"
    "  movdqu %xmm10, 64(%rsp)\n  movdqu %xmm11, 80(%rsp)\n  movdqu %xmm12, 96(%rsp)\n  movdqu %xmm13, 112(%rsp)\n"
    "  movdqu %xmm14, 128(%rsp)\n  movdqu %xmm15, 144(%rsp)\n"
    "  stmxcsr 160(%rsp)\n  fnstcw 164(%rsp)\n"
    "  movq %rsp, (%rcx)\n"
    "  movq %rdx, %rsp\n"
    "  ldmxcsr 160(%rsp)\n  fldcw 164(%rsp)\n"
    "  movdqu 0(%rsp), %xmm6\n  movdqu 16(%rsp), %xmm7\n  movdqu 32(%rsp), %xmm8\n  movdqu 48(%rsp), %xmm9\n"
    "  movdqu 64(%rsp), %xmm10\n  movdqu 80(%rsp), %xmm11\n  movdqu 96(%rsp), %xmm12\n  movdqu 112(%rsp), %xmm13\n"
    "  movdqu 128(%rsp), %xmm14\n  movdqu 144(%rsp), %xmm15\n"
    "  addq $168, %rsp\n"
    "  popq %r15\n  popq %r14\n  popq %r13\n  popq %r12\n"
    "  popq %rsi\n  popq %rdi\n  popq %rbx\n  popq %rbp\n"
    "  ret\n");
void px_fiber_switch(uint64_t* save, uint64_t rsp);

static fiber_t* fiber_now(void) { return *(fiber_t**)(pxw_teb() + TEB_FIBER); }

// A new fiber's first instruction: its routine, then the thread ends (as on Windows)
static __attribute__((noreturn)) void fiber_entry(void) {
    fiber_t* f = fiber_now();
    f->start(f->param);
    ExitThread(0);
}

EXPORT LPVOID ConvertThreadToFiberEx(LPVOID param, DWORD flags) {
    if (fiber_now()) { SetLastError(1280); return NULL; }   // ERROR_ALREADY_FIBER
    fiber_t* f = (fiber_t*)PxHeapAlloc(sizeof(fiber_t), 1);
    if (!f) { SetLastError(8); return NULL; }
    f->param = param;
    f->flags = flags;
    f->stack_base = *(uint64_t*)(pxw_teb() + TEB_STACK_BASE);
    f->stack_limit = *(uint64_t*)(pxw_teb() + TEB_STACK_LIMIT);
    *(fiber_t**)(pxw_teb() + TEB_FIBER) = f;
    return f;
}
EXPORT LPVOID ConvertThreadToFiber(LPVOID param) { return ConvertThreadToFiberEx(param, 0); }
EXPORT BOOL ConvertFiberToThread(void) {
    fiber_t* f = fiber_now();
    if (!f) { SetLastError(1287); return FALSE; }            // ERROR_ALREADY_THREAD
    *(fiber_t**)(pxw_teb() + TEB_FIBER) = NULL;
    if (!f->alloc) PxHeapFree(f);
    return TRUE;
}
EXPORT BOOL IsThreadAFiber(void) { return fiber_now() != NULL; }

EXPORT LPVOID CreateFiberEx(SIZE_T commit, SIZE_T reserve, DWORD flags, fiber_fn_t start, LPVOID param) {
    SIZE_T size = reserve > commit ? reserve : commit;
    if (size < 64 * 1024) size = 1024 * 1024;
    size = (size + 0xFFFF) & ~(SIZE_T)0xFFFF;
    fiber_t* f = (fiber_t*)PxHeapAlloc(sizeof(fiber_t), 1);
    uint8_t* stack = (uint8_t*)VirtualAlloc(NULL, size, 0x3000, 4);   // MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE
    if (!f || !stack) { if (f) PxHeapFree(f); SetLastError(8); return NULL; }
    f->param = param;
    f->start = start;
    f->flags = flags;
    f->alloc = stack;
    f->stack_limit = (uint64_t)stack;
    f->stack_base = (uint64_t)stack + size;
    // the first switch pops zeros into the kept registers and returns into fiber_entry,
    // with the stack as right after a call (rsp = 8 mod 16, room above for its home area)
    uint64_t top = (f->stack_base - 64) & ~15ULL;
    uint64_t* p = (uint64_t*)(top - 16);
    p[0] = (uint64_t)fiber_entry;              // the return address
    p[1] = 0;
    uint8_t* regs = (uint8_t*)p - 64 - 168;
    pxw_memset(regs, 0, 64 + 168);
    *(uint32_t*)(regs + 160) = 0x1F80;         // MXCSR as a new thread has it
    *(uint16_t*)(regs + 164) = 0x027F;         // the x87 control word
    f->rsp = (uint64_t)regs;
    return f;
}
EXPORT LPVOID CreateFiber(SIZE_T size, fiber_fn_t start, LPVOID param) { return CreateFiberEx(size, 0, 0, start, param); }

EXPORT void SwitchToFiber(LPVOID to) {
    fiber_t* from = fiber_now();
    fiber_t* f = (fiber_t*)to;
    if (!from || !f || from == f) return;
    uint8_t* teb = pxw_teb();
    *(fiber_t**)(teb + TEB_FIBER) = f;
    *(uint64_t*)(teb + TEB_STACK_BASE) = f->stack_base;
    *(uint64_t*)(teb + TEB_STACK_LIMIT) = f->stack_limit;
    px_fiber_switch(&from->rsp, f->rsp);
}

EXPORT void DeleteFiber(LPVOID fb) {
    fiber_t* f = (fiber_t*)fb;
    if (!f) return;
    if (f == fiber_now()) ExitThread(0);       // as on Windows: deleting the running fiber ends the thread
    if (f->alloc) VirtualFree(f->alloc, 0, 0x8000);    // MEM_RELEASE
    PxHeapFree(f);
}

// --- Stage 74: what marl (SwiftShader's scheduler) asks for besides fibers -----------------------
// Its worker threads: CreateRemoteThreadEx on this process, with an attribute list (the core
// group); Proxima's scheduler places threads itself, so the list is read and set aside.
EXPORT HANDLE CreateRemoteThreadEx(HANDLE proc, void* sa, SIZE_T stack, thread_fn_t fn, LPVOID param,
                                   DWORD flags, void* attrs, DWORD* tid) {
    (void)attrs;
    if (proc && proc != (HANDLE)(intptr_t)-1 && proc != GetCurrentProcess()) { SetLastError(5); return NULL; }   // another process: no
    return CreateThread(sa, stack, fn, param, flags, tid);
}
EXPORT HANDLE CreateRemoteThread(HANDLE proc, void* sa, SIZE_T stack, thread_fn_t fn, LPVOID param, DWORD flags, DWORD* tid) {
    return CreateRemoteThreadEx(proc, sa, stack, fn, param, flags, NULL, tid);
}
// thread names: kept nowhere yet
EXPORT LONG SetThreadDescription(HANDLE t, const WCHAR* name) { (void)t; (void)name; return 0; }
EXPORT LONG GetThreadDescription(HANDLE t, WCHAR** name) {
    (void)t;
    if (!name) return (LONG)0x80070057;
    WCHAR* s = (WCHAR*)PxHeapAlloc(2, 1);
    *name = s;
    return s ? 0 : (LONG)0x8007000E;
}
// one core package, every core its own logical processor (RelationProcessorCore entries, 48 bytes each)
EXPORT BOOL GetLogicalProcessorInformation(void* buf, DWORD* len) {
    int n = (int)q0(PX_NCPU);
    if (n < 1) n = 1;
    if (n > 64) n = 64;
    DWORD need = (DWORD)n * 32;
    if (!len) { SetLastError(87); return FALSE; }
    if (!buf || *len < need) { *len = need; SetLastError(122); return FALSE; }   // ERROR_INSUFFICIENT_BUFFER
    uint8_t* p = (uint8_t*)buf;
    pxw_memset(p, 0, need);
    for (int i = 0; i < n; i++) {
        *(uint64_t*)(p + i * 32) = 1ULL << i;      // ProcessorMask
        *(uint32_t*)(p + i * 32 + 8) = 0;          // RelationProcessorCore
    }
    *len = need;
    return TRUE;
}

// --- Stage 74: the rest of what SwiftShader's vulkan-1.dll imports (most of it comes with
// mingw's static C++ runtime and runs only on paths it never takes on Proxima) -------------
EXPORT BOOL RemoveDirectoryW(LPCWSTR name) {
    char a[260];
    if (!utf8_from_w(name, a, sizeof a)) return fail(ERROR_INVALID_PARAMETER);
    return RemoveDirectoryA(a);
}
EXPORT BOOL ReplaceFileW(LPCWSTR to, LPCWSTR from, LPCWSTR backup, DWORD flags, void* x, void* y) {
    (void)backup; (void)flags; (void)x; (void)y;
    return MoveFileExW(from, to, 1);           // MOVEFILE_REPLACE_EXISTING
}
EXPORT DWORD SearchPathW(LPCWSTR path, LPCWSTR name, LPCWSTR ext, DWORD n, LPWSTR buf, LPWSTR* part) {
    (void)path; (void)name; (void)ext; (void)n; (void)buf; (void)part;
    SetLastError(ERROR_FILE_NOT_FOUND);
    return 0;
}
// %NAME% replaced from the environment; what isn't set stays as written
EXPORT DWORD ExpandEnvironmentStringsW(LPCWSTR src, LPWSTR dst, DWORD n) {
    DWORD o = 0;
    WCHAR val[512];
    for (const WCHAR* s = src; s && *s; ) {
        const WCHAR* e = NULL;
        if (*s == '%') for (const WCHAR* t = s + 1; *t; t++) if (*t == '%') { e = t; break; }
        if (e && e > s + 1 && e - s - 1 < 128) {
            WCHAR name[128];
            int k = 0;
            for (const WCHAR* t = s + 1; t < e; t++) name[k++] = *t;
            name[k] = 0;
            DWORD m = GetEnvironmentVariableW(name, val, 512);
            if (m && m < 512) {
                for (DWORD i = 0; i < m; i++) { if (o < n && dst) dst[o] = val[i]; o++; }
                s = e + 1;
                continue;
            }
        }
        if (o < n && dst) dst[o] = *s;
        o++; s++;
    }
    if (o < n && dst) dst[o] = 0;
    return o + 1;
}
// instruction and data caches are one on x86
EXPORT BOOL FlushInstructionCache(HANDLE p, const void* a, SIZE_T n) { (void)p; (void)a; (void)n; return TRUE; }
EXPORT BOOL GetProcessTimes(HANDLE p, FILETIME* c, FILETIME* e, FILETIME* k, FILETIME* u) {
    (void)p;
    if (c) GetSystemTimeAsFileTime(c);
    if (e) pxw_memset(e, 0, sizeof *e);
    if (k) pxw_memset(k, 0, sizeof *k);
    if (u) pxw_memset(u, 0, sizeof *u);
    return TRUE;
}
EXPORT BOOL GetThreadTimes(HANDLE t, FILETIME* c, FILETIME* e, FILETIME* k, FILETIME* u) { (void)t; return GetProcessTimes(NULL, c, e, k, u); }
EXPORT BOOL GetSystemTimeAdjustment(DWORD* adj, DWORD* inc, BOOL* off) {
    if (adj) *adj = 156250;
    if (inc) *inc = 156250;
    if (off) *off = TRUE;
    return TRUE;
}
EXPORT BOOL SetSystemTime(const SYSTEMTIME* st) { (void)st; SetLastError(5); return FALSE; }   // only the system sets the clock
// Windows 10, as far as version checks go
EXPORT uint64_t VerSetConditionMask(uint64_t mask, DWORD type, BYTE cond) {
    for (int i = 0; i < 8; i++) if (type & (1u << i)) mask |= (uint64_t)(cond & 7) << (i * 3);
    return mask;
}
EXPORT BOOL VerifyVersionInfoW(void* info, DWORD type, uint64_t mask) {
    (void)type; (void)mask;
    // OSVERSIONINFOEXW: size, major, minor, build; anything up to 10.0 passes
    DWORD major = info ? ((DWORD*)info)[1] : 0;
    if (major > 10) { SetLastError(1150); return FALSE; }   // ERROR_OLD_WIN_VERSION
    return TRUE;
}
// shell32 / ole32 pieces
EXPORT void CoTaskMemFree(void* p) { if (p) PxHeapFree(p); }
EXPORT void* CoTaskMemAlloc(SIZE_T n) { return PxHeapAlloc(n, 0); }
EXPORT LONG SHGetKnownFolderPath(const void* id, DWORD flags, HANDLE tok, WCHAR** path) {
    (void)id; (void)flags; (void)tok;
    if (path) *path = NULL;
    return (LONG)0x80070002;                   // not there
}
// The usual split: spaces and tabs between arguments, quotes group, 2n backslashes
// before a quote are n, 2n+1 are n and a quote
EXPORT WCHAR** CommandLineToArgvW(LPCWSTR cmd, int* argc) {
    if (!argc) { SetLastError(87); return NULL; }
    size_t len = 0;
    if (cmd) while (cmd[len]) len++;
    WCHAR** argv = (WCHAR**)PxHeapAlloc((len / 2 + 2) * sizeof(WCHAR*) + (len + 2) * sizeof(WCHAR), 0);
    if (!argv) { SetLastError(8); return NULL; }
    WCHAR* out = (WCHAR*)(argv + len / 2 + 2);
    int n = 0;
    const WCHAR* s = cmd ? cmd : L"";
    while (*s == ' ' || *s == '\t') s++;
    while (*s) {
        argv[n++] = out;
        int quoted = 0;
        while (*s && (quoted || (*s != ' ' && *s != '\t'))) {
            int bs = 0;
            while (*s == '\\') { bs++; s++; }
            if (*s == '"') {
                for (int i = 0; i < bs / 2; i++) *out++ = '\\';
                if (bs & 1) *out++ = '"';
                else if (quoted && s[1] == '"') { *out++ = '"'; s++; }
                else quoted = !quoted;
                s++;
            } else {
                for (int i = 0; i < bs; i++) *out++ = '\\';
            }
            if (*s && *s != '"' && *s != '\\' && (quoted || (*s != ' ' && *s != '\t'))) *out++ = *s++;
        }
        *out++ = 0;
        while (*s == ' ' || *s == '\t') s++;
    }
    argv[n] = NULL;
    *argc = n;
    return argv;
}

// --- Stage 75: what DXVK (dxgi, d3d11, d3d9) imports besides the rest ----------------------------
// a LUID names an adapter for this boot: a counter will do
EXPORT BOOL AllocateLocallyUniqueId(void* luid) {
    static volatile uint64_t next = 0x1000;
    uint64_t v = __atomic_add_fetch(&next, 1, __ATOMIC_RELAXED);
    ((DWORD*)luid)[0] = (DWORD)v;
    ((LONG*)luid)[1] = (LONG)(v >> 32);
    return TRUE;
}
// the registry never changes under a program here
EXPORT LONG RegNotifyChangeKeyValue(HANDLE key, BOOL tree, DWORD filter, HANDLE ev, BOOL async) {
    (void)key; (void)tree; (void)filter; (void)ev; (void)async;
    return 0;
}
