// Stage 67 test library: loaded at start because dlltest.exe imports it
#include <windows.h>
#include <stdio.h>
static int started;
__declspec(dllexport) int one_add(int a, int b) { return a + b + started; }
BOOL WINAPI DllMain(HINSTANCE h, DWORD why, LPVOID r) {
    (void)h; (void)r;
    if (why == DLL_PROCESS_ATTACH) { started = 1000; printf("libone: started\n"); }
    return TRUE;
}
