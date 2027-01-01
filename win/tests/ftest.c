// Stage 74: fibers (CreateFiberEx, SwitchToFiber), as marl (SwiftShader's scheduler) uses them.
// Prints "FTEST done, failures N of M"; the exit code is N.
#include <windows.h>
#include <stdio.h>

static int fails, checks;
static void check(int ok, const char* what) { checks++; if (!ok) { fails++; printf("FTEST FAIL %s\n", what); } }

static LPVOID main_fiber, a, b;
static int trail[16], nt;
static volatile double keep;

static void WINAPI fa(LPVOID p) {
    check(GetFiberData() == p, "GetFiberData in the new fiber");
    for (int i = 0; i < 3; i++) { trail[nt++] = 10 + i; SwitchToFiber(b); }
    SwitchToFiber(main_fiber);
}
static void WINAPI fb(LPVOID p) {
    (void)p;
    double x = 1.5;                       // kept in a register across switches
    for (int i = 0; i < 3; i++) { trail[nt++] = 20 + i; x *= 2; SwitchToFiber(a); }
    keep = x;
    SwitchToFiber(main_fiber);
}

int main(void) {
    main_fiber = ConvertThreadToFiber((LPVOID)0x1234);
    check(main_fiber != NULL, "ConvertThreadToFiber");
    check(GetFiberData() == (LPVOID)0x1234, "GetFiberData");
    a = CreateFiberEx(0, 256 * 1024, 0, fa, (LPVOID)0x77);
    b = CreateFiber(0, fb, NULL);
    check(a && b, "CreateFiber");
    double mine = 3.25;
    SwitchToFiber(a);
    check(GetCurrentFiber() == main_fiber, "back on the thread's fiber");
    int want[] = { 10, 20, 11, 21, 12, 22 };
    int same = nt == 6;
    for (int i = 0; i < 6 && same; i++) same = trail[i] == want[i];
    check(same, "fibers take turns");
    SwitchToFiber(b);                     // fb finishes its loop
    check(keep == 12.0, "a fiber's registers survive switches");
    check(mine == 3.25, "the thread's own registers survive");
    DeleteFiber(a);
    DeleteFiber(b);
    check(ConvertFiberToThread(), "ConvertFiberToThread");
    printf("FTEST done, failures %d of %d\n", fails, checks);
    return fails;
}
