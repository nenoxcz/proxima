// Stage 81 (Sound Hop): a program's way to the speakers, shared by
// MMDEVAPI (WASAPI), WINMM, XAUDIO2 and DSOUND.
//
// Each stream is a window the desktop never shows (WND_F_AUDIO): its memory
// is a ring of 48 kHz stereo 16-bit frames that the desktop's mixer reads
// (abi/pxwnd.h, px_wnd_audio_t). What a program hands over in its own format
// (8/16/24/32-bit or float samples, any number of channels, any rate) is
// turned into that here: channels folded to two, then a linear resampler.
#ifndef PXAUDIO_H
#define PXAUDIO_H
#include "pxcom.h"
#include "../abi/pxwnd.h"

// the MSVC target asks every DLL that uses floating point for this symbol
int _fltused = 0;

#define PXAU_RATE 48000
#define PXAU_CAP  48000            // one second: the stream decides how far ahead it writes

typedef struct { px_wnd_audio_t* a; uint32_t id; } pxau_t;

static int pxau_open(pxau_t* s, const char* what) {
    px_wnd_new_t n;
    pxw_memset(&n, 0, sizeof n);
    n.x = n.y = -1;
    n.w = 1024; n.h = 512; n.nbuf = 1;   // 2 MB: the header and the ring
    n.flags = WND_F_AUDIO;
    for (int i = 0; what && what[i] && i < 63; i++) n.title[i] = what[i];
    int64_t r = q4(SYS_WND, WND_CREATE, (int64_t)(uintptr_t)&n, 0, 0);
    if (r <= 0 || !n.va) { s->a = NULL; return 0; }
    s->id = n.id;
    s->a = (px_wnd_audio_t*)(uintptr_t)n.va;
    s->a->rate = PXAU_RATE; s->a->chans = 2; s->a->cap = PXAU_CAP;
    s->a->wr = s->a->rd = 0; s->a->vol = 65536; s->a->playing = 0;
    __atomic_store_n(&s->a->magic, PXAU_MAGIC, __ATOMIC_RELEASE);
    return 1;
}
static void pxau_close(pxau_t* s) {
    if (!s->a) return;
    s->a->playing = 0;
    q4(SYS_WND, WND_DESTROY, s->id, 0, 0);
    s->a = NULL;
}
static inline uint32_t pxau_fill(const pxau_t* s) { return s->a ? s->a->wr - __atomic_load_n(&s->a->rd, __ATOMIC_ACQUIRE) : 0; }
static inline uint32_t pxau_played(const pxau_t* s) { return s->a ? __atomic_load_n(&s->a->rd, __ATOMIC_ACQUIRE) : 0; }
static inline void pxau_play(pxau_t* s, int on) { if (s->a) s->a->playing = on; }
// forget what waits (a reset): the next write starts where the desktop is
static inline void pxau_flush(pxau_t* s) { if (s->a) s->a->wr = __atomic_load_n(&s->a->rd, __ATOMIC_ACQUIRE); }
static void pxau_write(pxau_t* s, const int16_t* st, uint32_t n) {
    if (!s->a) return;
    px_wnd_audio_t* a = s->a;
    int16_t* d = (int16_t*)((uint8_t*)a + PXAU_DATA);
    uint32_t wr = a->wr, room = a->cap - (wr - __atomic_load_n(&a->rd, __ATOMIC_ACQUIRE));
    if (n > room) n = room;
    for (uint32_t i = 0; i < n; i++) { uint32_t k = (wr + i) % a->cap; d[2 * k] = st[2 * i]; d[2 * k + 1] = st[2 * i + 1]; }
    __atomic_store_n(&a->wr, wr + n, __ATOMIC_RELEASE);
}
static inline int16_t pxau_s16(float v) {
    v *= 32767.f;
    return v > 32767.f ? 32767 : v < -32768.f ? -32768 : (int16_t)(v < 0 ? v - 0.5f : v + 0.5f);
}

// --- a program's format ------------------------------------------------------------
typedef struct { int fl, bits, ch; uint32_t rate; } pxfmt_t;   // fl: float samples

static int pxfmt_of(const WAVEFORMATEX* w, pxfmt_t* f) {
    if (!w || !w->nChannels || w->nChannels > 8 || !w->nSamplesPerSec || w->nSamplesPerSec > 384000) return 0;
    int tag = w->wFormatTag;
    if (tag == WAVE_FORMAT_EXTENSIBLE && w->cbSize >= 22) {
        GUID sub;
        pxw_memcpy(&sub, (const uint8_t*)w + 24, sizeof sub);    // SubFormat
        tag = guid_eq(&sub, &KSDATAFORMAT_SUBTYPE_IEEE_FLOAT_) ? WAVE_FORMAT_IEEE_FLOAT
            : guid_eq(&sub, &KSDATAFORMAT_SUBTYPE_PCM_) ? WAVE_FORMAT_PCM : 0;
    }
    if (tag == WAVE_FORMAT_IEEE_FLOAT && w->wBitsPerSample == 32) f->fl = 1;
    else if (tag == WAVE_FORMAT_PCM && (w->wBitsPerSample == 8 || w->wBitsPerSample == 16 || w->wBitsPerSample == 24 || w->wBitsPerSample == 32)) f->fl = 0;
    else return 0;
    f->bits = w->wBitsPerSample; f->ch = w->nChannels; f->rate = w->nSamplesPerSec;
    return 1;
}
static inline int pxfmt_bytes(const pxfmt_t* f) { return f->bits / 8 * f->ch; }
// sample c of frame i, as -1..1
static inline float pxfmt_get(const pxfmt_t* f, const uint8_t* p, uint32_t i, int c) {
    const uint8_t* q = p + (size_t)i * pxfmt_bytes(f) + (size_t)c * (f->bits / 8);
    if (f->fl) { float v; pxw_memcpy(&v, q, 4); return v; }
    switch (f->bits) {
    case 8: return ((int)q[0] - 128) / 128.f;
    case 16: return (int16_t)(q[0] | q[1] << 8) / 32768.f;
    case 24: return (int32_t)((uint32_t)q[0] << 8 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 24) / 2147483648.f;
    default: { int32_t v; pxw_memcpy(&v, q, 4); return v / 2147483648.f; }
    }
}
// frame i folded to stereo (the centre and the rest shared out over both)
static inline void pxfmt_stereo(const pxfmt_t* f, const uint8_t* p, uint32_t i, float* l, float* r) {
    if (f->ch == 1) { *l = *r = pxfmt_get(f, p, i, 0); return; }
    float a = pxfmt_get(f, p, i, 0), b = pxfmt_get(f, p, i, 1);
    if (f->ch >= 3) { float c = pxfmt_get(f, p, i, 2) * 0.7071f; a += c; b += c; }
    if (f->ch >= 6) { float sl = pxfmt_get(f, p, i, 4) * 0.7071f, sr = pxfmt_get(f, p, i, 5) * 0.7071f; a += sl; b += sr; }
    else if (f->ch >= 5) { a += pxfmt_get(f, p, i, 3) * 0.7071f; b += pxfmt_get(f, p, i, 4) * 0.7071f; }
    if (f->ch >= 8) { a += pxfmt_get(f, p, i, 6) * 0.7071f; b += pxfmt_get(f, p, i, 7) * 0.7071f; }
    *l = a; *r = b;
}

// --- a linear resampler from the program's rate to 48 kHz ---------------------------
typedef struct { uint32_t step; uint32_t pos; float l0, r0, l1, r1; int primed; } pxrs_t;   // 16.16 steps
static inline void pxrs_init(pxrs_t* r, uint32_t rate) { pxw_memset(r, 0, sizeof *r); r->step = (uint32_t)(((uint64_t)rate << 16) / PXAU_RATE); }
// take n frames of f from p; write up to cap 48 kHz frames to out; returns frames written
static uint32_t pxrs_run(pxrs_t* r, const pxfmt_t* f, const uint8_t* p, uint32_t n, int16_t* out, uint32_t cap, float gain) {
    uint32_t o = 0, i = 0;
    if (r->step == 65536) {
        for (; i < n && o < cap; i++, o++) { float a, b; pxfmt_stereo(f, p, i, &a, &b); out[2 * o] = pxau_s16(a * gain); out[2 * o + 1] = pxau_s16(b * gain); }
        return o;
    }
    while (o < cap) {
        while (r->pos >= 65536 || !r->primed) {
            if (i >= n) return o;
            r->l0 = r->l1; r->r0 = r->r1;
            pxfmt_stereo(f, p, i++, &r->l1, &r->r1);
            if (!r->primed) { r->primed = 1; r->l0 = r->l1; r->r0 = r->r1; r->pos = 65536; continue; }
            r->pos -= 65536;
        }
        float t = r->pos / 65536.f;
        out[2 * o] = pxau_s16((r->l0 + (r->l1 - r->l0) * t) * gain);
        out[2 * o + 1] = pxau_s16((r->r0 + (r->r1 - r->r0) * t) * gain);
        o++;
        r->pos += r->step;
    }
    return o;
}
// 48 kHz frames that n program frames become
static inline uint32_t pxrs_out_for(const pxrs_t* r, uint32_t n) { return (uint32_t)(((uint64_t)n << 16) / (r->step ? r->step : 65536)) + 2; }
#endif
