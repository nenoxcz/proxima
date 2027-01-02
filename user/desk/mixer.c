// mixer.c - the desktop's sound output (stage 81, Sound Hop).
//
// Before this stage the music player wrote straight into the AC'97 queue
// that the kernel lends the program owning the screen. Now one thread owns
// that queue. It keeps about 64 ms queued there and fills it from the music
// player's ring and from each program's ring (a window made with
// WND_F_AUDIO, whose memory the kernel maps here: nothing is copied through
// the kernel but the mixed result). Sums saturate; the system volume (P.volume)
// scales the programs (the player already scales its music).
#include <string.h>
#include <pthread.h>
#include "desk.h"
#include "mixer.h"
#include "../../abi/pxwnd.h"

enum { RING = 16384, TARGET = 3072, MAXS = 32 };

#ifndef DESK_HOST
static int16_t music[RING * 2];
static volatile uint32_t m_wr, m_rd;          // frames; the player moves wr, the mixer rd
static volatile int m_stop;                   // the player asked for silence: drop what waits

typedef struct { void* volatile va; volatile int busy; uint32_t pid; uint32_t last_wr; int live; } stream_t;
static stream_t st[MAXS];
static int started;
static volatile int dev_ok = 1;

static void start(void);

long mix_music_write(const int16_t* pcm, uint32_t n) {
    start();
    if (!dev_ok) return -1;
    uint32_t wr = m_wr, rd = __atomic_load_n(&m_rd, __ATOMIC_ACQUIRE);
    uint32_t room = RING - (wr - rd);
    if (n > room) return 0;      // all or nothing, as the kernel's queue
    for (uint32_t i = 0; i < n; i++) {
        uint32_t k = (wr + i) % RING;
        music[2 * k] = pcm[2 * i];
        music[2 * k + 1] = pcm[2 * i + 1];
    }
    __atomic_store_n(&m_wr, wr + n, __ATOMIC_RELEASE);
    return n;
}
void mix_music_stop(void) { start(); m_stop = 1; __atomic_store_n(&m_rd, m_wr, __ATOMIC_RELEASE); }
long mix_music_queued(void) {
    start();
    long q = sys_desk(DESK_PCM_QUEUED, NULL);
    if (q < 0) return q;
    // what the device holds is mostly music while music plays
    return (long)(m_wr - __atomic_load_n(&m_rd, __ATOMIC_ACQUIRE)) + q;
}

void mix_stream_set(int slot, void* va, uint32_t pid) {
    if (slot < 0 || slot >= MAXS) return;
    start();
    st[slot].pid = pid;
    st[slot].live = 0;
    __atomic_store_n(&st[slot].va, va, __ATOMIC_RELEASE);
}
void mix_stream_gone(int slot) {
    if (slot < 0 || slot >= MAXS) return;
    __atomic_store_n(&st[slot].va, NULL, __ATOMIC_RELEASE);
    while (__atomic_load_n(&st[slot].busy, __ATOMIC_ACQUIRE)) px_sleep(1);
    st[slot].live = 0;
}
int mix_streams_playing(void) {
    int n = 0;
    for (int i = 0; i < MAXS; i++) n += st[i].live;
    return n;
}

static int16_t sat(int v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : (int16_t)v; }

static void* worker(void* unused) {
    (void)unused;
    static int32_t acc[DESK_PCM_MAX_FRAMES * 2];
    static int16_t out[DESK_PCM_MAX_FRAMES * 2];
    for (;;) {
        long q = sys_desk(DESK_PCM_QUEUED, NULL);
        if (q < 0) { dev_ok = 0; px_sleep(50); continue; }
        dev_ok = 1;
        if (m_stop) { m_stop = 0; sys_desk(DESK_PCM_STOP, NULL); q = 0; }
        uint32_t want = q < TARGET ? (uint32_t)(TARGET - q) : 0;
        if (want > DESK_PCM_MAX_FRAMES) want = DESK_PCM_MAX_FRAMES;
        uint32_t got = 0;
        if (want >= 128) {
            memset(acc, 0, want * 2 * sizeof acc[0]);
            // the music
            uint32_t rd = m_rd, wr = __atomic_load_n(&m_wr, __ATOMIC_ACQUIRE);
            uint32_t n = wr - rd < want ? wr - rd : want;
            for (uint32_t i = 0; i < n; i++) {
                uint32_t k = (rd + i) % RING;
                acc[2 * i] += music[2 * k];
                acc[2 * i + 1] += music[2 * k + 1];
            }
            __atomic_store_n(&m_rd, rd + n, __ATOMIC_RELEASE);
            got = n;
            // the programs
            int gain = (P.volume * 65536 + 50) / 100;
            for (int s = 0; s < MAXS; s++) {
                __atomic_store_n(&st[s].busy, 1, __ATOMIC_SEQ_CST);
                px_wnd_audio_t* a = __atomic_load_n(&st[s].va, __ATOMIC_ACQUIRE);
                if (!a || a->magic != PXAU_MAGIC || a->cap < 256 || a->cap > (2u << 20) / 4 || !a->playing) {
                    __atomic_store_n(&st[s].busy, 0, __ATOMIC_RELEASE);
                    st[s].live = 0;
                    continue;
                }
                uint32_t cap = a->cap, ard = a->rd, awr = __atomic_load_n(&a->wr, __ATOMIC_ACQUIRE);
                uint32_t have = awr - ard;
                if (have > cap) { ard = awr - cap; have = cap; }    // a program that ran ahead: keep the newest
                uint32_t k = have < want ? have : want;
                if (k < want && have) a->underruns++;
                const int16_t* d = (const int16_t*)((const uint8_t*)a + PXAU_DATA);
                int64_t g = (int64_t)(a->vol > 65536 ? 65536 : a->vol) * gain >> 16;
                for (uint32_t i = 0; i < k; i++) {
                    uint32_t j = (ard + i) % cap;
                    acc[2 * i] += (int32_t)(d[2 * j] * g >> 16);
                    acc[2 * i + 1] += (int32_t)(d[2 * j + 1] * g >> 16);
                }
                __atomic_store_n(&a->rd, ard + k, __ATOMIC_RELEASE);
                st[s].live = k > 0;
                if (k > got) got = k;
                __atomic_store_n(&st[s].busy, 0, __ATOMIC_RELEASE);
            }
            // a program that plays keeps the queue full, with silence where others are short
            if (got && got < want && mix_streams_playing()) got = want;
        }
        if (got) {
            for (uint32_t i = 0; i < 2 * got; i++) out[i] = sat(acc[i]);
            px_desk_pcm_t wr = { (uint64_t)(uintptr_t)out, got, 0 };
            sys_desk(DESK_PCM_WRITE, &wr);
        }
        px_sleep(got ? 4 : 8);
    }
    return NULL;
}

static void start(void) {
    if (__atomic_exchange_n(&started, 1, __ATOMIC_ACQ_REL)) return;
    pthread_t t;
    if (pthread_create(&t, NULL, worker, NULL) == 0) pthread_detach(t);
}
#else
long mix_music_write(const int16_t* pcm, uint32_t n) { (void)pcm; return n; }
void mix_music_stop(void) {}
long mix_music_queued(void) { return -1; }
void mix_stream_set(int slot, void* va, uint32_t pid) { (void)slot; (void)va; (void)pid; }
void mix_stream_gone(int slot) { (void)slot; }
int mix_streams_playing(void) { return 0; }
#endif
