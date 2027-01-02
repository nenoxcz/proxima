// Stage 81 (Sound Hop): WINMM.DLL, the oldest Windows sound and timer calls,
// which many games import even when they play sound another way: the
// multimedia timer (timeGetTime and friends), waveOut (blocks of samples
// played in order, with a callback or an event as each one finishes), and
// the joystick calls, which find no joystick. Also AVRT's thread calls
// (AVRT.DLL is built from this file too, with PXW_AVRT).
#include "pxaudio.h"

BOOL DllMain(HMODULE m, DWORD why, LPVOID r) { (void)m; (void)why; (void)r; return TRUE; }

#ifdef PXW_AVRT
EXPORT HANDLE AvSetMmThreadCharacteristicsW(const WCHAR* task, DWORD* index) { (void)task; if (index) *index = 1; return (HANDLE)(uintptr_t)1; }
EXPORT HANDLE AvSetMmThreadCharacteristicsA(const char* task, DWORD* index) { (void)task; if (index) *index = 1; return (HANDLE)(uintptr_t)1; }
EXPORT HANDLE AvSetMmMaxThreadCharacteristicsW(const WCHAR* a, const WCHAR* b, DWORD* index) { (void)a; (void)b; if (index) *index = 1; return (HANDLE)(uintptr_t)1; }
EXPORT BOOL AvRevertMmThreadCharacteristics(HANDLE h) { (void)h; return TRUE; }
EXPORT BOOL AvSetMmThreadPriority(HANDLE h, int p) { (void)h; (void)p; return TRUE; }
#else
typedef UINT MMRESULT;
#define MMSYSERR_NOERROR 0
#define MMSYSERR_ERROR 1
#define MMSYSERR_BADDEVICEID 2
#define MMSYSERR_INVALHANDLE 5
#define MMSYSERR_NODRIVER 6
#define MMSYSERR_NOMEM 7
#define MMSYSERR_INVALPARAM 11
#define WAVERR_BADFORMAT 32
#define WAVERR_STILLPLAYING 33
#define WAVERR_UNPREPARED 34
#define TIMERR_NOERROR 0
#define JOYERR_UNPLUGGED 167
#define JOYERR_PARMS 165
#define WAVE_FORMAT_QUERY 0x1
#define CALLBACK_TYPEMASK 0x70000
#define CALLBACK_EVENT    0x50000
#define CALLBACK_FUNCTION 0x30000
#define CALLBACK_THREAD   0x20000
#define CALLBACK_WINDOW   0x10000
#define WOM_OPEN  0x3BB
#define WOM_CLOSE 0x3BC
#define WOM_DONE  0x3BD
#define WHDR_DONE 0x1
#define WHDR_PREPARED 0x2
#define WHDR_BEGINLOOP 0x4
#define WHDR_ENDLOOP 0x8
#define WHDR_INQUEUE 0x10
#define WAVE_MAPPER ((UINT)-1)

// --- the timer ---------------------------------------------------------------------------
static int64_t hz;
EXPORT DWORD timeGetTime(void) {
    int64_t t;
    if (!hz) QueryPerformanceFrequency(&hz);
    QueryPerformanceCounter(&t);
    return hz ? (DWORD)((t / hz) * 1000 + (t % hz) * 1000 / hz) : 0;
}
EXPORT MMRESULT timeBeginPeriod(UINT ms) { (void)ms; return TIMERR_NOERROR; }
EXPORT MMRESULT timeEndPeriod(UINT ms) { (void)ms; return TIMERR_NOERROR; }
typedef struct { UINT wPeriodMin, wPeriodMax; } TIMECAPS;
EXPORT MMRESULT timeGetDevCaps(TIMECAPS* c, UINT n) { if (!c || n < sizeof *c) return MMSYSERR_ERROR; c->wPeriodMin = 1; c->wPeriodMax = 1000000; return TIMERR_NOERROR; }
typedef struct { UINT wType; union { DWORD ms; DWORD sample; DWORD cb; DWORD ticks; } u; DWORD pad[2]; } MMTIME;
EXPORT MMRESULT timeGetSystemTime(MMTIME* t, UINT n) { if (!t || n < 8) return MMSYSERR_ERROR; t->wType = 1; t->u.ms = timeGetTime(); return TIMERR_NOERROR; }
// timeSetEvent: a thread that calls back every delay ms (or once)
typedef void (*TIMECB)(UINT id, UINT msg, DWORD_PTR user, DWORD_PTR r1, DWORD_PTR r2);
typedef struct { UINT id, delay, periodic; TIMECB cb; DWORD_PTR user; volatile int quit; HANDLE th; } mmtimer_t;
static mmtimer_t* timers[16];
static volatile int tlock;
static DWORD timer_run(void* p) {
    mmtimer_t* t = (mmtimer_t*)p;
    DWORD next = timeGetTime() + t->delay;
    while (!t->quit) {
        DWORD now = timeGetTime();
        if ((int32_t)(next - now) > 0) { Sleep((int32_t)(next - now) > 2 ? 1 : 0); continue; }
        if (t->quit) break;
        if (t->cb) t->cb(t->id, 0, t->user, 0, 0);
        if (!t->periodic) break;
        next += t->delay ? t->delay : 1;
    }
    return 0;
}
EXPORT UINT timeSetEvent(UINT delay, UINT res, TIMECB cb, DWORD_PTR user, UINT flags) {
    (void)res;
    if (!cb || (flags & 0x10) || (flags & 0x20)) return 0;      // event and pulse kinds: not here
    cx_lock(&tlock);
    int i = 0;
    while (i < 16 && timers[i]) i++;
    if (i == 16) { cx_unlock(&tlock); return 0; }
    mmtimer_t* t = (mmtimer_t*)cx_alloc(sizeof *t);
    if (!t) { cx_unlock(&tlock); return 0; }
    t->id = (UINT)i + 1; t->delay = delay; t->periodic = flags & 1; t->cb = cb; t->user = user;
    timers[i] = t;
    cx_unlock(&tlock);
    t->th = CreateThread(NULL, 0, timer_run, t, 0, NULL);
    return t->id;
}
EXPORT MMRESULT timeKillEvent(UINT id) {
    if (!id || id > 16) return MMSYSERR_INVALPARAM;
    cx_lock(&tlock);
    mmtimer_t* t = timers[id - 1];
    timers[id - 1] = NULL;
    cx_unlock(&tlock);
    if (!t) return MMSYSERR_INVALPARAM;
    t->quit = 1;
    if (t->th) { WaitForSingleObject(t->th, 500); CloseHandle(t->th); }
    cx_free(t);
    return MMSYSERR_NOERROR;
}

// --- joysticks: none ----------------------------------------------------------------------
EXPORT UINT joyGetNumDevs(void) { return 0; }
EXPORT MMRESULT joyGetPosEx(UINT id, void* info) { (void)id; (void)info; return JOYERR_UNPLUGGED; }
EXPORT MMRESULT joyGetPos(UINT id, void* info) { (void)id; (void)info; return JOYERR_UNPLUGGED; }
EXPORT MMRESULT joyGetDevCapsW(uintptr_t id, void* c, UINT n) { (void)id; (void)c; (void)n; return JOYERR_PARMS; }
EXPORT MMRESULT joyGetDevCapsA(uintptr_t id, void* c, UINT n) { (void)id; (void)c; (void)n; return JOYERR_PARMS; }

// --- waveOut ------------------------------------------------------------------------------
typedef struct wavehdr {
    char* lpData; DWORD dwBufferLength, dwBytesRecorded; DWORD_PTR dwUser; DWORD dwFlags, dwLoops;
    struct wavehdr* lpNext; DWORD_PTR reserved;
} WAVEHDR;
typedef void (*WAVECB)(void* h, UINT msg, DWORD_PTR inst, DWORD_PTR p1, DWORD_PTR p2);
typedef struct {
    uint32_t magic;
    pxau_t au;
    pxfmt_t f;
    pxrs_t rs;
    WAVEFORMATEX wf;
    DWORD cbkind; DWORD_PTR cb, inst;
    volatile int lk, quit, paused;
    WAVEHDR *head, *tail;           // queued, the one playing first
    DWORD off;                      // bytes of head already converted
    uint32_t doneat[64];            // the ring's write count where each converted block ends
    WAVEHDR* donehdr[64];
    int ndone;
    uint64_t bytes;                 // bytes converted, for waveOutGetPosition
    uint32_t base;
    HANDLE th;
} wout_t;
#define WOUT_MAGIC 0x54554F57
static void wcb(wout_t* w, UINT msg, DWORD_PTR p1) {
    DWORD k = w->cbkind & CALLBACK_TYPEMASK;
    if (k == CALLBACK_FUNCTION && w->cb) ((WAVECB)w->cb)(w, msg, w->inst, p1, 0);
    else if (k == CALLBACK_EVENT && w->cb) SetEvent((HANDLE)w->cb);
}
// keeps the ring about 60 ms ahead and tells the program when each block has been heard
static DWORD wout_run(void* p) {
    wout_t* w = (wout_t*)p;
    int16_t tmp[2 * 2048];
    while (!w->quit) {
        WAVEHDR* fin[16]; int nfin = 0;
        cx_lock(&w->lk);
        uint32_t played = pxau_played(&w->au);
        while (w->ndone && (int32_t)(played - w->doneat[0]) >= 0 && nfin < 16) {
            fin[nfin++] = w->donehdr[0];
            for (int i = 1; i < w->ndone; i++) { w->doneat[i - 1] = w->doneat[i]; w->donehdr[i - 1] = w->donehdr[i]; }
            w->ndone--;
        }
        while (!w->paused && w->head && pxau_fill(&w->au) < 2880 && w->ndone < 64) {
            WAVEHDR* h = w->head;
            DWORD left = h->dwBufferLength - w->off, fb = (DWORD)pxfmt_bytes(&w->f);
            uint32_t maxk = (uint32_t)((uint64_t)2000 * w->f.rate / PXAU_RATE);
            uint32_t k = left / fb;
            if (k > maxk) k = maxk ? maxk : 1;
            if (k) {
                uint32_t o = pxrs_run(&w->rs, &w->f, (const uint8_t*)h->lpData + w->off, k, tmp, 2048, 1.f);
                pxau_write(&w->au, tmp, o);
                w->off += k * fb; w->bytes += k * fb;
            }
            if (!k || w->off + fb > h->dwBufferLength) {
                w->head = h->lpNext;
                if (!w->head) w->tail = NULL;
                w->off = 0;
                w->doneat[w->ndone] = w->au.a ? w->au.a->wr : 0;
                w->donehdr[w->ndone++] = h;
            }
        }
        cx_unlock(&w->lk);
        for (int i = 0; i < nfin; i++) {
            fin[i]->dwFlags = (fin[i]->dwFlags & ~WHDR_INQUEUE) | WHDR_DONE;
            wcb(w, WOM_DONE, (DWORD_PTR)fin[i]);
        }
        Sleep(5);
    }
    return 0;
}
EXPORT UINT waveOutGetNumDevs(void) { return 1; }
typedef struct { WORD wMid, wPid; UINT vDriverVersion; WCHAR szPname[32]; DWORD dwFormats; WORD wChannels, wReserved1; DWORD dwSupport; } WAVEOUTCAPSW;
typedef struct { WORD wMid, wPid; UINT vDriverVersion; char szPname[32]; DWORD dwFormats; WORD wChannels, wReserved1; DWORD dwSupport; } WAVEOUTCAPSA;
static const char NAME[] = "Proxima Speakers";
EXPORT MMRESULT waveOutGetDevCapsW(uintptr_t id, WAVEOUTCAPSW* c, UINT n) {
    if (id != 0 && id != WAVE_MAPPER && id != (uintptr_t)-1) return MMSYSERR_BADDEVICEID;
    if (!c || n < sizeof *c) return MMSYSERR_INVALPARAM;
    pxw_memset(c, 0, sizeof *c);
    for (int i = 0; NAME[i]; i++) c->szPname[i] = (WCHAR)NAME[i];
    c->dwFormats = 0xFFFFF; c->wChannels = 2; c->dwSupport = 0x4 | 0x8;   // volume, left and right
    return MMSYSERR_NOERROR;
}
EXPORT MMRESULT waveOutGetDevCapsA(uintptr_t id, WAVEOUTCAPSA* c, UINT n) {
    if (id != 0 && id != WAVE_MAPPER && id != (uintptr_t)-1) return MMSYSERR_BADDEVICEID;
    if (!c || n < sizeof *c) return MMSYSERR_INVALPARAM;
    pxw_memset(c, 0, sizeof *c);
    pxw_memcpy(c->szPname, NAME, sizeof NAME);
    c->dwFormats = 0xFFFFF; c->wChannels = 2; c->dwSupport = 0x4 | 0x8;
    return MMSYSERR_NOERROR;
}
EXPORT MMRESULT waveOutOpen(void** out, UINT id, const WAVEFORMATEX* fmt, DWORD_PTR cb, DWORD_PTR inst, DWORD flags) {
    if (id != 0 && id != WAVE_MAPPER) return MMSYSERR_BADDEVICEID;
    pxfmt_t f;
    if (!pxfmt_of(fmt, &f)) return WAVERR_BADFORMAT;
    if (flags & WAVE_FORMAT_QUERY) return MMSYSERR_NOERROR;
    if (!out) return MMSYSERR_INVALPARAM;
    DWORD k = flags & CALLBACK_TYPEMASK;
    if (k == CALLBACK_THREAD || k == CALLBACK_WINDOW) { if (cb) return MMSYSERR_INVALPARAM; }   // no message loops for sound here
    wout_t* w = (wout_t*)cx_alloc(sizeof *w);
    if (!w) return MMSYSERR_NOMEM;
    w->magic = WOUT_MAGIC; w->f = f; pxw_memcpy(&w->wf, fmt, sizeof w->wf);
    w->cbkind = k; w->cb = cb; w->inst = inst;
    pxrs_init(&w->rs, f.rate);
    if (!pxau_open(&w->au, "waveout")) { cx_free(w); return MMSYSERR_NODRIVER; }
    pxau_play(&w->au, 1);
    w->th = CreateThread(NULL, 0, wout_run, w, 0, NULL);
    *out = w;
    wcb(w, WOM_OPEN, 0);
    return MMSYSERR_NOERROR;
}
static wout_t* W(void* h) { wout_t* w = (wout_t*)h; return w && w->magic == WOUT_MAGIC ? w : NULL; }
EXPORT MMRESULT waveOutPrepareHeader(void* h, WAVEHDR* hd, UINT n) { if (!W(h)) return MMSYSERR_INVALHANDLE; if (!hd || n < sizeof *hd) return MMSYSERR_INVALPARAM; hd->dwFlags |= WHDR_PREPARED; hd->dwFlags &= ~WHDR_DONE; return MMSYSERR_NOERROR; }
EXPORT MMRESULT waveOutUnprepareHeader(void* h, WAVEHDR* hd, UINT n) {
    if (!W(h)) return MMSYSERR_INVALHANDLE;
    if (!hd || n < sizeof *hd) return MMSYSERR_INVALPARAM;
    if (hd->dwFlags & WHDR_INQUEUE) return WAVERR_STILLPLAYING;
    hd->dwFlags &= ~WHDR_PREPARED;
    return MMSYSERR_NOERROR;
}
EXPORT MMRESULT waveOutWrite(void* h, WAVEHDR* hd, UINT n) {
    wout_t* w = W(h);
    if (!w) return MMSYSERR_INVALHANDLE;
    if (!hd || n < sizeof *hd) return MMSYSERR_INVALPARAM;
    if (!(hd->dwFlags & WHDR_PREPARED)) return WAVERR_UNPREPARED;
    hd->dwFlags = (hd->dwFlags & ~WHDR_DONE) | WHDR_INQUEUE;
    hd->lpNext = NULL;
    cx_lock(&w->lk);
    if (w->tail) w->tail->lpNext = hd; else w->head = hd;
    w->tail = hd;
    cx_unlock(&w->lk);
    return MMSYSERR_NOERROR;
}
EXPORT MMRESULT waveOutPause(void* h) { wout_t* w = W(h); if (!w) return MMSYSERR_INVALHANDLE; w->paused = 1; pxau_play(&w->au, 0); return MMSYSERR_NOERROR; }
EXPORT MMRESULT waveOutRestart(void* h) { wout_t* w = W(h); if (!w) return MMSYSERR_INVALHANDLE; w->paused = 0; pxau_play(&w->au, 1); return MMSYSERR_NOERROR; }
EXPORT MMRESULT waveOutReset(void* h) {
    wout_t* w = W(h);
    if (!w) return MMSYSERR_INVALHANDLE;
    WAVEHDR* back[128]; int nb = 0;
    cx_lock(&w->lk);
    for (int i = 0; i < w->ndone && nb < 128; i++) back[nb++] = w->donehdr[i];
    for (WAVEHDR* x = w->head; x && nb < 128; x = x->lpNext) back[nb++] = x;
    w->ndone = 0; w->head = w->tail = NULL; w->off = 0;
    pxau_flush(&w->au);
    w->bytes = 0; w->base = pxau_played(&w->au);
    pxrs_init(&w->rs, w->f.rate);
    cx_unlock(&w->lk);
    for (int i = 0; i < nb; i++) { back[i]->dwFlags = (back[i]->dwFlags & ~WHDR_INQUEUE) | WHDR_DONE; wcb(w, WOM_DONE, (DWORD_PTR)back[i]); }
    return MMSYSERR_NOERROR;
}
EXPORT MMRESULT waveOutClose(void* h) {
    wout_t* w = W(h);
    if (!w) return MMSYSERR_INVALHANDLE;
    if (w->head) return WAVERR_STILLPLAYING;
    w->quit = 1;
    if (w->th) { WaitForSingleObject(w->th, 500); CloseHandle(w->th); }
    pxau_close(&w->au);
    wcb(w, WOM_CLOSE, 0);
    w->magic = 0;
    cx_free(w);
    return MMSYSERR_NOERROR;
}
EXPORT MMRESULT waveOutGetPosition(void* h, MMTIME* t, UINT n) {
    wout_t* w = W(h);
    if (!w) return MMSYSERR_INVALHANDLE;
    if (!t || n < 8) return MMSYSERR_INVALPARAM;
    uint64_t f = (uint64_t)(uint32_t)(pxau_played(&w->au) - w->base) * w->f.rate / PXAU_RATE;
    uint64_t b = f * pxfmt_bytes(&w->f);
    if (b > w->bytes) b = w->bytes;
    if (t->wType == 2) t->u.sample = (DWORD)(b / pxfmt_bytes(&w->f));        // TIME_SAMPLES
    else if (t->wType == 1) t->u.ms = (DWORD)(b * 1000 / ((uint64_t)w->f.rate * pxfmt_bytes(&w->f)));
    else { t->wType = 4; t->u.cb = (DWORD)b; }                              // TIME_BYTES
    return MMSYSERR_NOERROR;
}
EXPORT MMRESULT waveOutGetVolume(void* h, DWORD* v) {
    wout_t* w = W(h);
    if (!v) return MMSYSERR_INVALPARAM;
    uint32_t x = w && w->au.a ? w->au.a->vol : 65536;
    x = x >= 65536 ? 0xFFFF : x;
    *v = x | x << 16;
    return MMSYSERR_NOERROR;
}
EXPORT MMRESULT waveOutSetVolume(void* h, DWORD v) {
    wout_t* w = W(h);
    if (w && w->au.a) w->au.a->vol = (((v & 0xFFFF) + (v >> 16)) / 2) + 1;
    return MMSYSERR_NOERROR;
}
EXPORT MMRESULT waveOutGetID(void* h, UINT* id) { if (!W(h)) return MMSYSERR_INVALHANDLE; if (id) *id = 0; return MMSYSERR_NOERROR; }
EXPORT MMRESULT waveOutGetErrorTextA(MMRESULT e, char* s, UINT n) { (void)e; if (s && n) s[0] = 0; return MMSYSERR_NOERROR; }
EXPORT MMRESULT waveOutMessage(void* h, UINT m, DWORD_PTR a, DWORD_PTR b) { (void)h; (void)m; (void)a; (void)b; return MMSYSERR_NOERROR; }
// nothing to record from
EXPORT UINT waveInGetNumDevs(void) { return 0; }
EXPORT UINT midiOutGetNumDevs(void) { return 0; }
EXPORT UINT mixerGetNumDevs(void) { return 0; }
// PlaySound: not here yet (no file or resource sounds)
EXPORT BOOL PlaySoundA(const char* s, HMODULE m, DWORD f) { (void)s; (void)m; (void)f; return FALSE; }
EXPORT BOOL PlaySoundW(const WCHAR* s, HMODULE m, DWORD f) { (void)s; (void)m; (void)f; return FALSE; }
#endif
