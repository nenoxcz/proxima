// Proxima (stage 67): the start-up code that the Visual C++ runtime links into
// every DLL (its static part), for Proxima's msvcp140 build: C and C++
// initializers (.CRT$XI*, .CRT$XC*), the TLS directory, then DllMain.
// Written for Proxima from the documented MSVC sections.
#include <stdint.h>

typedef int (__cdecl* _PIFV)(void);
typedef void (__cdecl* _PVFV)(void);
typedef void (__stdcall* tls_cb)(void*, unsigned long, void*);

#pragma section(".CRT$XIA", long, read)
#pragma section(".CRT$XIZ", long, read)
#pragma section(".CRT$XCA", long, read)
#pragma section(".CRT$XCZ", long, read)
#pragma section(".CRT$XLA", long, read)
#pragma section(".CRT$XLZ", long, read)
__declspec(allocate(".CRT$XIA")) _PIFV __xi_a[] = {0};
__declspec(allocate(".CRT$XIZ")) _PIFV __xi_z[] = {0};
__declspec(allocate(".CRT$XCA")) _PVFV __xc_a[] = {0};
__declspec(allocate(".CRT$XCZ")) _PVFV __xc_z[] = {0};
__declspec(allocate(".CRT$XLA")) tls_cb __xl_a = 0;
__declspec(allocate(".CRT$XLZ")) tls_cb __xl_z = 0;

// Thread-local storage: the loader gives this module an index and each thread a copy of .tls
unsigned int _tls_index = 0;
#pragma section(".tls", long, read, write)
#pragma section(".tls$ZZZ", long, read, write)
__declspec(allocate(".tls")) char _tls_start = 0;
__declspec(allocate(".tls$ZZZ")) char _tls_end = 0;
typedef struct {
    uint64_t StartAddressOfRawData, EndAddressOfRawData, AddressOfIndex, AddressOfCallBacks;
    uint32_t SizeOfZeroFill, Characteristics;
} tls_dir_t;
const tls_dir_t _tls_used = {
    (uint64_t)&_tls_start, (uint64_t)&_tls_end, (uint64_t)&_tls_index, (uint64_t)(&__xl_a + 1), 0, 0
};

int _fltused = 0x9875;

int __stdcall DllMain(void* h, unsigned long reason, void* reserved);

int __stdcall _DllMainCRTStartup(void* h, unsigned long reason, void* reserved) {
    if (reason == 1) {
        for (_PIFV* p = __xi_a; p < __xi_z; p++)
            if (*p && (*p)() != 0) return 0;
        for (_PVFV* p = __xc_a; p < __xc_z; p++)
            if (*p) (*p)();
    }
    return DllMain(h, reason, reserved);
}

// type_info's vftable: every RTTI type descriptor points at it (MSVC puts it in each
// module); its one slot is the (never called) destructor
static void* __cdecl ti_dtor(void* p, unsigned f) { (void)f; return p; }
const void* const px_type_info_vft[2] = { 0, (const void*)ti_dtor };
__asm__(".globl \"??_7type_info@@6B@\"\n\t.set \"??_7type_info@@6B@\", px_type_info_vft+8\n");
