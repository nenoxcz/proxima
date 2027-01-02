// Stage 81 (Sound Hop): what Proxima's COM libraries share (OLE32, MMDEVAPI,
// XAUDIO2, DSOUND): GUIDs, HRESULTs, IUnknown, and the few KERNEL32 calls
// they use. Interfaces are written as C structs of function pointers in the
// order Windows' own headers give them (the documented vtable layout).
#ifndef PXCOM_H
#define PXCOM_H
#include "pxw.h"

typedef int32_t HRESULT;
typedef struct { uint32_t d1; uint16_t d2, d3; uint8_t d4[8]; } GUID;
typedef GUID IID, CLSID;
typedef const GUID* REFIID;
typedef const GUID* REFCLSID;
typedef uint16_t VARTYPE;
typedef float FLOAT;

#define S_OK           ((HRESULT)0)
#define S_FALSE        ((HRESULT)1)
#define E_NOTIMPL      ((HRESULT)0x80004001)
#define E_NOINTERFACE  ((HRESULT)0x80004002)
#define E_POINTER      ((HRESULT)0x80004003)
#define E_FAIL         ((HRESULT)0x80004005)
#define E_OUTOFMEMORY  ((HRESULT)0x8007000E)
#define E_INVALIDARG   ((HRESULT)0x80070057)
#define CLASS_E_CLASSNOTAVAILABLE ((HRESULT)0x80040111)
#define REGDB_E_CLASSNOTREG       ((HRESULT)0x80040154)
#define CLASS_E_NOAGGREGATION     ((HRESULT)0x80040110)
#define RPC_E_CHANGED_MODE        ((HRESULT)0x80010106)

#define GUIDV(a, b, c, d0, d1, d2, d3, d4, d5, d6, d7) { a, b, c, { d0, d1, d2, d3, d4, d5, d6, d7 } }
static inline int guid_eq(const GUID* a, const GUID* b) { return a && b && !pxw_memcmp(a, b, sizeof *a); }
static const GUID IID_IUnknown_ = GUIDV(0x00000000, 0x0000, 0x0000, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46);
static const GUID IID_IClassFactory_ = GUIDV(0x00000001, 0x0000, 0x0000, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46);

typedef struct IUnknownV {
    HRESULT (*QueryInterface)(void* self, REFIID riid, void** out);
    uint32_t (*AddRef)(void* self);
    uint32_t (*Release)(void* self);
} IUnknownV;
typedef struct { const IUnknownV* v; } IUnknownX;

typedef struct IClassFactoryV {
    HRESULT (*QueryInterface)(void* self, REFIID riid, void** out);
    uint32_t (*AddRef)(void* self);
    uint32_t (*Release)(void* self);
    HRESULT (*CreateInstance)(void* self, void* outer, REFIID riid, void** out);
    HRESULT (*LockServer)(void* self, BOOL lock);
} IClassFactoryV;

// the audio formats programs hand over
typedef struct {
    WORD wFormatTag, nChannels;
    DWORD nSamplesPerSec, nAvgBytesPerSec;
    WORD nBlockAlign, wBitsPerSample, cbSize;
} __attribute__((packed)) WAVEFORMATEX;
typedef struct {
    WAVEFORMATEX Format;
    WORD wValidBitsPerSample;
    DWORD dwChannelMask;
    GUID SubFormat;
} __attribute__((packed)) WAVEFORMATEXTENSIBLE;
#define WAVE_FORMAT_PCM        1
#define WAVE_FORMAT_IEEE_FLOAT 3
#define WAVE_FORMAT_EXTENSIBLE 0xFFFE
static const GUID KSDATAFORMAT_SUBTYPE_PCM_ = GUIDV(0x00000001, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71);
static const GUID KSDATAFORMAT_SUBTYPE_IEEE_FLOAT_ = GUIDV(0x00000003, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71);

// KERNEL32
__declspec(dllimport) HANDLE GetProcessHeap(void);
__declspec(dllimport) void* HeapAlloc(HANDLE h, DWORD flags, SIZE_T n);
__declspec(dllimport) void* HeapReAlloc(HANDLE h, DWORD flags, void* p, SIZE_T n);
__declspec(dllimport) BOOL HeapFree(HANDLE h, DWORD flags, void* p);
__declspec(dllimport) HANDLE CreateThread(void* sa, SIZE_T stack, DWORD (*fn)(void*), void* param, DWORD flags, DWORD* tid);
__declspec(dllimport) HANDLE CreateEventW(void* sa, BOOL manual, BOOL initial, const WCHAR* name);
__declspec(dllimport) BOOL SetEvent(HANDLE h);
__declspec(dllimport) BOOL CloseHandle(HANDLE h);
__declspec(dllimport) DWORD WaitForSingleObject(HANDLE h, DWORD ms);
__declspec(dllimport) void Sleep(DWORD ms);
__declspec(dllimport) HMODULE LoadLibraryA(const char* name);
__declspec(dllimport) void* GetProcAddress(HMODULE m, const char* name);
__declspec(dllimport) BOOL QueryPerformanceCounter(int64_t* c);
__declspec(dllimport) BOOL QueryPerformanceFrequency(int64_t* f);
__declspec(dllimport) BOOL SetThreadPriority(HANDLE t, int pri);
#define HEAP_ZERO_MEMORY 0x8
static inline void* cx_alloc(size_t n) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n); }
static inline void cx_free(void* p) { if (p) HeapFree(GetProcessHeap(), 0, p); }

// a lock that spins, then sleeps a little (the engines hold it briefly)
static inline void cx_lock(volatile int* l) {
    int n = 0;
    while (__atomic_exchange_n(l, 1, __ATOMIC_ACQUIRE)) { if (++n > 200) { Sleep(0); n = 0; } else __asm__ volatile("pause"); }
}
static inline void cx_unlock(volatile int* l) { __atomic_store_n(l, 0, __ATOMIC_RELEASE); }
#endif
