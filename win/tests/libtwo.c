// Stage 67 test library: loaded while dlltest.exe runs (LoadLibrary); it imports libone
#include <windows.h>
#include <stdio.h>
__declspec(dllimport) int one_add(int a, int b);
__declspec(dllexport) int two_mul(int a, int b) { return one_add(a * b, 0); }
BOOL WINAPI DllMain(HINSTANCE h, DWORD why, LPVOID r) {
    (void)h; (void)r;
    if (why == DLL_PROCESS_ATTACH) printf("libtwo: started\n");
    return TRUE;
}
