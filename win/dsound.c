// Stage 81 (Sound Hop): DSOUND.DLL, DirectSound for older games: a device
// (IDirectSound8) with a primary buffer and any number of secondary buffers
// (IDirectSoundBuffer8), each a ring of the program's samples that plays
// once or loops, at its own frequency, volume and pan, with position
// notifications (IDirectSoundNotify). One thread per device mixes the
// playing buffers about 40 ms ahead into its stream (win/pxaudio.h). The
// play cursor is where the mixer has read minus what waits in the ring, the
// write cursor where the mixer will read next. Not here: 3D buffers,
// effects, recording (DirectSoundCapture finds no device).
#include "pxaudio.h"

BOOL DllMain(HMODULE m, DWORD why, LPVOID r) { (void)m; (void)why; (void)r; return TRUE; }

#define DSERR_INVALIDPARAM   ((HRESULT)0x80070057)
#define DSERR_INVALIDCALL    ((HRESULT)0x88780032)
#define DSERR_CONTROLUNAVAIL ((HRESULT)0x8878001E)
#define DSERR_NODRIVER       ((HRESULT)0x88780078)
#define DSERR_ALREADYINITIALIZED ((HRESULT)0x88780082)
#define DSERR_UNINITIALIZED  ((HRESULT)0x887800AA)
#define DSBCAPS_PRIMARYBUFFER 0x1
#define DSBCAPS_CTRL3D 0x10
#define DSBCAPS_CTRLFREQUENCY 0x20
#define DSBCAPS_CTRLPAN 0x40
#define DSBCAPS_CTRLVOLUME 0x80
#define DSBCAPS_CTRLPOSITIONNOTIFY 0x100
#define DSBPLAY_LOOPING 0x1
#define DSBLOCK_FROMWRITECURSOR 0x1
#define DSBLOCK_ENTIREBUFFER 0x2
#define DSBSTATUS_PLAYING 0x1
#define DSBSTATUS_LOOPING 0x4
#define DSBPN_OFFSETSTOP 0xFFFFFFFF
#define AHEAD 1920

typedef struct { DWORD dwSize, dwFlags, dwBufferBytes, dwReserved; WAVEFORMATEX* lpwfxFormat; GUID alg; } DSBUFFERDESC;
typedef struct { DWORD dwSize, dwFlags, dwBufferBytes, dwUnlockTransferRate, dwPlayCpuOverhead; } DSBCAPS;
typedef struct { DWORD dwOffset; HANDLE hEventNotify; } DSBPOSITIONNOTIFY;

static const GUID IID_IDirectSound = GUIDV(0x279AFA83, 0x4981, 0x11CE, 0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60);
static const GUID IID_IDirectSound8 = GUIDV(0xC50A7E93, 0xF395, 0x4834, 0x9E, 0xF6, 0x7F, 0xA9, 0x9D, 0xE5, 0x09, 0x66);
static const GUID IID_IDirectSoundBuffer = GUIDV(0x279AFA85, 0x4981, 0x11CE, 0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60);
static const GUID IID_IDirectSoundBuffer8 = GUIDV(0x6825A449, 0x7524, 0x4D82, 0x92, 0x0F, 0x50, 0xE3, 0x6A, 0xB3, 0xAB, 0x1E);
static const GUID IID_IDirectSoundNotify = GUIDV(0xB0210783, 0x89CD, 0x11D0, 0xAF, 0x08, 0x00, 0xA0, 0xC9, 0x25, 0xCD, 0x16);
static const GUID CLSID_DirectSound = GUIDV(0x47D4D946, 0x62E8, 0x11CF, 0x93, 0xBC, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);
static const GUID CLSID_DirectSound8 = GUIDV(0x3901CC3F, 0x84B5, 0x4FA4, 0xBA, 0x35, 0xAA, 0x81, 0x72, 0xB8, 0xA0, 0x9B);
static const GUID DSDEVID = GUIDV(0x70786473, 0x6f75, 0x6e64, 0x50, 0x72, 0x6f, 0x78, 0x69, 0x6d, 0x61, 0x31);

typedef struct dev dev_t;
typedef struct buf {
    const void* v;
    const void* nv;                 // IDirectSoundNotify, right after (its self is &nv)
    volatile uint32_t refs;
    dev_t* d;
    struct buf* next;
    int primary;
    DWORD flags, size;
    uint8_t* data;
    pxfmt_t f;
    WAVEFORMATEX wf;
    int playing, looping;
    double pos;                     // in frames, where the mixer reads
    DWORD freq;
    LONG vol, pan;
    float gl, gr;
    DSBPOSITIONNOTIFY notes[32];
    int nnotes;
} buf_t;
struct dev {
    const void* v;
    volatile uint32_t refs;
    volatile int lk;
    int init, quit;
    buf_t* bufs;
    pxau_t au;
    HANDLE th;
};

static float db_gain(LONG hundredths) {   // 10 ^ (v / 2000)
    if (hundredths <= -10000) return 0.f;
    float x = hundredths / 2000.f * 2.302585f, r = 1.f, t = 1.f;
    for (int i = 1; i < 16; i++) { t *= x / i; r += t; }
    return r < 0 ? 0 : r;
}
static void gains(buf_t* b) {
    float g = db_gain(b->vol);
    b->gl = b->pan > 0 ? g * db_gain(-b->pan) : g;
    b->gr = b->pan < 0 ? g * db_gain(b->pan) : g;
}
static uint32_t frames_of(buf_t* b) { return b->size / (uint32_t)pxfmt_bytes(&b->f); }
static void notify_between(buf_t* b, uint32_t from, uint32_t to, int wrapped) {
    uint32_t fb = (uint32_t)pxfmt_bytes(&b->f);
    for (int i = 0; i < b->nnotes; i++) {
        DWORD o = b->notes[i].dwOffset;
        if (o == DSBPN_OFFSETSTOP) continue;
        uint32_t fr = o / fb;
        if ((!wrapped && fr >= from && fr < to) || (wrapped && (fr >= from || fr < to))) SetEvent(b->notes[i].hEventNotify);
    }
}
static void stopped(buf_t* b) { for (int i = 0; i < b->nnotes; i++) if (b->notes[i].dwOffset == DSBPN_OFFSETSTOP) SetEvent(b->notes[i].hEventNotify); }

static DWORD dev_run(void* p) {
    dev_t* d = (dev_t*)p;
    float acc[2 * 480];
    int16_t out[2 * 480];
    while (!d->quit) {
        while (!d->quit && pxau_fill(&d->au) < AHEAD) {
            pxw_memset(acc, 0, sizeof acc);
            int any = 0;
            cx_lock(&d->lk);
            for (buf_t* b = d->bufs; b; b = b->next) {
                if (b->primary || !b->playing || !b->data) continue;
                any = 1;
                uint32_t n = frames_of(b);
                if (!n) continue;
                double step = (double)b->freq / PXAU_RATE;
                uint32_t from = (uint32_t)b->pos;
                int wrapped = 0, end = 0;
                for (int i = 0; i < 480; i++) {
                    uint32_t k = (uint32_t)b->pos, k2 = k + 1 < n ? k + 1 : (b->looping ? 0 : k);
                    float t = (float)(b->pos - k), l0, r0, l1, r1;
                    pxfmt_stereo(&b->f, b->data, k, &l0, &r0);
                    pxfmt_stereo(&b->f, b->data, k2, &l1, &r1);
                    acc[2 * i] += (l0 + (l1 - l0) * t) * b->gl;
                    acc[2 * i + 1] += (r0 + (r1 - r0) * t) * b->gr;
                    b->pos += step;
                    if (b->pos >= n) {
                        if (b->looping) { b->pos -= n; wrapped = 1; }
                        else { b->pos = 0; b->playing = 0; end = 1; break; }
                    }
                }
                notify_between(b, from, (uint32_t)b->pos, wrapped);
                if (end) stopped(b);
            }
            cx_unlock(&d->lk);
            for (int i = 0; i < 960; i++) out[i] = pxau_s16(acc[i]);
            pxau_write(&d->au, out, 480);
            if (!any && pxau_fill(&d->au) >= 960) break;   // silence: a little is enough
        }
        Sleep(3);
    }
    return 0;
}

// --- IDirectSoundBuffer8 ------------------------------------------------------------------------------
#define BS buf_t* b = (buf_t*)self
static HRESULT b_qi(void* self, REFIID r, void** o);
static uint32_t b_addref(void* self) { BS; return __atomic_add_fetch(&b->refs, 1, __ATOMIC_ACQ_REL); }
static uint32_t b_release(void* self) {
    BS;
    uint32_t n = __atomic_sub_fetch(&b->refs, 1, __ATOMIC_ACQ_REL);
    if (!n) {
        dev_t* d = b->d;
        cx_lock(&d->lk);
        buf_t** pp = &d->bufs;
        while (*pp && *pp != b) pp = &(*pp)->next;
        if (*pp) *pp = b->next;
        cx_unlock(&d->lk);
        cx_free(b->data);
        cx_free(b);
    }
    return n;
}
static HRESULT b_caps(void* self, DSBCAPS* c) {
    BS;
    if (!c || c->dwSize < sizeof *c) return DSERR_INVALIDPARAM;
    c->dwFlags = b->flags; c->dwBufferBytes = b->size; c->dwUnlockTransferRate = 0; c->dwPlayCpuOverhead = 0;
    return S_OK;
}
static uint32_t ahead_frames(buf_t* b) { return (uint32_t)((uint64_t)pxau_fill(&b->d->au) * b->freq / PXAU_RATE); }
static HRESULT b_pos(void* self, DWORD* play, DWORD* write) {
    BS;
    if (b->primary) { if (play) *play = 0; if (write) *write = 0; return S_OK; }
    cx_lock(&b->d->lk);
    uint32_t n = frames_of(b), fb = (uint32_t)pxfmt_bytes(&b->f), at = (uint32_t)b->pos;
    uint32_t back = b->playing ? ahead_frames(b) % (n ? n : 1) : 0;
    uint32_t pl = at >= back ? at - back : at + n - back;
    cx_unlock(&b->d->lk);
    if (play) *play = pl * fb;
    if (write) *write = ((at + (b->playing ? 1 : 0)) % (n ? n : 1)) * fb;
    return S_OK;
}
static HRESULT b_format(void* self, WAVEFORMATEX* w, DWORD size, DWORD* written) {
    BS;
    DWORD need = sizeof(WAVEFORMATEX) + b->wf.cbSize;
    if (need > sizeof(WAVEFORMATEX)) need = sizeof(WAVEFORMATEX);
    if (written) *written = need;
    if (!w) return written ? S_OK : DSERR_INVALIDPARAM;
    if (size < need) return DSERR_INVALIDPARAM;
    pxw_memcpy(w, &b->wf, need);
    if (need == sizeof(WAVEFORMATEX)) w->cbSize = 0;
    return S_OK;
}
static HRESULT b_getvol(void* self, LONG* v) { BS; if (!v) return DSERR_INVALIDPARAM; *v = b->vol; return S_OK; }
static HRESULT b_getpan(void* self, LONG* v) { BS; if (!v) return DSERR_INVALIDPARAM; *v = b->pan; return S_OK; }
static HRESULT b_getfreq(void* self, DWORD* v) { BS; if (!v) return DSERR_INVALIDPARAM; *v = b->freq; return S_OK; }
static HRESULT b_status(void* self, DWORD* s) { BS; if (!s) return DSERR_INVALIDPARAM; *s = (b->playing || b->primary ? DSBSTATUS_PLAYING : 0) | (b->looping && b->playing ? DSBSTATUS_LOOPING : 0); return S_OK; }
static HRESULT b_init(void* self, void* ds, const DSBUFFERDESC* d) { (void)self; (void)ds; (void)d; return DSERR_ALREADYINITIALIZED; }
static HRESULT b_lock(void* self, DWORD off, DWORD bytes, void** p1, DWORD* n1, void** p2, DWORD* n2, DWORD flags) {
    BS;
    if (!p1 || !n1 || b->primary) return DSERR_INVALIDPARAM;
    if (flags & DSBLOCK_FROMWRITECURSOR) { DWORD w; b_pos(self, NULL, &w); off = w; }
    if (flags & DSBLOCK_ENTIREBUFFER) bytes = b->size;
    if (off >= b->size || bytes > b->size || !bytes) return DSERR_INVALIDPARAM;
    *p1 = b->data + off;
    if (off + bytes <= b->size) { *n1 = bytes; if (p2) *p2 = NULL; if (n2) *n2 = 0; }
    else { *n1 = b->size - off; if (p2) *p2 = b->data; if (n2) *n2 = bytes - (b->size - off); }
    return S_OK;
}
static HRESULT b_play(void* self, DWORD r1, DWORD prio, DWORD flags) {
    BS; (void)r1; (void)prio;
    if (b->primary) return S_OK;
    cx_lock(&b->d->lk);
    b->looping = (flags & DSBPLAY_LOOPING) != 0;
    b->playing = 1;
    cx_unlock(&b->d->lk);
    return S_OK;
}
static HRESULT b_setpos(void* self, DWORD at) {
    BS;
    if (b->primary) return DSERR_INVALIDCALL;
    if (at >= b->size) return DSERR_INVALIDPARAM;
    cx_lock(&b->d->lk);
    b->pos = at / (uint32_t)pxfmt_bytes(&b->f);
    cx_unlock(&b->d->lk);
    return S_OK;
}
static HRESULT b_setformat(void* self, const WAVEFORMATEX* w) {
    BS;
    if (!b->primary) return DSERR_INVALIDCALL;
    pxfmt_t f;
    if (!pxfmt_of(w, &f)) return DSERR_INVALIDPARAM;
    pxw_memcpy(&b->wf, w, sizeof b->wf);
    b->f = f;
    return S_OK;     // the device mixes at 48 kHz whatever the primary buffer says
}
static HRESULT b_setvol(void* self, LONG v) { BS; if (v < -10000 || v > 0) return DSERR_INVALIDPARAM; b->vol = v; gains(b); return S_OK; }
static HRESULT b_setpan(void* self, LONG v) { BS; if (v < -10000 || v > 10000) return DSERR_INVALIDPARAM; b->pan = v; gains(b); return S_OK; }
static HRESULT b_setfreq(void* self, DWORD v) {
    BS;
    if (b->primary) return DSERR_CONTROLUNAVAIL;
    if (v == 0) v = b->f.rate;
    if (v < 100 || v > 200000) return DSERR_INVALIDPARAM;
    b->freq = v;
    return S_OK;
}
static HRESULT b_stop(void* self) {
    BS;
    int was = 0;
    cx_lock(&b->d->lk);
    was = b->playing; b->playing = 0;
    cx_unlock(&b->d->lk);
    if (was) stopped(b);
    return S_OK;
}
static HRESULT b_unlock(void* self, void* p1, DWORD n1, void* p2, DWORD n2) { (void)self; (void)p1; (void)n1; (void)p2; (void)n2; return S_OK; }
static HRESULT b_restore(void* self) { (void)self; return S_OK; }
static HRESULT b_setfx(void* self, DWORD n, const void* d, DWORD* r) { (void)self; (void)d; for (DWORD i = 0; r && i < n; i++) r[i] = 0; return n ? E_NOTIMPL : S_OK; }
static HRESULT b_acquire(void* self, DWORD f, DWORD n, DWORD* r) { (void)self; (void)f; (void)n; (void)r; return S_OK; }
static HRESULT b_object(void* self, const GUID* g, DWORD i, REFIID r, void** o) { (void)self; (void)g; (void)i; (void)r; if (o) *o = NULL; return E_NOINTERFACE; }
static void* const BUFFER_V[] = { b_qi, b_addref, b_release, b_caps, b_pos, b_format, b_getvol, b_getpan, b_getfreq, b_status,
                                  b_init, b_lock, b_play, b_setpos, b_setformat, b_setvol, b_setpan, b_setfreq, b_stop, b_unlock,
                                  b_restore, b_setfx, b_acquire, b_object };
// IDirectSoundNotify: its self is &b->nv
#define NS buf_t* b = (buf_t*)((uint8_t*)self - sizeof(void*))
static HRESULT n_qi(void* self, REFIID r, void** o) { NS; return b_qi(b, r, o); }
static uint32_t n_addref(void* self) { NS; return b_addref(b); }
static uint32_t n_release(void* self) { NS; return b_release(b); }
static HRESULT n_set(void* self, DWORD n, const DSBPOSITIONNOTIFY* p) {
    NS;
    if (n > 32 || (n && !p)) return DSERR_INVALIDPARAM;
    if (b->playing) return DSERR_INVALIDCALL;
    for (DWORD i = 0; i < n; i++) if (p[i].dwOffset != DSBPN_OFFSETSTOP && p[i].dwOffset >= b->size) return DSERR_INVALIDPARAM;
    cx_lock(&b->d->lk);
    for (DWORD i = 0; i < n; i++) b->notes[i] = p[i];
    b->nnotes = (int)n;
    cx_unlock(&b->d->lk);
    return S_OK;
}
static void* const NOTIFY_V[] = { n_qi, n_addref, n_release, n_set };
static HRESULT b_qi(void* self, REFIID r, void** o) {
    BS;
    if (!o) return E_POINTER;
    if (guid_eq(r, &IID_IUnknown_) || guid_eq(r, &IID_IDirectSoundBuffer) || (!b->primary && guid_eq(r, &IID_IDirectSoundBuffer8))) { b_addref(b); *o = b; return S_OK; }
    if (!b->primary && (b->flags & DSBCAPS_CTRLPOSITIONNOTIFY) && guid_eq(r, &IID_IDirectSoundNotify)) { b_addref(b); *o = &b->nv; return S_OK; }
    *o = NULL;
    return E_NOINTERFACE;
}

// --- IDirectSound8 -------------------------------------------------------------------------------------
#define DS dev_t* d = (dev_t*)self
static HRESULT d_qi(void* self, REFIID r, void** o) {
    DS;
    if (!o) return E_POINTER;
    if (guid_eq(r, &IID_IUnknown_) || guid_eq(r, &IID_IDirectSound) || guid_eq(r, &IID_IDirectSound8)) { __atomic_add_fetch(&d->refs, 1, __ATOMIC_ACQ_REL); *o = d; return S_OK; }
    *o = NULL;
    return E_NOINTERFACE;
}
static uint32_t d_addref(void* self) { DS; return __atomic_add_fetch(&d->refs, 1, __ATOMIC_ACQ_REL); }
static uint32_t d_release(void* self) {
    DS;
    uint32_t n = __atomic_sub_fetch(&d->refs, 1, __ATOMIC_ACQ_REL);
    if (!n) {
        d->quit = 1;
        if (d->th) { WaitForSingleObject(d->th, 500); CloseHandle(d->th); }
        pxau_close(&d->au);
        // buffers the program still holds keep a device that no longer plays
        cx_lock(&d->lk);
        for (buf_t* b = d->bufs; b; b = b->next) b->playing = 0;
        cx_unlock(&d->lk);
    }
    return n;
}
static HRESULT d_initialize(void* self, const GUID* g) {
    DS; (void)g;
    if (d->init) return DSERR_ALREADYINITIALIZED;
    if (!pxau_open(&d->au, "dsound")) return DSERR_NODRIVER;
    pxau_play(&d->au, 1);
    d->init = 1;
    d->th = CreateThread(NULL, 0, dev_run, d, 0, NULL);
    return S_OK;
}
static HRESULT d_create(void* self, const DSBUFFERDESC* desc, void** out, void* outer) {
    DS;
    if (!out || !desc || desc->dwSize < 36 || outer) return DSERR_INVALIDPARAM;
    if (!d->init) return DSERR_UNINITIALIZED;
    *out = NULL;
    buf_t* b = (buf_t*)cx_alloc(sizeof *b);
    if (!b) return E_OUTOFMEMORY;
    b->v = BUFFER_V; b->nv = NOTIFY_V; b->refs = 1; b->d = d; b->flags = desc->dwFlags;
    if (desc->dwFlags & DSBCAPS_PRIMARYBUFFER) {
        b->primary = 1;
        WAVEFORMATEX w = { WAVE_FORMAT_PCM, 2, 48000, 48000 * 4, 4, 16, 0 };
        b->wf = w; pxfmt_of(&w, &b->f);
        b->size = 48000 * 4 / 10;
        b->freq = 48000;
    } else {
        if (!desc->lpwfxFormat || !pxfmt_of(desc->lpwfxFormat, &b->f)) { cx_free(b); return DSERR_INVALIDPARAM; }
        uint32_t fb = (uint32_t)pxfmt_bytes(&b->f);
        if (desc->dwBufferBytes < 4 || desc->dwBufferBytes > 0x0FFFFFFF || desc->dwBufferBytes % fb) { cx_free(b); return DSERR_INVALIDPARAM; }
        pxw_memcpy(&b->wf, desc->lpwfxFormat, sizeof b->wf);
        b->size = desc->dwBufferBytes;
        b->data = (uint8_t*)cx_alloc(b->size);
        if (!b->data) { cx_free(b); return E_OUTOFMEMORY; }
        if (b->f.bits == 8 && !b->f.fl) pxw_memset(b->data, 0x80, b->size);
        b->freq = b->f.rate;
    }
    gains(b);
    cx_lock(&d->lk);
    b->next = d->bufs; d->bufs = b;
    cx_unlock(&d->lk);
    *out = b;
    return S_OK;
}
typedef struct { DWORD dwSize, dwFlags, rest[22]; } DSCAPS;
static HRESULT d_caps(void* self, DSCAPS* c) {
    (void)self;
    if (!c || c->dwSize < 96) return DSERR_INVALIDPARAM;
    pxw_memset((uint8_t*)c + 4, 0, c->dwSize - 4);
    c->dwFlags = 0x1 | 0x4 | 0x10 | 0x20 | 0x100 | 0x200 | 0x400 | 0x800;   // primary and secondary: mono, stereo, 8, 16 bits, continuous rates
    c->rest[0] = 100; c->rest[1] = 200000;                                    // min and max secondary rates
    c->rest[2] = 1;                                                           // primary buffers
    c->rest[3] = c->rest[4] = 256;                                            // hardware mixing buffers, free
    return S_OK;
}
static HRESULT d_duplicate(void* self, void* src, void** out) {
    DS;
    buf_t* s = (buf_t*)src;
    if (!s || !out || s->primary) return DSERR_INVALIDPARAM;
    DSBUFFERDESC desc = { sizeof desc, s->flags, s->size, 0, &s->wf, { 0 } };
    HRESULT hr = d_create(d, &desc, out, NULL);
    if (hr >= 0) { buf_t* b = (buf_t*)*out; pxw_memcpy(b->data, s->data, s->size); b->vol = s->vol; b->pan = s->pan; b->freq = s->freq; gains(b); }
    return hr;
}
static HRESULT d_coop(void* self, HANDLE w, DWORD level) { (void)self; (void)w; (void)level; return S_OK; }
static HRESULT d_compact(void* self) { (void)self; return S_OK; }
static HRESULT d_getspk(void* self, DWORD* c) { (void)self; if (!c) return DSERR_INVALIDPARAM; *c = 4; return S_OK; }   // DSSPEAKER_STEREO
static HRESULT d_setspk(void* self, DWORD c) { (void)self; (void)c; return S_OK; }
static HRESULT d_verify(void* self, DWORD* c) { (void)self; if (c) *c = 0; return S_OK; }
static void* const DSOUND_V[] = { d_qi, d_addref, d_release, d_create, d_caps, d_duplicate, d_coop, d_compact, d_getspk, d_setspk, d_initialize, d_verify };

static dev_t* dev_new(void) {
    dev_t* d = (dev_t*)cx_alloc(sizeof *d);
    if (d) { d->v = DSOUND_V; d->refs = 1; }
    return d;
}
EXPORT HRESULT DirectSoundCreate8(const GUID* g, void** out, void* outer) {
    if (!out) return DSERR_INVALIDPARAM;
    *out = NULL;
    if (outer) return CLASS_E_NOAGGREGATION;
    dev_t* d = dev_new();
    if (!d) return E_OUTOFMEMORY;
    HRESULT hr = d_initialize(d, g);
    if (hr < 0) { cx_free(d); return hr; }
    *out = d;
    return S_OK;
}
EXPORT HRESULT DirectSoundCreate(const GUID* g, void** out, void* outer) { return DirectSoundCreate8(g, out, outer); }
typedef BOOL (*DSENUMA)(GUID* g, const char* desc, const char* module, void* ctx);
typedef BOOL (*DSENUMW)(GUID* g, const WCHAR* desc, const WCHAR* module, void* ctx);
EXPORT HRESULT DirectSoundEnumerateA(DSENUMA cb, void* ctx) {
    if (!cb) return DSERR_INVALIDPARAM;
    GUID g = DSDEVID;
    if (cb(NULL, "Primary Sound Driver", "", ctx)) cb(&g, "Proxima Speakers", "proxima.drv", ctx);
    return S_OK;
}
EXPORT HRESULT DirectSoundEnumerateW(DSENUMW cb, void* ctx) {
    static const WCHAR prim[] = { 'P','r','i','m','a','r','y',' ','S','o','u','n','d',' ','D','r','i','v','e','r',0 };
    static const WCHAR name[] = { 'P','r','o','x','i','m','a',' ','S','p','e','a','k','e','r','s',0 };
    static const WCHAR none[] = { 0 };
    static const WCHAR mod[] = { 'p','r','o','x','i','m','a','.','d','r','v',0 };
    if (!cb) return DSERR_INVALIDPARAM;
    GUID g = DSDEVID;
    if (cb(NULL, prim, none, ctx)) cb(&g, name, mod, ctx);
    return S_OK;
}
EXPORT HRESULT DirectSoundCaptureCreate(const GUID* g, void** out, void* outer) { (void)g; (void)outer; if (out) *out = NULL; return DSERR_NODRIVER; }
EXPORT HRESULT DirectSoundCaptureCreate8(const GUID* g, void** out, void* outer) { (void)g; (void)outer; if (out) *out = NULL; return DSERR_NODRIVER; }
EXPORT HRESULT DirectSoundCaptureEnumerateA(void* cb, void* ctx) { (void)cb; (void)ctx; return S_OK; }
EXPORT HRESULT DirectSoundCaptureEnumerateW(void* cb, void* ctx) { (void)cb; (void)ctx; return S_OK; }
EXPORT HRESULT GetDeviceID(const GUID* in, GUID* out) { (void)in; if (!out) return DSERR_INVALIDPARAM; *out = DSDEVID; return S_OK; }

// COM's way in (CoCreateInstance, then IDirectSound8::Initialize)
static HRESULT f_qi(void* self, REFIID r, void** o) {
    if (!o) return E_POINTER;
    if (guid_eq(r, &IID_IUnknown_) || guid_eq(r, &IID_IClassFactory_)) { *o = self; return S_OK; }
    *o = NULL; return E_NOINTERFACE;
}
static uint32_t f_one(void* self) { (void)self; return 1; }
static HRESULT f_create(void* self, void* outer, REFIID r, void** o) {
    (void)self;
    if (!o) return E_POINTER;
    *o = NULL;
    if (outer) return CLASS_E_NOAGGREGATION;
    dev_t* d = dev_new();
    if (!d) return E_OUTOFMEMORY;
    HRESULT hr = d_qi(d, r, o);
    d_release(d);
    if (hr < 0) cx_free(d);
    return hr;
}
static HRESULT f_lock(void* self, BOOL l) { (void)self; (void)l; return S_OK; }
static const IClassFactoryV FACTORY_V = { f_qi, f_one, f_one, f_create, f_lock };
static const struct { const void* v; } FACTORY = { &FACTORY_V };
EXPORT HRESULT DllGetClassObject(REFCLSID c, REFIID r, void** o) {
    if (!o) return E_POINTER;
    *o = NULL;
    if (!guid_eq(c, &CLSID_DirectSound) && !guid_eq(c, &CLSID_DirectSound8)) return CLASS_E_CLASSNOTAVAILABLE;
    return f_qi((void*)&FACTORY, r, o);
}
EXPORT HRESULT DllCanUnloadNow(void) { return S_FALSE; }
