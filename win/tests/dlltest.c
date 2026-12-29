// Stage 67: libraries beside the program, at start and with LoadLibrary
#include <windows.h>
#include <stdio.h>
__declspec(dllimport) int one_add(int a, int b);
static int fails;
static void check(int ok, const char* what) { printf("%s %s\n", ok ? "ok  " : "FAIL", what); if (!ok) fails++; }
int main(void) {
    check(one_add(2, 3) == 1005, "import from libone.dll (started first)");
    HMODULE two = LoadLibraryA("libtwo.dll");
    check(two != NULL, "LoadLibrary libtwo.dll");
    int (*mul)(int, int) = two ? (int (*)(int, int))GetProcAddress(two, "two_mul") : NULL;
    check(mul && mul(6, 7) == 1042, "GetProcAddress two_mul, which calls libone");
    check(LoadLibraryA("LIBTWO.DLL") == two, "loading it again gives the same module");
    char path[MAX_PATH];
    DWORD n = two ? GetModuleFileNameA(two, path, sizeof path) : 0;
    printf("     libtwo is %s\n", n ? path : "?");
    check(n > 0 && strstr(path, "libtwo.dll") != NULL, "GetModuleFileName of it");
    check(LoadLibraryA("nothere.dll") == NULL && GetLastError() == ERROR_MOD_NOT_FOUND, "a missing library: NULL");
    check(LoadLibraryA("kernel32.dll") == GetModuleHandleA("KERNEL32.DLL"), "kernel32 is the one loaded");
    HMODULE self = NULL;
    check(GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCSTR)(void*)&one_add, &self) && self, "module of an address");
    printf("dlltest: %d failed\n", fails);
    return fails;
}
