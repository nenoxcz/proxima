// Stage 81 (Sound Hop): MMDEVAPI.DLL, Windows' audio devices and WASAPI
// (IMMDeviceEnumerator, IMMDevice, IAudioClient 1 to 3, IAudioRenderClient,
// IAudioClock, ISimpleAudioVolume, IAudioStreamVolume), the way most games
// and their sound engines (FMOD, Wwise, SDL, XAudio2 on Windows) reach the
// speakers. There is one playback device, "Proxima Speakers", and no
// recording device. Shared mode only: each stream converts what it is given
// into the 48 kHz stereo ring the desktop mixes (win/pxaudio.h).
#include "pxaudio.h"

BOOL DllMain(HMODULE m, DWORD why, LPVOID r) { (void)m; (void)why; (void)r; return TRUE; }

__declspec(dllimport) void* CoTaskMemAlloc(SIZE_T n);

typedef int64_t REFERENCE_TIME;   // 100 ns
#define AUDCLNT_E_NOT_INITIALIZED      ((HRESULT)0x88890001)
#define AUDCLNT_E_ALREADY_INITIALIZED  ((HRESULT)0x88890002)
#define AUDCLNT_E_WRONG_ENDPOINT_TYPE  ((HRESULT)0x88890003)
#define AUDCLNT_E_NOT_STOPPED          ((HRESULT)0x88890005)
#define AUDCLNT_E_BUFFER_TOO_LARGE     ((HRESULT)0x88890006)
#define AUDCLNT_E_OUT_OF_ORDER         ((HRESULT)0x88890007)
#define AUDCLNT_E_UNSUPPORTED_FORMAT   ((HRESULT)0x88890008)
#define AUDCLNT_E_INVALID_SIZE         ((HRESULT)0x88890009)
#define AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED ((HRESULT)0x8889000E)
#define AUDCLNT_E_EVENTHANDLE_NOT_SET  ((HRESULT)0x88890014)
#define AUDCLNT_S_BUFFER_EMPTY         ((HRESULT)0x08890001)
#define E_NOTFOUND                     ((HRESULT)0x80070490)
#define AUDCLNT_STREAMFLAGS_EVENTCALLBACK 0x00040000
#define AUDCLNT_BUFFERFLAGS_SILENT 0x2
#define DEVICE_STATE_ACTIVE 1

static const GUID IID_IMMDeviceEnumerator = GUIDV(0xA95664D2, 0x9614, 0x4F35, 0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6);
static const GUID IID_IMMDeviceCollection = GUIDV(0x0BD7A1BE, 0x7A1A, 0x44DB, 0x83, 0x97, 0xCC, 0x53, 0x92, 0x38, 0x7B, 0x5E);
static const GUID IID_IMMDevice = GUIDV(0xD666063F, 0x1587, 0x4E43, 0x81, 0xF1, 0xB9, 0x48, 0xE8, 0x07, 0x36, 0x3F);
static const GUID IID_IMMEndpoint = GUIDV(0x1BE09788, 0x6894, 0x4089, 0x85, 0x86, 0x9A, 0x2A, 0x6C, 0x26, 0x5A, 0xC5);
static const GUID IID_IPropertyStore = GUIDV(0x886d8eeb, 0x8cf2, 0x4446, 0x8d, 0x02, 0xcd, 0xba, 0x1d, 0xbd, 0xcf, 0x99);
static const GUID IID_IAudioClient = GUIDV(0x1CB9AD4C, 0xDBFA, 0x4c32, 0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2);
static const GUID IID_IAudioClient2 = GUIDV(0x726778CD, 0xF60A, 0x4eda, 0x82, 0xDE, 0xE4, 0x76, 0x10, 0xCD, 0x78, 0xAA);
static const GUID IID_IAudioClient3 = GUIDV(0x7ED4EE07, 0x8E67, 0x4CD4, 0x8C, 0x1A, 0x2B, 0x7A, 0x59, 0x87, 0xAD, 0x42);
static const GUID IID_IAudioRenderClient = GUIDV(0xF294ACFC, 0x3146, 0x4483, 0xA7, 0xBF, 0xAD, 0xDC, 0xA7, 0xC2, 0x60, 0xE2);
static const GUID IID_IAudioClock = GUIDV(0xCD63314F, 0x3FBA, 0x4a1b, 0x81, 0x2C, 0xEF, 0x96, 0x35, 0x87, 0x28, 0xE7);
static const GUID IID_ISimpleAudioVolume = GUIDV(0x87CE5498, 0x68D6, 0x44E5, 0x92, 0x15, 0x6D, 0xA4, 0x7E, 0xF8, 0x83, 0xD8);
static const GUID IID_IAudioStreamVolume = GUIDV(0x93014887, 0x242D, 0x4068, 0x8A, 0x15, 0xCF, 0x5E, 0x93, 0xB9, 0x0F, 0xE3);
static const GUID CLSID_MMDeviceEnumerator = GUIDV(0xBCDE0395, 0xE52F, 0x467C, 0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E);
// property keys: a GUID and a number
typedef struct { GUID fmtid; DWORD pid; } PROPERTYKEY;
static const GUID FMTID_Device = GUIDV(0xa45c254e, 0xdf1c, 0x4efd, 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0);
static const GUID FMTID_DeviceInterface = GUIDV(0x026e516e, 0xb814, 0x414b, 0x83, 0xcd, 0x85, 0x6d, 0x6f, 0xef, 0x48, 0x22);
static const GUID FMTID_AudioEngine = GUIDV(0xf19f064d, 0x082c, 0x4e27, 0xbc, 0x73, 0x68, 0x82, 0xa1, 0xbb, 0x8e, 0x4c);
typedef struct { VARTYPE vt; WORD r1, r2, r3; union { void* p; uint64_t u; struct { DWORD n; void* d; } blob; }; } PROPVARIANT;

static const WCHAR DEV_ID[] = { '{','0','.','0','.','0','.','0','0','0','0','0','0','0','0','}','.','{','p','x','-','s','p','k','}',0 };
static const WCHAR DEV_NAME[] = { 'P','r','o','x','i','m','a',' ','S','p','e','a','k','e','r','s',0 };

static WCHAR* wdup(const WCHAR* s) {
    size_t n = (pxw_wcslen(s) + 1) * 2;
    WCHAR* d = (WCHAR*)CoTaskMemAlloc(n);
    if (d) pxw_memcpy(d, s, n);
    return d;
}
// the device's own format: 48 kHz stereo float, as Windows' shared mode usually is
static void mix_format(WAVEFORMATEXTENSIBLE* x) {
    pxw_memset(x, 0, sizeof *x);
    x->Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE; x->Format.nChannels = 2; x->Format.nSamplesPerSec = 48000;
    x->Format.wBitsPerSample = 32; x->Format.nBlockAlign = 8; x->Format.nAvgBytesPerSec = 48000 * 8; x->Format.cbSize = 22;
    x->wValidBitsPerSample = 32; x->dwChannelMask = 3; x->SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT_;
}

// --- the stream ------------------------------------------------------------------------
typedef struct client client_t;
typedef struct { const void* v; client_t* c; } sub_t;   // its services share its life
struct client {
    const void* v;
    volatile uint32_t refs;
    sub_t render, clock, svol, stvol;
    volatile int lk;
    int init, started, evmode;
    pxfmt_t f;
    WAVEFORMATEX wf;
    uint32_t bufn;            // the buffer, in the program's frames
    uint8_t* stage;           // GetBuffer's memory
    uint32_t pending;         // frames GetBuffer gave out
    pxrs_t rs;
    pxau_t au;
    uint32_t base;            // the ring's read count when the stream (re)started at 0
    uint64_t written;         // the program's frames taken so far (since the last reset)
    float vol, chvol[8];
    int mute;
    HANDLE ev, th;
    volatile int quit;
};

static uint32_t c_fill(client_t* c) {
    uint32_t f48 = pxau_fill(&c->au);
    return (uint32_t)(((uint64_t)f48 * c->f.rate + PXAU_RATE - 1) / PXAU_RATE);
}
static DWORD ticker(void* p) {
    client_t* c = (client_t*)p;
    while (!c->quit) {
        Sleep(5);
        if (c->started && c->ev && c_fill(c) + c->bufn / 4 <= c->bufn) SetEvent(c->ev);
    }
    return 0;
}

#define SELF client_t* c = (client_t*)self
static HRESULT c_qi(void* self, REFIID r, void** o);
static uint32_t c_addref(void* self) { SELF; return __atomic_add_fetch(&c->refs, 1, __ATOMIC_ACQ_REL); }
static uint32_t c_release(void* self) {
    SELF;
    uint32_t n = __atomic_sub_fetch(&c->refs, 1, __ATOMIC_ACQ_REL);
    if (!n) {
        c->quit = 1;
        if (c->th) { WaitForSingleObject(c->th, 200); CloseHandle(c->th); }
        pxau_close(&c->au);
        cx_free(c->stage);
        cx_free(c);
    }
    return n;
}
static HRESULT c_initialize(void* self, int mode, DWORD flags, REFERENCE_TIME dur, REFERENCE_TIME per, const WAVEFORMATEX* fmt, const GUID* session) {
    SELF; (void)per; (void)session;
    if (c->init) return AUDCLNT_E_ALREADY_INITIALIZED;
    if (mode != 0) return AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED;
    if (!fmt) return E_POINTER;
    if (!pxfmt_of(fmt, &c->f)) return AUDCLNT_E_UNSUPPORTED_FORMAT;
    pxw_memcpy(&c->wf, fmt, sizeof c->wf);
    if (dur < 300000) dur = 300000;                       // at least 30 ms
    if (dur > 5000000) dur = 5000000;                     // at most half a second
    c->bufn = (uint32_t)((dur * c->f.rate + 9999999) / 10000000);
    c->stage = (uint8_t*)cx_alloc((size_t)c->bufn * pxfmt_bytes(&c->f));
    if (!c->stage) return E_OUTOFMEMORY;
    if (!pxau_open(&c->au, "wasapi")) return E_OUTOFMEMORY;
    pxrs_init(&c->rs, c->f.rate);
    c->evmode = (flags & AUDCLNT_STREAMFLAGS_EVENTCALLBACK) != 0;
    c->init = 1;
    c->th = CreateThread(NULL, 0, ticker, c, 0, NULL);
    return S_OK;
}
static HRESULT c_getbuffersize(void* self, uint32_t* n) { SELF; if (!n) return E_POINTER; if (!c->init) return AUDCLNT_E_NOT_INITIALIZED; *n = c->bufn; return S_OK; }
static HRESULT c_latency(void* self, REFERENCE_TIME* t) { SELF; if (!t) return E_POINTER; if (!c->init) return AUDCLNT_E_NOT_INITIALIZED; *t = 100000; return S_OK; }
static HRESULT c_padding(void* self, uint32_t* n) {
    SELF;
    if (!n) return E_POINTER;
    if (!c->init) return AUDCLNT_E_NOT_INITIALIZED;
    uint32_t f = c_fill(c);
    *n = f > c->bufn ? c->bufn : f;
    return S_OK;
}
static HRESULT c_supported(void* self, int mode, const WAVEFORMATEX* fmt, WAVEFORMATEX** closest) {
    (void)self;
    if (closest) *closest = NULL;
    if (!fmt) return E_POINTER;
    if (mode != 0) return AUDCLNT_E_UNSUPPORTED_FORMAT;
    pxfmt_t f;
    return pxfmt_of(fmt, &f) ? S_OK : AUDCLNT_E_UNSUPPORTED_FORMAT;
}
static HRESULT c_mixformat(void* self, WAVEFORMATEX** out) {
    (void)self;
    if (!out) return E_POINTER;
    WAVEFORMATEXTENSIBLE* x = (WAVEFORMATEXTENSIBLE*)CoTaskMemAlloc(sizeof *x);
    if (!x) return E_OUTOFMEMORY;
    mix_format(x);
    *out = &x->Format;
    return S_OK;
}
static HRESULT c_period(void* self, REFERENCE_TIME* def, REFERENCE_TIME* min) { (void)self; if (def) *def = 100000; if (min) *min = 30000; return S_OK; }
static HRESULT c_start(void* self) {
    SELF;
    if (!c->init) return AUDCLNT_E_NOT_INITIALIZED;
    if (c->started) return AUDCLNT_E_NOT_STOPPED;
    if (c->evmode && !c->ev) return AUDCLNT_E_EVENTHANDLE_NOT_SET;
    c->started = 1;
    pxau_play(&c->au, 1);
    if (c->ev) SetEvent(c->ev);
    return S_OK;
}
static HRESULT c_stop(void* self) { SELF; if (!c->init) return AUDCLNT_E_NOT_INITIALIZED; if (!c->started) return S_FALSE; c->started = 0; pxau_play(&c->au, 0); return S_OK; }
static HRESULT c_reset(void* self) {
    SELF;
    if (!c->init) return AUDCLNT_E_NOT_INITIALIZED;
    if (c->started) return AUDCLNT_E_NOT_STOPPED;
    pxau_flush(&c->au);
    c->base = pxau_played(&c->au);
    c->written = 0;
    pxrs_init(&c->rs, c->f.rate);
    return S_OK;
}
static HRESULT c_setevent(void* self, HANDLE h) { SELF; if (!c->init) return AUDCLNT_E_NOT_INITIALIZED; c->ev = h; return S_OK; }
static HRESULT c_service(void* self, REFIID r, void** o) {
    SELF;
    if (!o) return E_POINTER;
    *o = NULL;
    if (!c->init) return AUDCLNT_E_NOT_INITIALIZED;
    sub_t* s = guid_eq(r, &IID_IAudioRenderClient) ? &c->render : guid_eq(r, &IID_IAudioClock) ? &c->clock
             : guid_eq(r, &IID_ISimpleAudioVolume) ? &c->svol : guid_eq(r, &IID_IAudioStreamVolume) ? &c->stvol : NULL;
    if (!s) return E_NOINTERFACE;
    c_addref(c);
    *o = s;
    return S_OK;
}
static HRESULT c_offload(void* self, int cat, BOOL* b) { (void)self; (void)cat; if (b) *b = FALSE; return S_OK; }
static HRESULT c_props(void* self, const void* p) { (void)self; (void)p; return S_OK; }
static HRESULT c_limits(void* self, const WAVEFORMATEX* f, BOOL ev, REFERENCE_TIME* mn, REFERENCE_TIME* mx) { (void)self; (void)f; (void)ev; if (mn) *mn = 300000; if (mx) *mx = 5000000; return S_OK; }
static HRESULT c_engper(void* self, const WAVEFORMATEX* f, uint32_t* def, uint32_t* fund, uint32_t* mn, uint32_t* mx) {
    (void)self;
    uint32_t r = f ? f->nSamplesPerSec : 48000, p = r / 100;
    if (def) *def = p; if (fund) *fund = p; if (mn) *mn = p; if (mx) *mx = p;
    return S_OK;
}
static HRESULT c_curper(void* self, WAVEFORMATEX** f, uint32_t* per) { if (per) *per = 480; return f ? c_mixformat(self, f) : S_OK; }
static HRESULT c_initshared(void* self, DWORD flags, uint32_t per, const WAVEFORMATEX* f, const GUID* s) { (void)per; return c_initialize(self, 0, flags, 0, 0, f, s); }
static const struct {
    void* qi; void* ar; void* rl;
    void* init; void* bufsize; void* lat; void* pad; void* sup; void* mix; void* per; void* start; void* stop; void* reset; void* setev; void* svc;
    void* offload; void* props; void* limits;
    void* engper; void* curper; void* initsh;
} CLIENT_V = { c_qi, c_addref, c_release, c_initialize, c_getbuffersize, c_latency, c_padding, c_supported, c_mixformat, c_period,
               c_start, c_stop, c_reset, c_setevent, c_service, c_offload, c_props, c_limits, c_engper, c_curper, c_initshared };
static HRESULT c_qi(void* self, REFIID r, void** o) {
    if (!o) return E_POINTER;
    if (guid_eq(r, &IID_IUnknown_) || guid_eq(r, &IID_IAudioClient) || guid_eq(r, &IID_IAudioClient2) || guid_eq(r, &IID_IAudioClient3)) {
        c_addref(self); *o = self; return S_OK;
    }
    *o = NULL;
    return E_NOINTERFACE;
}

// services: each starts with its vtable and points back at the stream
#define SUB client_t* c = ((sub_t*)self)->c
static HRESULT s_qi(void* self, REFIID r, void** o) {
    if (!o) return E_POINTER;
    if (guid_eq(r, &IID_IUnknown_)) { SUB; c_addref(c); *o = self; return S_OK; }
    SUB; return c_service(c, r, o);
}
static uint32_t s_addref(void* self) { SUB; return c_addref(c); }
static uint32_t s_release(void* self) { SUB; return c_release(c); }
static HRESULT r_getbuffer(void* self, uint32_t n, uint8_t** data) {
    SUB;
    if (!data) return E_POINTER;
    *data = NULL;
    if (c->pending) return AUDCLNT_E_OUT_OF_ORDER;
    uint32_t f = c_fill(c);
    if (n > c->bufn - (f > c->bufn ? c->bufn : f)) return AUDCLNT_E_BUFFER_TOO_LARGE;
    c->pending = n;
    *data = c->stage;
    return S_OK;
}
static HRESULT r_releasebuffer(void* self, uint32_t n, DWORD flags) {
    SUB;
    if (n > c->pending) return AUDCLNT_E_INVALID_SIZE;
    c->pending = 0;
    if (!n) return S_OK;
    if (flags & AUDCLNT_BUFFERFLAGS_SILENT) pxw_memset(c->stage, c->f.bits == 8 && !c->f.fl ? 0x80 : 0, (size_t)n * pxfmt_bytes(&c->f));
    int16_t tmp[2 * 2048];
    uint32_t done = 0;
    float g = c->mute ? 0.f : c->vol;
    if (c->f.ch >= 1) g *= (c->chvol[0] + (c->f.ch > 1 ? c->chvol[1] : c->chvol[0])) * 0.5f;
    while (done < n) {
        uint32_t k = n - done, maxk = (uint32_t)((uint64_t)2000 * c->f.rate / PXAU_RATE);
        if (maxk < 1) maxk = 1;
        if (k > maxk) k = maxk;             // what comes out must fit tmp (2048 frames)
        uint32_t o = pxrs_run(&c->rs, &c->f, c->stage + (size_t)done * pxfmt_bytes(&c->f), k, tmp, 2048, g);
        pxau_write(&c->au, tmp, o);
        done += k;
    }
    c->written += n;
    return S_OK;
}
static const struct { void* qi; void* ar; void* rl; void* get; void* rel; } RENDER_V = { s_qi, s_addref, s_release, r_getbuffer, r_releasebuffer };
static HRESULT k_freq(void* self, uint64_t* f) { SUB; if (!f) return E_POINTER; *f = (uint64_t)c->f.rate * pxfmt_bytes(&c->f); return S_OK; }
static HRESULT k_pos(void* self, uint64_t* pos, uint64_t* qpc) {
    SUB;
    if (!pos) return E_POINTER;
    uint64_t played48 = (uint32_t)(pxau_played(&c->au) - c->base);
    uint64_t fr = played48 * c->f.rate / PXAU_RATE;
    if (fr > c->written) fr = c->written;
    *pos = fr * pxfmt_bytes(&c->f);
    if (qpc) { int64_t t, hz; QueryPerformanceCounter(&t); QueryPerformanceFrequency(&hz); *qpc = hz ? (uint64_t)(t / hz) * 10000000 + (uint64_t)(t % hz) * 10000000 / (uint64_t)hz : 0; }
    return S_OK;
}
static HRESULT k_chars(void* self, DWORD* d) { (void)self; if (d) *d = 0; return S_OK; }
static const struct { void* qi; void* ar; void* rl; void* f; void* p; void* c; } CLOCK_V = { s_qi, s_addref, s_release, k_freq, k_pos, k_chars };
static HRESULT v_setmaster(void* self, float v, const GUID* ctx) { SUB; (void)ctx; if (v < 0 || v > 1) return E_INVALIDARG; c->vol = v; return S_OK; }
static HRESULT v_getmaster(void* self, float* v) { SUB; if (!v) return E_POINTER; *v = c->vol; return S_OK; }
static HRESULT v_setmute(void* self, BOOL m, const GUID* ctx) { SUB; (void)ctx; c->mute = m; return S_OK; }
static HRESULT v_getmute(void* self, BOOL* m) { SUB; if (!m) return E_POINTER; *m = c->mute; return S_OK; }
static const struct { void* qi; void* ar; void* rl; void* sm; void* gm; void* sx; void* gx; } SVOL_V = { s_qi, s_addref, s_release, v_setmaster, v_getmaster, v_setmute, v_getmute };
static HRESULT t_count(void* self, uint32_t* n) { SUB; if (!n) return E_POINTER; *n = (uint32_t)c->f.ch; return S_OK; }
static HRESULT t_set(void* self, uint32_t i, float v) { SUB; if (i >= (uint32_t)c->f.ch || i >= 8 || v < 0 || v > 1) return E_INVALIDARG; c->chvol[i] = v; return S_OK; }
static HRESULT t_get(void* self, uint32_t i, float* v) { SUB; if (!v || i >= (uint32_t)c->f.ch || i >= 8) return E_INVALIDARG; *v = c->chvol[i]; return S_OK; }
static HRESULT t_setall(void* self, uint32_t n, const float* v) { SUB; if (!v || n != (uint32_t)c->f.ch) return E_INVALIDARG; for (uint32_t i = 0; i < n && i < 8; i++) c->chvol[i] = v[i]; return S_OK; }
static HRESULT t_getall(void* self, uint32_t n, float* v) { SUB; if (!v || n != (uint32_t)c->f.ch) return E_INVALIDARG; for (uint32_t i = 0; i < n && i < 8; i++) v[i] = c->chvol[i]; return S_OK; }
static const struct { void* qi; void* ar; void* rl; void* n; void* s; void* g; void* sa; void* ga; } STVOL_V = { s_qi, s_addref, s_release, t_count, t_set, t_get, t_setall, t_getall };

static client_t* client_new(void) {
    client_t* c = (client_t*)cx_alloc(sizeof *c);
    if (!c) return NULL;
    c->v = &CLIENT_V; c->refs = 1; c->vol = 1.f;
    for (int i = 0; i < 8; i++) c->chvol[i] = 1.f;
    c->render.v = &RENDER_V; c->render.c = c;
    c->clock.v = &CLOCK_V; c->clock.c = c;
    c->svol.v = &SVOL_V; c->svol.c = c;
    c->stvol.v = &STVOL_V; c->stvol.c = c;
    return c;
}

// --- the device, its properties, the list and the enumerator (all static) -----------------
static HRESULT st_qi(void* self, REFIID r, void** o);
static uint32_t st_one(void* self) { (void)self; return 1; }
static HRESULT ps_count(void* self, DWORD* n) { (void)self; if (n) *n = 2; return S_OK; }
static HRESULT ps_at(void* self, DWORD i, PROPERTYKEY* k) {
    (void)self;
    if (!k || i > 1) return E_INVALIDARG;
    k->fmtid = FMTID_Device; k->pid = i ? 2 : 14;
    return S_OK;
}
static HRESULT ps_get(void* self, const PROPERTYKEY* k, PROPVARIANT* v) {
    (void)self;
    if (!k || !v) return E_POINTER;
    pxw_memset(v, 0, sizeof *v);
    if ((guid_eq(&k->fmtid, &FMTID_Device) && (k->pid == 14 || k->pid == 2)) || (guid_eq(&k->fmtid, &FMTID_DeviceInterface) && k->pid == 2)) {
        v->vt = 31; v->p = wdup(DEV_NAME);
        return v->p ? S_OK : E_OUTOFMEMORY;
    }
    if (guid_eq(&k->fmtid, &FMTID_AudioEngine) && k->pid == 0) {      // the device's format
        WAVEFORMATEXTENSIBLE* x = (WAVEFORMATEXTENSIBLE*)CoTaskMemAlloc(sizeof *x);
        if (!x) return E_OUTOFMEMORY;
        mix_format(x);
        v->vt = 65; v->blob.n = sizeof *x; v->blob.d = x;
    }
    return S_OK;
}
static HRESULT ps_set(void* self, const PROPERTYKEY* k, const PROPVARIANT* v) { (void)self; (void)k; (void)v; return (HRESULT)0x80030005; }   // STG_E_ACCESSDENIED
static HRESULT ps_commit(void* self) { (void)self; return S_OK; }
static const struct { void* qi; void* ar; void* rl; void* n; void* at; void* g; void* s; void* c; } PROPS_V = { st_qi, st_one, st_one, ps_count, ps_at, ps_get, ps_set, ps_commit };
static const struct { const void* v; } PROPS = { &PROPS_V };

static HRESULT d_activate(void* self, REFIID r, DWORD ctx, void* params, void** o) {
    (void)self; (void)ctx; (void)params;
    if (!o) return E_POINTER;
    *o = NULL;
    if (guid_eq(r, &IID_IAudioClient) || guid_eq(r, &IID_IAudioClient2) || guid_eq(r, &IID_IAudioClient3)) {
        client_t* c = client_new();
        if (!c) return E_OUTOFMEMORY;
        *o = c;
        return S_OK;
    }
    return E_NOINTERFACE;
}
static HRESULT d_props(void* self, DWORD access, void** o) { (void)self; (void)access; if (!o) return E_POINTER; *o = (void*)&PROPS; return S_OK; }
static HRESULT d_id(void* self, WCHAR** id) { (void)self; if (!id) return E_POINTER; *id = wdup(DEV_ID); return *id ? S_OK : E_OUTOFMEMORY; }
static HRESULT d_state(void* self, DWORD* s) { (void)self; if (!s) return E_POINTER; *s = DEVICE_STATE_ACTIVE; return S_OK; }
static const struct { void* qi; void* ar; void* rl; void* act; void* ps; void* id; void* st; } DEVICE_V = { st_qi, st_one, st_one, d_activate, d_props, d_id, d_state };
static const struct { const void* v; } DEVICE = { &DEVICE_V };
static HRESULT ep_flow(void* self, int* f) { (void)self; if (!f) return E_POINTER; *f = 0; return S_OK; }   // eRender
static const struct { void* qi; void* ar; void* rl; void* f; } ENDPOINT_V = { st_qi, st_one, st_one, ep_flow };
static const struct { const void* v; } ENDPOINT = { &ENDPOINT_V };

static HRESULT l_count(void* self, uint32_t* n) { if (!n) return E_POINTER; *n = ((const void* const*)self)[1] ? 1 : 0; return S_OK; }
static HRESULT l_item(void* self, uint32_t i, void** o) {
    if (!o) return E_POINTER;
    if (i || !((const void* const*)self)[1]) { *o = NULL; return E_INVALIDARG; }
    *o = (void*)&DEVICE;
    return S_OK;
}
static const struct { void* qi; void* ar; void* rl; void* n; void* i; } LIST_V = { st_qi, st_one, st_one, l_count, l_item };
static const struct { const void* v; const void* has; } LIST_ONE = { &LIST_V, &DEVICE }, LIST_NONE = { &LIST_V, NULL };

static HRESULT e_enum(void* self, int flow, DWORD mask, void** o) {
    (void)self;
    if (!o) return E_POINTER;
    *o = (void*)((flow == 0 || flow == 2) && (mask & DEVICE_STATE_ACTIVE) ? &LIST_ONE : &LIST_NONE);
    return S_OK;
}
static HRESULT e_default(void* self, int flow, int role, void** o) {
    (void)self; (void)role;
    if (!o) return E_POINTER;
    if (flow != 0) { *o = NULL; return E_NOTFOUND; }         // nothing to record from
    *o = (void*)&DEVICE;
    return S_OK;
}
static HRESULT e_get(void* self, const WCHAR* id, void** o) {
    (void)self;
    if (!o || !id) return E_POINTER;
    if (pxw_wcslen(id) != pxw_wcslen(DEV_ID) || pxw_memcmp(id, DEV_ID, sizeof DEV_ID)) { *o = NULL; return E_NOTFOUND; }
    *o = (void*)&DEVICE;
    return S_OK;
}
static HRESULT e_notify(void* self, void* cb) { (void)self; (void)cb; return S_OK; }
static const struct { void* qi; void* ar; void* rl; void* e; void* d; void* g; void* rn; void* un; } ENUM_V = { st_qi, st_one, st_one, e_enum, e_default, e_get, e_notify, e_notify };
static const struct { const void* v; } ENUMERATOR = { &ENUM_V };

static HRESULT st_qi(void* self, REFIID r, void** o) {
    if (!o) return E_POINTER;
    *o = NULL;
    if (guid_eq(r, &IID_IUnknown_)) { *o = self; return S_OK; }
    if (self == &DEVICE && guid_eq(r, &IID_IMMDevice)) { *o = self; return S_OK; }
    if (self == &DEVICE && guid_eq(r, &IID_IMMEndpoint)) { *o = (void*)&ENDPOINT; return S_OK; }
    if (self == &ENDPOINT && guid_eq(r, &IID_IMMEndpoint)) { *o = self; return S_OK; }
    if (self == &PROPS && guid_eq(r, &IID_IPropertyStore)) { *o = self; return S_OK; }
    if ((self == &LIST_ONE || self == &LIST_NONE) && guid_eq(r, &IID_IMMDeviceCollection)) { *o = self; return S_OK; }
    if (self == &ENUMERATOR && guid_eq(r, &IID_IMMDeviceEnumerator)) { *o = self; return S_OK; }
    return E_NOINTERFACE;
}

// --- the class factory ------------------------------------------------------------------
static HRESULT f_qi(void* self, REFIID r, void** o) {
    if (!o) return E_POINTER;
    if (guid_eq(r, &IID_IUnknown_) || guid_eq(r, &IID_IClassFactory_)) { *o = self; return S_OK; }
    *o = NULL; return E_NOINTERFACE;
}
static HRESULT f_create(void* self, void* outer, REFIID r, void** o) {
    (void)self;
    if (outer) return CLASS_E_NOAGGREGATION;
    return st_qi((void*)&ENUMERATOR, r, o);
}
static HRESULT f_lock(void* self, BOOL l) { (void)self; (void)l; return S_OK; }
static const IClassFactoryV FACTORY_V = { f_qi, st_one, st_one, f_create, f_lock };
static const struct { const void* v; } FACTORY = { &FACTORY_V };

EXPORT HRESULT DllGetClassObject(REFCLSID clsid, REFIID r, void** o) {
    if (!o) return E_POINTER;
    *o = NULL;
    if (!guid_eq(clsid, &CLSID_MMDeviceEnumerator)) return CLASS_E_CLASSNOTAVAILABLE;
    return f_qi((void*)&FACTORY, r, o);
}
EXPORT HRESULT DllCanUnloadNow(void) { return S_FALSE; }
// for programs that activate the device the newer way (ActivateAudioInterfaceAsync is not here yet)
