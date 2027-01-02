// Stage 81 (Sound Hop): XAUDIO2_9.DLL (and XAUDIO2_8.DLL, the same file),
// the sound engine most DirectX 11 and 12 games use, and X3DAudio beside it.
//
// One engine per IXAudio2: a thread that every 10 ms mixes each started
// source voice (its queued buffers, loops, pitch, volume, channel volumes
// and output matrix, through submix voices to the mastering voice) into 48 kHz
// stereo and keeps about 40 ms of it in the engine's ring (win/pxaudio.h),
// with the callbacks a game waits for (OnBufferStart/End, OnLoopEnd,
// OnStreamEnd, OnVoiceProcessingPassStart/End, the engine's passes).
// Samples: 8/16/24/32-bit PCM and 32-bit float. Not here: ADPCM and xWMA,
// effects (SetEffectChain is accepted, nothing is applied), filters.
#include "pxaudio.h"

BOOL DllMain(HMODULE m, DWORD why, LPVOID r) { (void)m; (void)why; (void)r; return TRUE; }
__declspec(dllimport) DWORD GetCurrentThreadId(void);

#define XAUDIO2_E_INVALID_CALL ((HRESULT)0x88960001)
#define XAUDIO2_END_OF_STREAM 0x40
#define XAUDIO2_LOOP_INFINITE 255
#define XAUDIO2_MAX_QUEUED_BUFFERS 64
#define XAUDIO2_VOICE_NOSAMPLESPLAYED 0x100
#define XAUDIO2_PLAY_TAILS 0x20
#define QUANTUM 480
#define AHEAD 1920

// XAudio2 and X3DAudio lay their structs out with 1-byte packing (the SDK headers say so),
// so a send list's pointer sits at offset 4, a buffer's context at 36
#pragma pack(push, 1)
typedef struct { uint32_t Flags, AudioBytes; const uint8_t* pAudioData; uint32_t PlayBegin, PlayLength, LoopBegin, LoopLength, LoopCount; void* pContext; } XA_BUFFER;
typedef struct { void* ctx; uint32_t queued; uint64_t played; } XA_STATE;
typedef struct { uint32_t CreationFlags, ActiveFlags, InputChannels, InputSampleRate; } XA_DETAILS;
typedef struct { uint32_t Flags; void* pOutputVoice; } XA_SEND;
typedef struct { uint32_t SendCount; XA_SEND* pSends; } XA_SENDS;
typedef struct { int Type; float Frequency, OneOverQ; } XA_FILTER;
typedef struct {
    void (*PassStart)(void* self, uint32_t bytes);
    void (*PassEnd)(void* self);
    void (*StreamEnd)(void* self);
    void (*BufferStart)(void* self, void* ctx);
    void (*BufferEnd)(void* self, void* ctx);
    void (*LoopEnd)(void* self, void* ctx);
    void (*Error)(void* self, void* ctx, HRESULT hr);
} XA_VOICE_CB;
typedef struct { void (*PassStart)(void* self); void (*PassEnd)(void* self); void (*Critical)(void* self, HRESULT hr); } XA_ENGINE_CB;
#pragma pack(pop)

enum { V_SOURCE, V_SUBMIX, V_MASTER };
typedef struct engine engine_t;
typedef struct voice {
    const void* v;
    int kind, dead;
    engine_t* e;
    struct voice* next;
    uint32_t ch, rate;              // input channels and rate
    pxfmt_t f;
    float vol, chvol[8], matrix[16];   // matrix: to stereo, [dst * ch + src]
    int has_matrix;
    struct voice* out;              // where it sends (NULL: the mastering voice)
    // a source voice
    const XA_VOICE_CB* const* cb;
    XA_BUFFER q[XAUDIO2_MAX_QUEUED_BUFFERS];
    int qh, qn, started, inbuf, looped;
    uint32_t pos;                   // the frame in q[qh]
    double frac, ratio, fratio;
    float last[8], cur[8];          // the two frames the resampler is between
    int primed;
    uint64_t played;
    int exit_loop;
} voice_t;
struct engine {
    const void* v;
    volatile uint32_t refs;
    volatile int lkc; volatile DWORD owner; volatile int lk;
    voice_t* voices;
    voice_t* master;
    const XA_ENGINE_CB* const* ecb[8];
    int necb, running, quit;
    pxau_t au;
    HANDLE th;
};

// a lock the engine's own callbacks may take again (they submit buffers, stop voices)
static void elock(engine_t* e) {
    DWORD me = GetCurrentThreadId();
    if (e->owner == me) { e->lkc++; return; }
    cx_lock(&e->lk);
    e->owner = me; e->lkc = 1;
}
static void eunlock(engine_t* e) { if (--e->lkc == 0) { e->owner = 0; cx_unlock(&e->lk); } }

#define CALLV(v, name, ...) do { if ((v)->cb && (*(v)->cb)->name) (*(v)->cb)->name((void*)(v)->cb, ##__VA_ARGS__); } while (0)

// the source's next frame at its own rate into cur[]; 0: nothing more now
static int src_frame(voice_t* v, float* out) {
    while (v->qn) {
        XA_BUFFER* b = &v->q[v->qh];
        uint32_t fb = (uint32_t)pxfmt_bytes(&v->f), total = b->AudioBytes / fb;
        uint32_t begin = b->PlayBegin, end = b->PlayLength ? b->PlayBegin + b->PlayLength : total;
        if (end > total) end = total;
        if (!v->inbuf) { v->inbuf = 1; v->pos = begin; v->looped = 0; CALLV(v, BufferStart, b->pContext); }
        uint32_t lend = b->LoopLength ? b->LoopBegin + b->LoopLength : end;
        if (b->LoopCount && !v->exit_loop && v->pos >= lend && (b->LoopCount == XAUDIO2_LOOP_INFINITE || (uint32_t)v->looped < b->LoopCount)) {
            v->looped++;
            v->pos = b->LoopBegin;
            CALLV(v, LoopEnd, b->pContext);
        }
        if (v->pos < end) {
            for (uint32_t c = 0; c < v->ch && c < 8; c++) out[c] = pxfmt_get(&v->f, b->pAudioData, v->pos, (int)c);
            v->pos++;
            v->played++;
            return 1;
        }
        // this buffer is done
        void* ctx = b->pContext;
        int eos = (b->Flags & XAUDIO2_END_OF_STREAM) != 0;
        v->qh = (v->qh + 1) % XAUDIO2_MAX_QUEUED_BUFFERS; v->qn--; v->inbuf = 0; v->exit_loop = 0;
        CALLV(v, BufferEnd, ctx);
        if (eos) { CALLV(v, StreamEnd); v->played = 0; }
    }
    return 0;
}
static float gain_to_master(voice_t* v) {
    float g = 1.f;
    for (voice_t* s = v->out; s && s->kind != V_MASTER; s = s->out) g *= s->vol;
    return g * (v->e->master ? v->e->master->vol : 1.f);
}
// mix one source voice's next QUANTUM frames into acc (stereo, 48 kHz)
static void render(voice_t* v, float* acc) {
    double step = (double)v->rate * v->fratio / PXAU_RATE;
    float g = v->vol * gain_to_master(v);
    float m[16];
    for (int d = 0; d < 2; d++) for (uint32_t s = 0; s < v->ch && s < 8; s++) {
        float x = v->has_matrix ? v->matrix[d * v->ch + s] : v->ch == 1 ? 1.f : (s == (uint32_t)d ? 1.f : (s >= 2 ? 0.7071f : 0.f));
        m[d * 8 + s] = x * v->chvol[s] * g;
    }
    CALLV(v, PassStart, (uint32_t)(QUANTUM * step + 2) * (uint32_t)pxfmt_bytes(&v->f));
    for (int i = 0; i < QUANTUM; i++) {
        while (v->frac >= 1.0 || !v->primed) {
            float nf[8] = { 0 };
            if (!src_frame(v, nf)) { if (!v->primed) goto done; for (uint32_t c = 0; c < v->ch && c < 8; c++) nf[c] = 0; if (!v->qn) { v->primed = 0; goto done; } }
            for (uint32_t c = 0; c < v->ch && c < 8; c++) { v->last[c] = v->cur[c]; v->cur[c] = nf[c]; }
            if (!v->primed) { v->primed = 1; for (uint32_t c = 0; c < 8; c++) v->last[c] = v->cur[c]; v->frac = 1.0; continue; }
            v->frac -= 1.0;
        }
        float t = (float)v->frac;
        for (uint32_t s = 0; s < v->ch && s < 8; s++) {
            float x = v->last[s] + (v->cur[s] - v->last[s]) * t;
            acc[2 * i] += x * m[s];
            acc[2 * i + 1] += x * m[8 + s];
        }
        v->frac += step;
    }
done:
    CALLV(v, PassEnd);
}
static DWORD engine_run(void* p) {
    engine_t* e = (engine_t*)p;
    float acc[2 * QUANTUM];
    int16_t out[2 * QUANTUM];
    SetThreadPriority((HANDLE)(intptr_t)-2, 2);
    while (!e->quit) {
        while (!e->quit && e->running && e->master && pxau_fill(&e->au) < AHEAD) {
            elock(e);
            for (int i = 0; i < e->necb; i++) if ((*e->ecb[i])->PassStart) (*e->ecb[i])->PassStart((void*)e->ecb[i]);
            pxw_memset(acc, 0, sizeof acc);
            for (voice_t* v = e->voices; v; v = v->next) if (v->kind == V_SOURCE && !v->dead && v->started) render(v, acc);
            for (int i = 0; i < e->necb; i++) if ((*e->ecb[i])->PassEnd) (*e->ecb[i])->PassEnd((void*)e->ecb[i]);
            eunlock(e);
            for (int i = 0; i < 2 * QUANTUM; i++) out[i] = pxau_s16(acc[i]);
            pxau_write(&e->au, out, QUANTUM);
        }
        Sleep(3);
    }
    return 0;
}

// --- the voices' methods (IXAudio2Voice, then the kinds' own) -------------------------------
#define VS voice_t* v = (voice_t*)self
static void vo_details(void* self, XA_DETAILS* d) { VS; if (d) { d->CreationFlags = 0; d->ActiveFlags = 0; d->InputChannels = v->ch; d->InputSampleRate = v->rate; } }
static HRESULT vo_outputs(void* self, const XA_SENDS* s) {
    VS;
    if (v->kind == V_MASTER) return XAUDIO2_E_INVALID_CALL;
    elock(v->e);
    v->out = s && s->SendCount && s->pSends ? (voice_t*)s->pSends[0].pOutputVoice : NULL;
    if (v->out == v) v->out = NULL;
    eunlock(v->e);
    return S_OK;
}
static HRESULT vo_effects(void* self, const void* chain) { (void)self; (void)chain; return S_OK; }
static HRESULT vo_effect_onoff(void* self, uint32_t i, uint32_t op) { (void)self; (void)i; (void)op; return S_OK; }
static void vo_effect_state(void* self, uint32_t i, BOOL* on) { (void)self; (void)i; if (on) *on = TRUE; }
static HRESULT vo_effect_set(void* self, uint32_t i, const void* p, uint32_t n, uint32_t op) { (void)self; (void)i; (void)p; (void)n; (void)op; return S_OK; }
static HRESULT vo_effect_get(void* self, uint32_t i, void* p, uint32_t n) { (void)self; (void)i; if (p && n) pxw_memset(p, 0, n); return S_OK; }
static HRESULT vo_filter_set(void* self, const XA_FILTER* f, uint32_t op) { (void)self; (void)f; (void)op; return S_OK; }
static void vo_filter_get(void* self, XA_FILTER* f) { (void)self; if (f) { f->Type = 0; f->Frequency = 1.f; f->OneOverQ = 1.f; } }
static HRESULT vo_ofilter_set(void* self, void* dst, const XA_FILTER* f, uint32_t op) { (void)self; (void)dst; (void)f; (void)op; return S_OK; }
static void vo_ofilter_get(void* self, void* dst, XA_FILTER* f) { (void)dst; vo_filter_get(self, f); }
static HRESULT vo_setvol(void* self, float g, uint32_t op) { VS; (void)op; if (g < -16777216.f || g > 16777216.f) return E_INVALIDARG; v->vol = g; return S_OK; }
static void vo_getvol(void* self, float* g) { VS; if (g) *g = v->vol; }
static HRESULT vo_setchvol(void* self, uint32_t n, const float* g, uint32_t op) {
    VS; (void)op;
    if (!g || n != v->ch) return E_INVALIDARG;
    for (uint32_t i = 0; i < n && i < 8; i++) v->chvol[i] = g[i];
    return S_OK;
}
static void vo_getchvol(void* self, uint32_t n, float* g) { VS; for (uint32_t i = 0; g && i < n && i < 8; i++) g[i] = v->chvol[i]; }
static HRESULT vo_setmatrix(void* self, void* dst, uint32_t sc, uint32_t dc, const float* m, uint32_t op) {
    VS; (void)dst; (void)op;
    if (!m || sc != v->ch || sc > 8 || !dc) return E_INVALIDARG;
    // folded onto two outputs (the mastering voice is stereo)
    for (uint32_t s = 0; s < sc; s++) {
        v->matrix[0 * sc + s] = m[0 * sc + s];
        v->matrix[1 * sc + s] = dc > 1 ? m[1 * sc + s] : m[s];
        if (dc > 2) { float c = m[2 * sc + s] * 0.7071f; v->matrix[s] += c; v->matrix[sc + s] += c; }
    }
    v->has_matrix = 1;
    return S_OK;
}
static HRESULT vo_getmatrix(void* self, void* dst, uint32_t sc, uint32_t dc, float* m) {
    VS; (void)dst;
    if (!m) return E_INVALIDARG;
    for (uint32_t d = 0; d < dc; d++) for (uint32_t s = 0; s < sc; s++)
        m[d * sc + s] = d < 2 && s < v->ch && v->has_matrix ? v->matrix[d * v->ch + s] : (d < 2 && (v->ch == 1 || s == d) ? 1.f : 0.f);
    return S_OK;
}
static void vo_destroy(void* self) {
    VS;
    engine_t* e = v->e;
    elock(e);
    voice_t** pp = &e->voices;
    while (*pp && *pp != v) pp = &(*pp)->next;
    if (*pp) *pp = v->next;
    if (e->master == v) e->master = NULL;
    for (voice_t* o = e->voices; o; o = o->next) if (o->out == v) o->out = v->out;
    eunlock(e);
    cx_free(v);
}
// source voices
static HRESULT sv_start(void* self, uint32_t flags, uint32_t op) { VS; (void)flags; (void)op; elock(v->e); v->started = 1; eunlock(v->e); return S_OK; }
static HRESULT sv_stop(void* self, uint32_t flags, uint32_t op) { VS; (void)flags; (void)op; elock(v->e); v->started = 0; eunlock(v->e); return S_OK; }
static HRESULT sv_submit(void* self, const XA_BUFFER* b, const void* wma) {
    VS;
    if (!b || wma) return E_INVALIDARG;
    uint32_t fb = (uint32_t)pxfmt_bytes(&v->f);
    if (!b->pAudioData || !b->AudioBytes || b->AudioBytes % fb) return XAUDIO2_E_INVALID_CALL;
    elock(v->e);
    if (v->qn >= XAUDIO2_MAX_QUEUED_BUFFERS) { eunlock(v->e); return XAUDIO2_E_INVALID_CALL; }
    v->q[(v->qh + v->qn) % XAUDIO2_MAX_QUEUED_BUFFERS] = *b;
    v->qn++;
    eunlock(v->e);
    return S_OK;
}
static HRESULT sv_flush(void* self) {
    VS;
    elock(v->e);
    // the buffer being played stays; the rest come back now, as Windows does
    int keep = v->inbuf ? 1 : 0;
    while (v->qn > keep) {
        int i = (v->qh + v->qn - 1) % XAUDIO2_MAX_QUEUED_BUFFERS;
        v->qn--;
        CALLV(v, BufferEnd, v->q[i].pContext);
    }
    eunlock(v->e);
    return S_OK;
}
static HRESULT sv_discontinuity(void* self) { VS; elock(v->e); if (v->qn) v->q[(v->qh + v->qn - 1) % XAUDIO2_MAX_QUEUED_BUFFERS].Flags |= XAUDIO2_END_OF_STREAM; eunlock(v->e); return S_OK; }
static HRESULT sv_exitloop(void* self, uint32_t op) { VS; (void)op; v->exit_loop = 1; return S_OK; }
static void sv_state(void* self, XA_STATE* s, uint32_t flags) {
    VS;
    if (!s) return;
    elock(v->e);
    s->ctx = v->qn ? v->q[v->qh].pContext : NULL;
    s->queued = (uint32_t)v->qn;
    s->played = flags & XAUDIO2_VOICE_NOSAMPLESPLAYED ? 0 : v->played;
    eunlock(v->e);
}
static HRESULT sv_setratio(void* self, float r, uint32_t op) { VS; (void)op; if (r < 1.f / 1024 || r > 1024.f) return E_INVALIDARG; v->fratio = r; return S_OK; }
static void sv_getratio(void* self, float* r) { VS; if (r) *r = (float)v->fratio; }
static HRESULT sv_setrate(void* self, uint32_t rate) { VS; if (!rate || rate > 200000) return E_INVALIDARG; v->rate = rate; v->f.rate = rate; return S_OK; }
static HRESULT mv_mask(void* self, DWORD* m) { (void)self; if (m) *m = 3; return S_OK; }

#define VOICE_COMMON vo_details, vo_outputs, vo_effects, vo_effect_onoff, vo_effect_onoff, vo_effect_state, vo_effect_set, vo_effect_get, \
    vo_filter_set, vo_filter_get, vo_ofilter_set, vo_ofilter_get, vo_setvol, vo_getvol, vo_setchvol, vo_getchvol, vo_setmatrix, vo_getmatrix, vo_destroy
static void* const SOURCE_V[] = { VOICE_COMMON, sv_start, sv_stop, sv_submit, sv_flush, sv_discontinuity, sv_exitloop, sv_state, sv_setratio, sv_getratio, sv_setrate };
static void* const SUBMIX_V[] = { VOICE_COMMON };
static void* const MASTER_V[] = { VOICE_COMMON, mv_mask };

static voice_t* voice_new(engine_t* e, int kind, uint32_t ch, uint32_t rate) {
    voice_t* v = (voice_t*)cx_alloc(sizeof *v);
    if (!v) return NULL;
    v->v = kind == V_SOURCE ? (const void*)SOURCE_V : kind == V_SUBMIX ? (const void*)SUBMIX_V : (const void*)MASTER_V;
    v->kind = kind; v->e = e; v->ch = ch ? ch : 2; v->rate = rate ? rate : PXAU_RATE;
    v->vol = 1.f; v->fratio = 1.0;
    for (int i = 0; i < 8; i++) v->chvol[i] = 1.f;
    elock(e);
    v->next = e->voices; e->voices = v;
    eunlock(e);
    return v;
}

// --- IXAudio2 --------------------------------------------------------------------------------
static const GUID IID_IXAudio2_9 = GUIDV(0x2B02E3CF, 0x2E0B, 0x4EC3, 0xBE, 0x45, 0x1B, 0x2A, 0x3F, 0xE7, 0x21, 0x0D);
static const GUID IID_IXAudio2_8 = GUIDV(0x60D8DAC8, 0x5AA1, 0x4E8E, 0xB5, 0x97, 0x2F, 0x5E, 0x28, 0x83, 0xD4, 0x84);
#define ES engine_t* e = (engine_t*)self
static HRESULT x_qi(void* self, REFIID r, void** o) {
    ES;
    if (!o) return E_POINTER;
    if (guid_eq(r, &IID_IUnknown_) || guid_eq(r, &IID_IXAudio2_9) || guid_eq(r, &IID_IXAudio2_8)) { __atomic_add_fetch(&e->refs, 1, __ATOMIC_ACQ_REL); *o = self; return S_OK; }
    *o = NULL;
    return E_NOINTERFACE;
}
static uint32_t x_addref(void* self) { ES; return __atomic_add_fetch(&e->refs, 1, __ATOMIC_ACQ_REL); }
static uint32_t x_release(void* self) {
    ES;
    uint32_t n = __atomic_sub_fetch(&e->refs, 1, __ATOMIC_ACQ_REL);
    if (!n) {
        e->quit = 1;
        if (e->th) { WaitForSingleObject(e->th, 500); CloseHandle(e->th); }
        pxau_close(&e->au);
        while (e->voices) { voice_t* v = e->voices; e->voices = v->next; cx_free(v); }
        cx_free(e);
    }
    return n;
}
static HRESULT x_register(void* self, const XA_ENGINE_CB* const* cb) {
    ES;
    if (!cb) return E_INVALIDARG;
    elock(e);
    if (e->necb < 8) e->ecb[e->necb++] = cb;
    eunlock(e);
    return S_OK;
}
static void x_unregister(void* self, const XA_ENGINE_CB* const* cb) {
    ES;
    elock(e);
    for (int i = 0; i < e->necb; i++) if (e->ecb[i] == cb) { e->ecb[i] = e->ecb[--e->necb]; break; }
    eunlock(e);
}
static HRESULT x_source(void* self, void** out, const WAVEFORMATEX* fmt, uint32_t flags, float maxratio, const XA_VOICE_CB* const* cb, const XA_SENDS* sends, const void* fx) {
    ES; (void)flags; (void)maxratio; (void)fx;
    if (!out || !fmt) return E_INVALIDARG;
    *out = NULL;
    pxfmt_t f;
    if (!pxfmt_of(fmt, &f)) return XAUDIO2_E_INVALID_CALL;        // ADPCM, xWMA: not here
    if (!e->master) return XAUDIO2_E_INVALID_CALL;
    voice_t* v = voice_new(e, V_SOURCE, f.ch, f.rate);
    if (!v) return E_OUTOFMEMORY;
    v->f = f; v->cb = cb;
    if (sends) vo_outputs(v, sends);
    *out = v;
    return S_OK;
}
static HRESULT x_submix(void* self, void** out, uint32_t ch, uint32_t rate, uint32_t flags, uint32_t stage, const XA_SENDS* sends, const void* fx) {
    ES; (void)flags; (void)stage; (void)fx;
    if (!out || !ch) return E_INVALIDARG;
    if (!e->master) return XAUDIO2_E_INVALID_CALL;
    voice_t* v = voice_new(e, V_SUBMIX, ch, rate);
    if (!v) return E_OUTOFMEMORY;
    if (sends) vo_outputs(v, sends);
    *out = v;
    return S_OK;
}
static HRESULT x_master(void* self, void** out, uint32_t ch, uint32_t rate, uint32_t flags, const WCHAR* dev, const void* fx, int category) {
    ES; (void)flags; (void)dev; (void)fx; (void)category;
    if (!out) return E_INVALIDARG;
    if (e->master) return XAUDIO2_E_INVALID_CALL;
    voice_t* v = voice_new(e, V_MASTER, ch ? ch : 2, rate ? rate : PXAU_RATE);
    if (!v) return E_OUTOFMEMORY;
    e->master = v;
    *out = v;
    return S_OK;
}
static HRESULT x_startengine(void* self) { ES; e->running = 1; pxau_play(&e->au, 1); return S_OK; }
static void x_stopengine(void* self) { ES; e->running = 0; pxau_play(&e->au, 0); }
static HRESULT x_commit(void* self, uint32_t op) { (void)self; (void)op; return S_OK; }
static void x_perf(void* self, uint8_t* d) {
    ES;
    if (!d) return;
    pxw_memset(d, 0, 64);
    uint32_t act = 0, tot = 0;
    for (voice_t* v = e->voices; v; v = v->next) if (v->kind == V_SOURCE) { tot++; act += v->started; }
    uint32_t lat = pxau_fill(&e->au);
    pxw_memcpy(d + 28, &lat, 4);      // CurrentLatencyInSamples
    pxw_memcpy(d + 36, &act, 4);      // ActiveSourceVoiceCount
    pxw_memcpy(d + 40, &tot, 4);      // TotalSourceVoiceCount
}
static void x_debug(void* self, const void* cfg, void* r) { (void)self; (void)cfg; (void)r; }
static void* const XAUDIO2_V[] = { x_qi, x_addref, x_release, x_register, x_unregister, x_source, x_submix, x_master,
                                   x_startengine, x_stopengine, x_commit, x_perf, x_debug };

EXPORT HRESULT XAudio2Create(void** out, uint32_t flags, uint32_t proc) {
    (void)flags; (void)proc;
    if (!out) return E_INVALIDARG;
    *out = NULL;
    engine_t* e = (engine_t*)cx_alloc(sizeof *e);
    if (!e) return E_OUTOFMEMORY;
    e->v = XAUDIO2_V; e->refs = 1; e->running = 1;
    if (!pxau_open(&e->au, "xaudio2")) { cx_free(e); return E_OUTOFMEMORY; }
    pxau_play(&e->au, 1);
    e->th = CreateThread(NULL, 0, engine_run, e, 0, NULL);
    *out = e;
    return S_OK;
}
EXPORT HRESULT XAudio2CreateWithVersionInfo(void** out, uint32_t flags, uint32_t proc, DWORD ntddi) { (void)ntddi; return XAudio2Create(out, flags, proc); }
EXPORT HRESULT CreateAudioReverb(void** out) { if (out) *out = NULL; return E_NOTIMPL; }
EXPORT HRESULT CreateAudioVolumeMeter(void** out) { if (out) *out = NULL; return E_NOTIMPL; }
EXPORT HRESULT CreateFX(REFCLSID c, void** out, const void* init, uint32_t n) { (void)c; (void)init; (void)n; if (out) *out = NULL; return E_NOTIMPL; }

// --- X3DAudio: distance and direction into an output matrix ---------------------------------------
#pragma pack(push, 1)
typedef struct { float x, y, z; } V3;
typedef struct { V3 front, top, pos, vel; void* cone; } X3D_LISTENER;
typedef struct {
    void* cone; V3 front, top, pos, vel;
    float inner_radius, inner_angle; uint32_t ch; float ch_radius; float* azimuths;
    void *vol_curve, *lfe_curve, *lpf_direct, *lpf_reverb, *reverb_curve;
    float curve_scale, doppler_scale;
} X3D_EMITTER;
typedef struct {
    float* matrix; float* delays; uint32_t src, dst;
    float lpf_direct, lpf_reverb, reverb, doppler, angle, distance, emitter_vel, listener_vel;
} X3D_DSP;
typedef struct { uint32_t mask; float speed; } X3D_HANDLE;   // the caller's 20 bytes
#pragma pack(pop)
static float dot3(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static float len3(V3 a) { float s = dot3(a, a), r = s > 0 ? s : 0; float x = r > 1 ? r : 1; for (int i = 0; i < 24; i++) x = 0.5f * (x + r / x); return r > 0 ? x : 0; }
EXPORT HRESULT X3DAudioInitialize(uint32_t mask, float speed, void* h) {
    if (!h) return E_INVALIDARG;
    X3D_HANDLE* x = (X3D_HANDLE*)h;
    x->mask = mask; x->speed = speed > 0 ? speed : 343.5f;
    return S_OK;
}
EXPORT void X3DAudioCalculate(const void* h, const X3D_LISTENER* l, const X3D_EMITTER* e, uint32_t flags, X3D_DSP* d) {
    (void)flags;
    const X3D_HANDLE* x = (const X3D_HANDLE*)h;
    if (!l || !e || !d) return;
    V3 rel = { e->pos.x - l->pos.x, e->pos.y - l->pos.y, e->pos.z - l->pos.z };
    float dist = len3(rel), scale = e->curve_scale > 0 ? e->curve_scale : 1.f;
    float g = dist <= scale ? 1.f : scale / dist;                  // the default curve: inverse distance
    // the listener's right (Direct3D's left-handed axes): top x front
    V3 right = { l->top.y * l->front.z - l->top.z * l->front.y, l->top.z * l->front.x - l->top.x * l->front.z, l->top.x * l->front.y - l->top.y * l->front.x };
    float rl = len3(right);
    float pan = dist > 1e-4f && rl > 1e-4f ? dot3(rel, right) / (dist * rl) : 0.f;
    if (pan > 1) pan = 1; if (pan < -1) pan = -1;
    float L = g * len3((V3){ (1 - pan) * 0.5f, 0, 0 }), R = g * len3((V3){ (1 + pan) * 0.5f, 0, 0 });
    if (d->matrix) for (uint32_t s = 0; s < d->src; s++) for (uint32_t k = 0; k < d->dst; k++)
        d->matrix[k * d->src + s] = k == 0 ? L : k == 1 ? R : 0.f;
    if (d->delays) for (uint32_t k = 0; k < d->dst; k++) d->delays[k] = 0;
    float sp = x && x->speed > 0 ? x->speed : 343.5f;
    float ve = dist > 1e-4f ? -dot3(e->vel, rel) / dist : 0, vl = dist > 1e-4f ? -dot3(l->vel, rel) / dist : 0;
    float ds = e->doppler_scale > 0 ? e->doppler_scale : 1.f;
    float dop = (sp - vl * ds) / (sp - ve * ds);
    d->doppler = dop > 0.5f && dop < 2.f ? dop : 1.f;
    d->lpf_direct = 1.f; d->lpf_reverb = 1.f; d->reverb = 0.f;
    d->distance = dist; d->emitter_vel = ve; d->listener_vel = vl;
    float fz = dot3(rel, l->front);
    d->angle = dist > 1e-4f ? (fz / dist > 0.999f ? 0 : 1.5708f * (1 - fz / dist)) : 0;
}
