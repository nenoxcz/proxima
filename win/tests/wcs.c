#include <windows.h>
#include <stdio.h>
static CRITICAL_SECTION cs; static volatile LONG counter; static long shared;
static SRWLOCK srw = SRWLOCK_INIT;
static int mode;
static DWORD WINAPI worker(LPVOID p) {
    for (int i = 0; i < 100000; i++) {
        if (mode == 0) InterlockedIncrement(&counter);
        else if (mode == 1) { EnterCriticalSection(&cs); shared++; LeaveCriticalSection(&cs); }
        else { AcquireSRWLockExclusive(&srw); shared++; ReleaseSRWLockExclusive(&srw); }
    }
    return 0;
}
int main(void) {
    InitializeCriticalSection(&cs);
    LARGE_INTEGER f, a, b; QueryPerformanceFrequency(&f);
    const char* names[3] = { "interlocked", "critical section", "SRW lock" };
    for (mode = 0; mode < 3; mode++) {
        shared = 0; counter = 0;
        QueryPerformanceCounter(&a);
        HANDLE th[4];
        for (int i = 0; i < 4; i++) th[i] = CreateThread(NULL, 0, worker, NULL, 0, NULL);
        WaitForMultipleObjects(4, th, TRUE, INFINITE);
        QueryPerformanceCounter(&b);
        printf("%s: 4 threads x 100000 in %.1f ms (%ld %ld)\n", names[mode], (b.QuadPart - a.QuadPart) * 1000.0 / f.QuadPart, counter, shared);
        for (int i = 0; i < 4; i++) CloseHandle(th[i]);
    }
    DWORD t0 = GetTickCount(); for (int i = 0; i < 1000000; i++) GetCurrentThreadId(); printf("GetCurrentThreadId x1e6: %lu ms\n", GetTickCount() - t0);
    return 0;
}
