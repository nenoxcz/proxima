// Intel High Definition Audio: PCM out for machines without an AC'97 chip
// (laptops from the last twenty years, the ASUS UX305CA among them; QEMU
// -device intel-hda -device hda-output). Written from the public Intel HDA
// specification (rev 1.0a): CORB/RIRB command rings polled without
// interrupts, one output stream of 48 kHz stereo s16 on a 64 KB ring, and the
// codec walked for a path from a DAC to every speaker, headphone and line out
// pin. It answers the same DESK_PCM operations as the AC'97 driver; snd_*
// below picks whichever chip the machine has. Everything here is cold code
// (.pxl_text5) and set up on the desktop's first claim, not at boot.
#include <stddef.h>
#include "ac97.h"
#include "pxdesk.h"
#include "mm.h"
#include "pci.h"
#include "px_cold.h"
#include "serial.h"
#include "smp.h"
#include "syscall.h"

#define HDA_LATE PX_LATE5
#define HDA_BSS PX_BSS_LATE15

enum {
    GCAP = 0x00, GCTL = 0x08, STATESTS = 0x0e, INTCTL = 0x20,
    CORBLBASE = 0x40, CORBUBASE = 0x44, CORBWP = 0x48, CORBRP = 0x4a, CORBCTL = 0x4c, CORBSIZE = 0x4e,
    RIRBLBASE = 0x50, RIRBUBASE = 0x54, RIRBWP = 0x58, RINTCNT = 0x5a, RIRBCTL = 0x5c, RIRBSTS = 0x5d, RIRBSIZE = 0x5e,
    SD_CTL = 0x00, SD_STS = 0x03, SD_LPIB = 0x04, SD_CBL = 0x08, SD_LVI = 0x0c, SD_FMT = 0x12,
    SD_BDPL = 0x18, SD_BDPU = 0x1c,
    PAGES = 16, RING = PAGES * PAGE_SIZE,        // 64 KB: 341 ms of 48 kHz stereo s16
    TAG = 1,
    FMT_48K_S16_STEREO = 0x0011,
    NODES = 96,
};

typedef struct { uint32_t lo, hi, len, ioc; } bdl_t;

HDA_BSS static volatile int hd_lock;
HDA_BSS static volatile uint8_t* hd_mmio;
HDA_BSS static volatile uint8_t* hd_sd;           // the output stream's registers
HDA_BSS static uint32_t* hd_corb;
HDA_BSS static volatile uint32_t* hd_rirb;
HDA_BSS static bdl_t* hd_bdl;
HDA_BSS static uint8_t* hd_ring[PAGES];          // the ring's pages, through the direct map
HDA_BSS static uint64_t hd_bdl_phys;
HDA_BSS static int hd_tried, hd_online, hd_owner, hd_running, hd_cad;
HDA_BSS static unsigned hd_rirb_rp, hd_wr, hd_rd_last;
HDA_BSS static uint64_t hd_written, hd_played, hd_tsc_last;

// A lock of its own (the shared spinlock's slow path would land in the hot .text)
HDA_LATE static uint64_t hd_lock_take(void) {
    uint64_t flags;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
    while (__atomic_exchange_n(&hd_lock, 1, __ATOMIC_ACQUIRE)) __asm__ volatile("pause");
    return flags;
}
HDA_LATE static void hd_lock_give(uint64_t flags) {
    __atomic_store_n(&hd_lock, 0, __ATOMIC_RELEASE);
    if (flags & 0x200) __asm__ volatile("sti" ::: "memory");
}

HDA_LATE static uint8_t hd_r8(unsigned o) { return *(volatile uint8_t*)(hd_mmio + o); }
HDA_LATE static uint16_t hd_r16(unsigned o) { return *(volatile uint16_t*)(hd_mmio + o); }
HDA_LATE static uint32_t hd_r32(unsigned o) { return *(volatile uint32_t*)(hd_mmio + o); }
HDA_LATE static void hd_w8(unsigned o, uint8_t v) { *(volatile uint8_t*)(hd_mmio + o) = v; }
HDA_LATE static void hd_w16(unsigned o, uint16_t v) { *(volatile uint16_t*)(hd_mmio + o) = v; }
HDA_LATE static void hd_w32(unsigned o, uint32_t v) { *(volatile uint32_t*)(hd_mmio + o) = v; }

HDA_LATE static uint64_t hd_now_tsc(void) {
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return (uint64_t)hi << 32 | lo;
}
// Busy wait; before the TSC is known, a pause loop of about the same length
HDA_LATE static void hd_wait_us(unsigned us) {
    if (!tsc_per_ms) { for (unsigned i = 0; i < us * 200; i++) __asm__ volatile("pause"); return; }
    uint64_t end = hd_now_tsc() + tsc_per_ms * us / 1000 + 1;
    while (hd_now_tsc() < end) __asm__ volatile("pause");
}

HDA_LATE static uint64_t hd_page_phys(void) {
    void* p = pmm_alloc_zeroed();
    return (uint64_t)(uintptr_t)p;
}

// --- the codec: one verb out on the CORB, its answer back on the RIRB -----
HDA_LATE static int hd_verb(int nid, unsigned v, uint32_t* out) {
    uint32_t cmd = (uint32_t)hd_cad << 28 | (uint32_t)(nid & 0x7f) << 20 | (v & 0xfffff);
    unsigned wp = (hd_r16(CORBWP) + 1) & 0xff;
    hd_corb[wp] = cmd;
    __asm__ volatile("sfence" ::: "memory");
    hd_w16(CORBWP, (uint16_t)wp);
    for (int i = 0; i < 20000; i++) {
        unsigned hw = hd_r16(RIRBWP) & 0xff;
        while (hd_rirb_rp != hw) {
            hd_rirb_rp = (hd_rirb_rp + 1) & 0xff;
            uint32_t resp = hd_rirb[2 * hd_rirb_rp], ex = hd_rirb[2 * hd_rirb_rp + 1];
            hd_w8(RIRBSTS, 0x05);                 // so the controller keeps answering
            if (ex & 0x10) continue;           // unsolicited (a jack): not ours
            if (out) *out = resp;
            return 1;
        }
        hd_wait_us(1);
    }
    return 0;
}
HDA_LATE static uint32_t hd_param(int nid, unsigned id) {
    uint32_t r = 0;
    return hd_verb(nid, 0xf0000 | id, &r) ? r : 0;
}
#define V12(v, p) ((unsigned)(v) << 8 | ((p) & 0xff))
#define V4(v, p) ((unsigned)(v) << 16 | ((p) & 0xffff))

HDA_BSS static uint8_t hd_wtype[NODES], hd_path_seen[NODES];
HDA_BSS static int hd_afg, hd_first, hd_count, hd_dac;

HDA_LATE static int hd_conn_list(int nid, uint8_t* out, int max) {
    uint32_t len = hd_param(nid, 0x0e);
    if (len & 0x80) return 0;                  // long form: not on the machines we know
    int n = (int)(len & 0x7f), got = 0;
    for (int i = 0; i < n && got < max; i += 4) {
        uint32_t r = 0;
        if (!hd_verb(nid, V12(0xf02, i), &r)) break;
        for (int k = 0; k < 4 && i + k < n && got < max; k++) out[got++] = (uint8_t)(r >> (8 * k));
    }
    return got;
}

// Unmute and set 0 dB on a node's output amp, or on input amp `idx`
HDA_LATE static void hd_amp_on(int nid, int input, int idx) {
    uint32_t caps = hd_param(nid, input ? 0x0d : 0x12);
    if (!caps) caps = hd_param(hd_afg, input ? 0x0d : 0x12);
    unsigned gain = caps & 0x7f;               // the 0 dB step
    unsigned p = (input ? 0x4000 : 0x8000) | 0x3000 | (unsigned)(idx & 15) << 8 | gain;
    hd_verb(nid, V4(0x3, p), NULL);
}

// Depth-first from a pin toward a DAC, selecting each hop on the way back
HDA_LATE static int hd_route(int nid, int depth) {
    int k = nid - hd_first;
    if (k < 0 || k >= hd_count || depth > 6 || hd_path_seen[k]) return 0;
    hd_path_seen[k] = 1;
    if (hd_wtype[k] == 0) {                       // an output converter
        if (hd_dac && hd_dac != nid) return 0;       // every pin on the same one
        hd_dac = nid;
        hd_amp_on(nid, 0, 0);
        return 1;
    }
    uint8_t c[16];
    int n = hd_conn_list(nid, c, 16);
    for (int i = 0; i < n; i++) {
        if (!hd_route(c[i], depth + 1)) continue;
        if (hd_wtype[k] == 2) hd_amp_on(nid, 1, i);                  // a mixer: that input open
        else if (n > 1) hd_verb(nid, V12(0x701, i), NULL);       // a pin or selector: pick it
        hd_amp_on(nid, 0, 0);
        hd_verb(nid, V12(0x705, 0), NULL);                       // power on (D0)
        return 1;
    }
    return 0;
}

HDA_LATE static int hd_codec_setup(void) {
    uint32_t sub = hd_param(0, 0x04);
    int f0 = (int)(sub >> 16 & 0xff), nf = (int)(sub & 0xff);
    hd_afg = 0;
    for (int g = f0; g < f0 + nf; g++) if ((hd_param(g, 0x05) & 0xff) == 1) { hd_afg = g; break; }
    if (!hd_afg) return 0;
    hd_verb(hd_afg, V12(0x705, 0), NULL);            // audio function group to D0
    hd_wait_us(100);
    sub = hd_param(hd_afg, 0x04);
    hd_first = (int)(sub >> 16 & 0xff);
    hd_count = (int)(sub & 0xff);
    if (hd_count > NODES) hd_count = NODES;
    for (int i = 0; i < hd_count; i++) hd_wtype[i] = (uint8_t)(hd_param(hd_first + i, 0x09) >> 20 & 0xf);
    int pins = 0;
    hd_dac = 0;
    // speakers first, then headphones, then line outs; skip jacks marked "nothing connected"
    for (int want = 1; want <= 3; want++) {
        for (int i = 0; i < hd_count; i++) {
            int nid = hd_first + i;
            if (hd_wtype[i] != 4 || !(hd_param(nid, 0x0c) & 0x10)) continue;
            uint32_t cfg = 0;
            hd_verb(nid, V12(0xf1c, 0), &cfg);
            int dev = (int)(cfg >> 20 & 0xf), conn = (int)(cfg >> 30);
            if (conn == 1) continue;
            int kind = dev == 1 ? 1 : dev == 2 ? 2 : dev == 0 ? 3 : 0;
            if (kind != want) continue;
            for (int j = 0; j < hd_count; j++) hd_path_seen[j] = 0;
            if (!hd_route(nid, 0)) continue;
            hd_verb(nid, V12(0x707, want == 2 ? 0xc0 : 0x40), NULL);  // out (+ headphone drive)
            if (hd_param(nid, 0x0c) & 0x10000) hd_verb(nid, V12(0x70c, 0x02), NULL);  // EAPD on
            pins++;
        }
    }
    if (!hd_dac) return 0;
    hd_verb(hd_dac, V12(0x705, 0), NULL);
    hd_verb(hd_dac, V4(0x2, FMT_48K_S16_STEREO), NULL);
    hd_verb(hd_dac, V12(0x706, TAG << 4), NULL);     // stream 1, first channel 0
    hd_amp_on(hd_dac, 0, 0);                  // again after the format (QEMU applies it to the new stream)
    return pins;
}

// --- the controller ---------------------------------------------------------
HDA_LATE static int hd_find_hda(const struct pci_device* d, void* result) {
    if (d->class_code != 4 || d->subclass != 3) return 0;
    *(struct pci_device*)result = *d;
    return 1;
}

HDA_LATE static int hd_controller_reset(void) {
    hd_w32(GCTL, hd_r32(GCTL) & ~1u);
    for (int i = 0; i < 1000 && (hd_r32(GCTL) & 1); i++) hd_wait_us(10);
    hd_wait_us(100);
    hd_w32(GCTL, hd_r32(GCTL) | 1);
    for (int i = 0; i < 1000 && !(hd_r32(GCTL) & 1); i++) hd_wait_us(10);
    if (!(hd_r32(GCTL) & 1)) return 0;
    hd_wait_us(1000);                             // codecs speak up within 521 us
    return 1;
}

HDA_LATE static int hd_rings_setup(int ok64) {
    uint64_t cp = hd_page_phys(), rp = hd_page_phys();
    if (!cp || !rp || (!ok64 && (cp >> 32 || rp >> 32))) return 0;
    hd_corb = (uint32_t*)(HHDM_OFFSET + cp);
    hd_rirb = (volatile uint32_t*)(HHDM_OFFSET + rp);
    hd_w8(CORBCTL, 0); hd_w8(RIRBCTL, 0);
    for (int i = 0; i < 1000 && ((hd_r8(CORBCTL) | hd_r8(RIRBCTL)) & 2); i++) hd_wait_us(10);
    if (hd_r8(CORBSIZE) & 0x40) hd_w8(CORBSIZE, 2);  // 256 entries
    if (hd_r8(RIRBSIZE) & 0x40) hd_w8(RIRBSIZE, 2);
    hd_w32(CORBLBASE, (uint32_t)cp); hd_w32(CORBUBASE, (uint32_t)(cp >> 32));
    hd_w32(RIRBLBASE, (uint32_t)rp); hd_w32(RIRBUBASE, (uint32_t)(rp >> 32));
    hd_w16(CORBRP, 0x8000);                       // reset the read pointer
    for (int i = 0; i < 100 && !(hd_r16(CORBRP) & 0x8000); i++) hd_wait_us(10);
    hd_w16(CORBRP, 0);
    for (int i = 0; i < 100 && (hd_r16(CORBRP) & 0x8000); i++) hd_wait_us(10);
    hd_w16(CORBWP, 0);
    hd_w16(RIRBWP, 0x8000);
    hd_rirb_rp = 0;
    hd_w16(RINTCNT, 0xff);                    // QEMU holds the CORB at a count of 1
    hd_w8(RIRBSTS, 0x05);
    hd_w8(CORBCTL, 2);
    hd_w8(RIRBCTL, 2);
    return 1;
}

// Put the output stream back to its start, stopped, with the ring silent
HDA_LATE static void hd_stream_reset(void) {
    hd_w8(SD_CTL, (uint8_t)(hd_r8(SD_CTL) & ~2));
    for (int i = 0; i < 1000 && (hd_r8(SD_CTL) & 2); i++) hd_wait_us(1);
    hd_w8(SD_CTL, 1);
    for (int i = 0; i < 1000 && !(hd_r8(SD_CTL) & 1); i++) hd_wait_us(1);
    hd_w8(SD_CTL, 0);
    for (int i = 0; i < 1000 && (hd_r8(SD_CTL) & 1); i++) hd_wait_us(1);
    hd_w8(SD_STS, 0x1c);
    hd_w32(SD_BDPL, (uint32_t)hd_bdl_phys); hd_w32(SD_BDPU, (uint32_t)(hd_bdl_phys >> 32));
    hd_w32(SD_CBL, RING);
    hd_w16(SD_LVI, PAGES - 1);
    hd_w16(SD_FMT, FMT_48K_S16_STEREO);
    hd_w8(SD_CTL + 2, TAG << 4);
    for (int i = 0; i < PAGES; i++) {
        uint32_t* p = (uint32_t*)hd_ring[i];
        size_t n = PAGE_SIZE / 4;
        __asm__ volatile("cld; rep stosl" : "+D"(p), "+c"(n) : "a"(0) : "memory", "cc");
    }
    hd_running = 0;
    hd_wr = hd_rd_last = 0;
    hd_written = hd_played = 0;
}

HDA_LATE static void hda_init(void) {
    struct pci_device d = {0};
    pci_for_each(hd_find_hda, &d);
    if (!d.vendor) return;
    uint32_t bar = pci_read_config(d.bus, d.slot, d.func, 0x10);
    if (bar & 1) return;                       // must be memory
    uint64_t phys = bar & ~0xfull;
    if ((bar & 6) == 4) phys |= (uint64_t)pci_read_config(d.bus, d.slot, d.func, 0x14) << 32;
    if (!phys || phys >> 32) return;           // outside the direct map's first 4 GB
    // power state D0, if it has the power capability
    if (pci_read_config(d.bus, d.slot, d.func, 4) >> 16 & 0x10) {
        unsigned cap = pci_read_config(d.bus, d.slot, d.func, 0x34) & 0xfc;
        for (int n = 0; cap && n < 24; n++) {
            uint32_t h = pci_read_config(d.bus, d.slot, d.func, (uint8_t)cap);
            if ((h & 0xff) == 1) {
                uint32_t pm = pci_read_config(d.bus, d.slot, d.func, (uint8_t)(cap + 4));
                if (pm & 3) { pci_write_config(d.bus, d.slot, d.func, (uint8_t)(cap + 4), pm & ~3u); hd_wait_us(10000); }
                break;
            }
            cap = h >> 8 & 0xfc;
        }
    }
    uint32_t cmd = pci_read_config(d.bus, d.slot, d.func, 4) & 0xffff;
    pci_write_config(d.bus, d.slot, d.func, 4, (cmd | 6) & ~0x400u);   // memory + bus master, INTx off
    if (d.vendor == 0x8086) {                  // Intel: traffic class 0 (TCSEL), as the spec's note says
        uint32_t t = pci_read_config(d.bus, d.slot, d.func, 0x44);
        pci_write_config(d.bus, d.slot, d.func, 0x44, t & ~7u);
    }
    hd_mmio = (volatile uint8_t*)(HHDM_OFFSET + phys);
    uint16_t gcap = hd_r16(GCAP);
    int iss = gcap >> 8 & 15, oss = gcap >> 12 & 15, ok64 = gcap & 1;
    if (!oss) return;
    hd_w32(INTCTL, 0);
    if (!hd_controller_reset()) { write_serial(PX_STRL5("[HDA] controller did not come out of reset\n")); return; }
    uint16_t codecs = hd_r16(STATESTS);
    hd_w16(STATESTS, codecs);
    if (!(codecs & 0x7fff)) { write_serial(PX_STRL5("[HDA] no codec answered\n")); return; }
    if (!hd_rings_setup(ok64)) return;
    hd_sd = hd_mmio + 0x80 + 0x20 * iss;             // the first output stream
    uint64_t bp = hd_page_phys();
    if (!bp || (!ok64 && bp >> 32)) return;
    hd_bdl = (bdl_t*)(HHDM_OFFSET + bp);
    hd_bdl_phys = bp;
    for (int i = 0; i < PAGES; i++) {
        uint64_t p = hd_page_phys();
        if (!p || (!ok64 && p >> 32)) return;   // leaked pages on a machine that cannot play anyway
        hd_ring[i] = (uint8_t*)(HHDM_OFFSET + p);
        hd_bdl[i].lo = (uint32_t)p; hd_bdl[i].hi = (uint32_t)(p >> 32);
        hd_bdl[i].len = PAGE_SIZE; hd_bdl[i].ioc = 0;
    }
    int pins = 0;
    for (hd_cad = 0; hd_cad < 15; hd_cad++) {
        if (!(codecs >> hd_cad & 1)) continue;
        pins = hd_codec_setup();
        if (pins) break;
    }
    if (!pins) { write_serial(PX_STRL5("[HDA] no output path on the codec\n")); return; }
    volatile uint8_t* m = hd_mmio;
    hd_mmio = hd_sd;                                  // stream registers through the same helpers
    hd_stream_reset();
    hd_mmio = m;
    hd_online = 1;
    write_serial(PX_STRL5("[HDA] PCM output ready, stereo s16 48000 Hz\n"));
}

// The stream's registers: swap the helpers' base for the duration of one op
#define SDOP(body) do { volatile uint8_t* m_ = hd_mmio; hd_mmio = hd_sd; body; hd_mmio = m_; } while (0)

// Frames still to play. Also zeroes what the controller has played since the
// last look, so a ring left alone plays silence rather than old sound, and
// notices a drain (the stream is then stopped and starts clean next write).
HDA_LATE static long hda_queued(void) {
    if (!hd_running) return 0;
    uint64_t t = hd_now_tsc();
    uint64_t gap_ms = tsc_per_ms ? (t - hd_tsc_last) / tsc_per_ms : 0;
    hd_tsc_last = t;
    unsigned rd = hd_r32(SD_LPIB) % RING;
    if (gap_ms > 250) { hd_stream_reset(); return 0; }     // nobody looked for a while: it ran dry
    unsigned moved = (rd + RING - hd_rd_last) % RING;
    for (unsigned o = hd_rd_last, left = moved; left;) {   // silence what was played
        unsigned pg = o / PAGE_SIZE, in = o % PAGE_SIZE, n = PAGE_SIZE - in;
        if (n > left) n = left;
        uint8_t* p = hd_ring[pg] + in;
        size_t c = n;
        __asm__ volatile("cld; rep stosb" : "+D"(p), "+c"(c) : "a"(0) : "memory", "cc");
        o = (o + n) % RING; left -= n;
    }
    hd_rd_last = rd;
    hd_played += moved;
    if (hd_played >= hd_written) {                             // it played past what we gave it
        hd_stream_reset();
        return 0;
    }
    return (long)((hd_written - hd_played) / 4);
}

HDA_LATE static long hda_operate(unsigned op, const void* src, uint32_t frames) {
    long q;
    if (op == DESK_PCM_STOP) { SDOP(hd_stream_reset()); return 0; }
    SDOP(q = hda_queued());
    if (op == DESK_PCM_QUEUED) return q;
    if (op != DESK_PCM_WRITE || !src || !frames || frames > DESK_PCM_MAX_FRAMES) return -PX_EINVAL;
    uint64_t bytes = (uint64_t)frames * 4;
    if ((uint64_t)q * 4 + bytes + 4096 > RING) return 0;   // full: try again after some plays
    const uint8_t* s = (const uint8_t*)src;
    for (uint64_t left = bytes; left;) {
        unsigned pg = hd_wr / PAGE_SIZE, in = hd_wr % PAGE_SIZE, n = PAGE_SIZE - in;
        if (n > left) n = (unsigned)left;
        uint8_t* d = hd_ring[pg] + in;
        size_t c = n;
        __asm__ volatile("cld; rep movsb" : "+D"(d), "+S"(s), "+c"(c) :: "memory", "cc");
        hd_wr = (hd_wr + n) % RING; left -= n;
    }
    hd_written += bytes;
    __asm__ volatile("sfence" ::: "memory");
    if (!hd_running) {
        hd_tsc_last = hd_now_tsc();
        SDOP(hd_w8(SD_CTL, 2));                     // run (interrupts off)
        hd_running = 1;
    }
    return frames;
}

HDA_LATE static void hda_claim(int pid) {
    if (!hd_tried) {
        hd_tried = 1;
        if (ac97_pcm(0, DESK_PCM_QUEUED, NULL, 0) == -PX_ENODEV) hda_init();
    }
    uint64_t f = hd_lock_take();
    if (hd_owner != pid && hd_online && hd_running) SDOP(hd_stream_reset());
    hd_owner = pid;
    hd_lock_give(f);
}

// --- what the desktop's calls go through: AC'97 if the machine has one, else HDA
// Reached through pointers so the linker keeps the AC'97 functions where they
// were (inlined into one caller, the kernel's hot code would move).
static void (*const volatile hd_a_release)(int) __attribute__((section(".pxl_rodata5"))) = ac97_release;
static long (*const volatile hd_a_pcm)(int, unsigned, const void*, uint32_t) __attribute__((section(".pxl_rodata5"))) = ac97_pcm;
PX_LATE5 void snd_claim(int pid) {
    ac97_claim(pid);
    hda_claim(pid);
}
PX_LATE5 void snd_release(int pid) {
    hd_a_release(pid);
    uint64_t f = hd_lock_take();
    if (hd_owner == pid) {
        hd_owner = 0;
        if (hd_online && hd_running) SDOP(hd_stream_reset());
    }
    hd_lock_give(f);
}
PX_LATE5 long snd_pcm(int pid, unsigned op, const void* samples, uint32_t frames) {
    long n = hd_a_pcm(pid, op, samples, frames);
    if (n != -PX_ENODEV) return n;
    uint64_t f = hd_lock_take();
    n = !hd_online ? -PX_ENODEV : !pid || hd_owner != pid ? -PX_EPERM : hda_operate(op, samples, frames);
    hd_lock_give(f);
    return n;
}
