#include <windows.h>
#include <process.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <setjmp.h>
#include <wchar.h>

static CRITICAL_SECTION cs;
static volatile LONG counter;
static long shared;
static DWORD WINAPI worker(LPVOID p) {
    for (int i = 0; i < 100000; i++) {
        InterlockedIncrement(&counter);
        EnterCriticalSection(&cs); shared++; LeaveCriticalSection(&cs);
    }
    return (DWORD)(uintptr_t)p;
}
static unsigned __stdcall worker2(void* p) { Sleep(10); return 42; }
static int cmpint(const void* a, const void* b) { return *(const int*)a - *(const int*)b; }
static jmp_buf jb;
static void jumper(int n) { longjmp(jb, n); }
static __thread int tlsv = 5;
static DWORD WINAPI tlsworker(LPVOID p) { tlsv += (int)(uintptr_t)p; return tlsv; }

int main(int argc, char** argv) {
    int fails = 0;
#define CHECK(c, ...) do { if (c) printf("ok   " __VA_ARGS__); else { printf("FAIL " __VA_ARGS__); fails++; } printf("\n"); } while (0)
    // printf
    char b[256];
    snprintf(b, sizeof b, "%d %5.2f %e %g %x %s %c %I64d %lld %%", -12, 3.14159, 12345.678, 0.0001, 255, "str", 'Z', (long long)1 << 40, -9000000000LL);
    CHECK(!strcmp(b, "-12  3.14 1.234568e+04 0.0001 ff str Z 1099511627776 -9000000000 %"), "printf: %s", b);
    wchar_t wb[64];
    swprintf(wb, 64, L"%ls-%d", L"wide", 7);
    CHECK(!wcscmp(wb, L"wide-7"), "swprintf");
    // strtod, strtol, sscanf
    double d = strtod("2.5e3xyz", NULL);
    CHECK(d == 2500.0, "strtod %f", d);
    CHECK(strtol("-0x1F", NULL, 16) == -31, "strtol");
    int x, y; char w[16]; double f;
    int n = sscanf("12 abc 34 1.5", "%d %15s %d %lf", &x, w, &y, &f);
    CHECK(n == 4 && x == 12 && y == 34 && !strcmp(w, "abc") && f == 1.5, "sscanf %d", n);
    // math
    CHECK(fabs(sin(M_PI / 6) - 0.5) < 1e-12 && fabs(pow(2, 0.5) - sqrt(2)) < 1e-12 && fabs(exp(log(10)) - 10) < 1e-12, "math sin %.15f", sin(M_PI / 6));
    // qsort
    int arr[] = { 5, 3, 9, 1, 7, 2, 8, 6, 4, 0, 15, 11, 13, 12, 14, 10 };
    qsort(arr, 16, sizeof(int), cmpint);
    int sorted = 1; for (int i = 0; i < 16; i++) if (arr[i] != i) sorted = 0;
    CHECK(sorted, "qsort");
    // files
    FILE* fp = fopen("wtest.txt", "w");
    CHECK(fp != NULL, "fopen w");
    if (fp) { for (int i = 0; i < 1000; i++) fprintf(fp, "line %d\n", i); fclose(fp); }
    fp = fopen("wtest.txt", "r");
    int lines = 0; char lb[64];
    if (fp) { while (fgets(lb, sizeof lb, fp)) lines++; fseek(fp, 0, SEEK_END); long sz = ftell(fp); fclose(fp); printf("     file size %ld\n", sz); }
    CHECK(lines == 1000, "fgets %d lines", lines);
    fp = fopen("wtest.bin", "wb");
    char big[100000]; for (int i = 0; i < (int)sizeof big; i++) big[i] = (char)(i * 7);
    if (fp) { fwrite(big, 1, sizeof big, fp); fclose(fp); }
    char back[100000]; memset(back, 0, sizeof back);
    fp = fopen("wtest.bin", "rb");
    size_t got = fp ? fread(back, 1, sizeof back, fp) : 0;
    if (fp) fclose(fp);
    CHECK(got == sizeof big && !memcmp(big, back, sizeof big), "binary file %zu", got);
    CHECK(remove("wtest.bin") == 0, "remove");
    // Win32 files
    HANDLE h = CreateFileA("wtest2.txt", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD wr = 0;
    CHECK(h != INVALID_HANDLE_VALUE && WriteFile(h, "win32", 5, &wr, NULL) && wr == 5, "CreateFile/WriteFile");
    CloseHandle(h);
    CHECK(GetFileAttributesA("wtest2.txt") != INVALID_FILE_ATTRIBUTES, "GetFileAttributes");
    // threads
    InitializeCriticalSection(&cs);
    HANDLE th[4];
    for (int i = 0; i < 4; i++) th[i] = CreateThread(NULL, 0, worker, (LPVOID)(uintptr_t)(i + 1), 0, NULL);
    WaitForMultipleObjects(4, th, TRUE, INFINITE);
    DWORD code = 0; GetExitCodeThread(th[3], &code);
    CHECK(counter == 400000 && shared == 400000 && code == 4, "4 threads counter=%ld shared=%ld code=%lu", counter, shared, code);
    for (int i = 0; i < 4; i++) CloseHandle(th[i]);
    HANDLE t2 = (HANDLE)_beginthreadex(NULL, 0, worker2, NULL, 0, NULL);
    WaitForSingleObject(t2, INFINITE);
    GetExitCodeThread(t2, &code);
    CHECK(code == 42, "_beginthreadex %lu", code);
    // thread-local
    HANDLE t3 = CreateThread(NULL, 0, tlsworker, (LPVOID)10, 0, NULL);
    WaitForSingleObject(t3, INFINITE); GetExitCodeThread(t3, &code);
    CHECK(code == 15 && tlsv == 5, "__thread %lu %d", code, tlsv);
    // events
    HANDLE ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    CHECK(WaitForSingleObject(ev, 20) == WAIT_TIMEOUT, "event timeout");
    SetEvent(ev);
    CHECK(WaitForSingleObject(ev, 0) == WAIT_OBJECT_0, "event set");
    // setjmp
    volatile int jumped = 0;
    int r = setjmp(jb);
    if (!r) { jumped = 1; jumper(3); }
    CHECK(r == 3 && jumped, "setjmp/longjmp %d", r);
    // memory
    void* v = VirtualAlloc(NULL, 1 << 20, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    CHECK(v && ((char*)v)[12345] == 0, "VirtualAlloc");
    if (v) { ((char*)v)[1000] = 1; VirtualFree(v, 0, MEM_RELEASE); }
    char* m = malloc(10 << 20); CHECK(m != NULL, "malloc 10 MB"); if (m) { memset(m, 1, 10 << 20); free(m); }
    // time, env
    time_t now = time(NULL);
    struct tm* tm = gmtime(&now);
    strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S", tm);
    printf("     time %s\n", b);
    CHECK(now > 1700000000, "time");
    LARGE_INTEGER q1, q2, fr; QueryPerformanceFrequency(&fr); QueryPerformanceCounter(&q1); Sleep(50); QueryPerformanceCounter(&q2);
    double ms = (double)(q2.QuadPart - q1.QuadPart) * 1000.0 / fr.QuadPart;
    CHECK(ms > 40 && ms < 200, "Sleep 50 ms took %.1f ms", ms);
    SetEnvironmentVariableA("PXTEST", "hello");
    char eb[32]; GetEnvironmentVariableA("PXTEST", eb, sizeof eb);
    CHECK(!strcmp(eb, "hello"), "environment");
    SYSTEM_INFO si; GetSystemInfo(&si);
    printf("     %lu processors, page %lu\n", si.dwNumberOfProcessors, si.dwPageSize);
    printf("%s: %d failed\n", argv[0], fails);
    return fails;
}
