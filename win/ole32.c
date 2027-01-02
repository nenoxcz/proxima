// Stage 81 (Sound Hop): OLE32.DLL, the part of COM that programs use to
// make Windows' audio objects: CoInitialize(Ex) and CoCreateInstance, which
// finds the class in a short table (there is no registry) and asks that
// DLL's DllGetClassObject for it, plus COM's task memory and PROPVARIANTs.
#include "pxcom.h"

BOOL DllMain(HMODULE m, DWORD why, LPVOID r) { (void)m; (void)why; (void)r; return TRUE; }

static const struct { GUID clsid; const char* dll; } CLASSES[] = {
    { GUIDV(0xBCDE0395, 0xE52F, 0x467C, 0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E), "MMDEVAPI.DLL" },   // MMDeviceEnumerator
    { GUIDV(0x47D4D946, 0x62E8, 0x11CF, 0x93, 0xBC, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00), "DSOUND.DLL" },     // DirectSound
    { GUIDV(0x3901CC3F, 0x84B5, 0x4FA4, 0xBA, 0x35, 0xAA, 0x81, 0x72, 0xB8, 0xA0, 0x9B), "DSOUND.DLL" },     // DirectSound8
};

EXPORT HRESULT CoInitializeEx(void* r, DWORD model) { (void)r; (void)model; return S_OK; }
EXPORT HRESULT CoInitialize(void* r) { (void)r; return S_OK; }
EXPORT void CoUninitialize(void) {}
EXPORT HRESULT OleInitialize(void* r) { (void)r; return S_OK; }
EXPORT void OleUninitialize(void) {}
EXPORT HRESULT CoInitializeSecurity(void* a, LONG b, void* c, void* d, DWORD e, DWORD f, void* g, DWORD h, void* i) {
    (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)g; (void)h; (void)i; return S_OK;
}
EXPORT HRESULT CoSetProxyBlanket(void* p, DWORD a, DWORD b, void* c, DWORD d, DWORD e, void* f, DWORD g) {
    (void)p; (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)g; return S_OK;
}

EXPORT HRESULT CoGetClassObject(REFCLSID clsid, DWORD ctx, void* info, REFIID riid, void** out) {
    (void)ctx; (void)info;
    if (!out) return E_POINTER;
    *out = NULL;
    for (unsigned i = 0; i < sizeof CLASSES / sizeof CLASSES[0]; i++) {
        if (!guid_eq(clsid, &CLASSES[i].clsid)) continue;
        HMODULE m = LoadLibraryA(CLASSES[i].dll);
        if (!m) return REGDB_E_CLASSNOTREG;
        HRESULT (*get)(REFCLSID, REFIID, void**) = (HRESULT (*)(REFCLSID, REFIID, void**))GetProcAddress(m, "DllGetClassObject");
        return get ? get(clsid, riid, out) : REGDB_E_CLASSNOTREG;
    }
    return REGDB_E_CLASSNOTREG;
}
EXPORT HRESULT CoCreateInstance(REFCLSID clsid, void* outer, DWORD ctx, REFIID riid, void** out) {
    if (!out) return E_POINTER;
    *out = NULL;
    if (outer) return CLASS_E_NOAGGREGATION;
    IUnknownX* f = NULL;
    HRESULT hr = CoGetClassObject(clsid, ctx, NULL, &IID_IClassFactory_, (void**)&f);
    if (hr < 0) return hr;
    const IClassFactoryV* v = (const IClassFactoryV*)f->v;
    hr = v->CreateInstance(f, NULL, riid, out);
    v->Release(f);
    return hr;
}
typedef struct { const IID* pIID; void* pItf; HRESULT hr; } MULTI_QI;
EXPORT HRESULT CoCreateInstanceEx(REFCLSID clsid, void* outer, DWORD ctx, void* server, DWORD n, MULTI_QI* r) {
    (void)server;
    if (!n || !r) return E_INVALIDARG;
    IUnknownX* u = NULL;
    HRESULT hr = CoCreateInstance(clsid, outer, ctx, &IID_IUnknown_, (void**)&u);
    for (DWORD i = 0; i < n; i++) {
        r[i].pItf = NULL;
        r[i].hr = hr < 0 ? hr : u->v->QueryInterface(u, r[i].pIID, &r[i].pItf);
    }
    if (u) u->v->Release(u);
    return hr;
}

EXPORT void* CoTaskMemAlloc(SIZE_T n) { return HeapAlloc(GetProcessHeap(), 0, n ? n : 1); }
EXPORT void* CoTaskMemRealloc(void* p, SIZE_T n) { return p ? HeapReAlloc(GetProcessHeap(), 0, p, n ? n : 1) : CoTaskMemAlloc(n); }
EXPORT void CoTaskMemFree(void* p) { cx_free(p); }

// PROPVARIANT: vt, three reserved words, then the value
typedef struct { VARTYPE vt; WORD r1, r2, r3; union { void* p; uint64_t u; struct { DWORD n; void* d; } blob; }; } PROPVARIANT;
#define VT_LPWSTR 31
#define VT_LPSTR  30
#define VT_BLOB   65
#define VT_CLSID  72
EXPORT HRESULT PropVariantClear(PROPVARIANT* v) {
    if (!v) return E_INVALIDARG;
    if (v->vt == VT_LPWSTR || v->vt == VT_LPSTR || v->vt == VT_CLSID) CoTaskMemFree(v->p);
    else if (v->vt == VT_BLOB) CoTaskMemFree(v->blob.d);
    pxw_memset(v, 0, sizeof *v);
    return S_OK;
}
EXPORT HRESULT PropVariantCopy(PROPVARIANT* d, const PROPVARIANT* s) {
    pxw_memcpy(d, s, sizeof *d);
    if (s->vt == VT_LPWSTR && s->p) {
        size_t n = (pxw_wcslen(s->p) + 1) * 2;
        d->p = CoTaskMemAlloc(n);
        if (!d->p) return E_OUTOFMEMORY;
        pxw_memcpy(d->p, s->p, n);
    } else if (s->vt == VT_BLOB || s->vt == VT_CLSID || s->vt == VT_LPSTR) { d->vt = 0; d->u = 0; }
    return S_OK;
}

EXPORT HRESULT CoCreateGuid(GUID* g) {
    if (!g) return E_INVALIDARG;
    int64_t t;
    QueryPerformanceCounter(&t);
    uint64_t x = (uint64_t)t * 0x9E3779B97F4A7C15ull, y = x ^ (x >> 29) ^ (uint64_t)(uintptr_t)g;
    y *= 0xBF58476D1CE4E5B9ull;
    pxw_memcpy(g, &x, 8); pxw_memcpy((uint8_t*)g + 8, &y, 8);
    g->d3 = (uint16_t)((g->d3 & 0x0FFF) | 0x4000);
    g->d4[0] = (uint8_t)((g->d4[0] & 0x3F) | 0x80);
    return S_OK;
}
EXPORT int StringFromGUID2(const GUID* g, WCHAR* s, int cap) {
    static const char hx[] = "0123456789ABCDEF";
    if (!g || !s || cap < 39) return 0;
    uint8_t b[16];
    uint32_t d1 = g->d1; uint16_t d2 = g->d2, d3 = g->d3;
    for (int i = 0; i < 4; i++) b[i] = (uint8_t)(d1 >> (24 - 8 * i));
    b[4] = (uint8_t)(d2 >> 8); b[5] = (uint8_t)d2; b[6] = (uint8_t)(d3 >> 8); b[7] = (uint8_t)d3;
    pxw_memcpy(b + 8, g->d4, 8);
    int k = 0;
    s[k++] = '{';
    for (int i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10) s[k++] = '-';
        s[k++] = (WCHAR)hx[b[i] >> 4]; s[k++] = (WCHAR)hx[b[i] & 15];
    }
    s[k++] = '}'; s[k] = 0;
    return k + 1;
}
