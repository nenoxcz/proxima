// Intel 82801AA PCM Out (QEMU -device AC97). Hardware consumes the DMA
// descriptors autonomously. The desktop replenishes them on its normal
// wakeups. No per-sample interrupts, busy wait or capture channel.
#include <stddef.h>
#include "ac97.h"
#include "pxdesk.h"
#include "mm.h"
#include "pci.h"
#include "px_cold.h"
#include "serial.h"
#include "spinlock.h"
#include "syscall.h"

enum {
    PO_BASE = 0x10, PO_CIV = 0x14, PO_LVI = 0x15, PO_SR = 0x16,
    PO_REMAIN = 0x18, PO_CR = 0x1b, GLOBAL_CR = 0x2c, GLOBAL_SR = 0x30,
    HALTED = 1, FIFO_ERROR = 16, RUN = 1, RESET = 2, PRIMARY_READY = 1 << 8,
    SLOTS = 32, MASK = SLOTS - 1
};
typedef struct { uint32_t addr, words; } descriptor_t;
_Static_assert(sizeof(descriptor_t) == 8 && 4 * DESK_PCM_MAX_FRAMES <= PAGE_SIZE,
               "AC97 descriptor or stereo block size mismatch");

PX_BSS_LATE13 static spinlock_t lock;
PX_BSS_LATE13 static descriptor_t* list;
PX_BSS_LATE13 static uint16_t bm;
PX_BSS_LATE13 static int online, owner, running;
PX_BSS_LATE13 static unsigned next;

// x86-64 port I/O. All descriptor writes must reach memory before we give
// a slot to the controller and all reads of CIV must precede reuse of a slot.
// The memory clobbers enforce that order on the compiler as well as the CPU.
static inline void put8(uint16_t port, uint8_t v) {
    __asm__ volatile("outb %0, %1" :: "a"(v), "Nd"(port) : "memory");
}
static inline void put16(uint16_t port, uint16_t v) {
    __asm__ volatile("outw %0, %1" :: "a"(v), "Nd"(port) : "memory");
}
static inline void put32(uint16_t port, uint32_t v) {
    __asm__ volatile("outl %0, %1" :: "a"(v), "Nd"(port) : "memory");
}
static inline uint8_t get8(uint16_t port) {
    uint8_t v;
    __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port) : "memory");
    return v;
}
static inline uint16_t get16(uint16_t port) {
    uint16_t v;
    __asm__ volatile("inw %1, %0" : "=a"(v) : "Nd"(port) : "memory");
    return v;
}
static inline uint32_t get32(uint16_t port) {
    uint32_t v;
    __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(port) : "memory");
    return v;
}

static int find_codec(const struct pci_device* d, void* result) {
    if (d->vendor != 0x8086 || d->device != 0x2415 ||
        d->class_code != 4 || d->subclass != 1) return 0;
    *(struct pci_device*)result = *d;
    return 1;
}

// The device accepts only 32-bit physical addresses, even on 64-bit hosts.
static uint32_t dma_page(void) {
    void* p = pmm_alloc_zeroed();
    if ((uintptr_t)p <= UINT32_MAX) return (uint32_t)(uintptr_t)p;
    pmm_free_page(p);
    return 0;
}

static int reset_output(void) {
    put8(bm + PO_CR, 0);
    for (int i = 0; i < 4096; ++i) {
        if (get16(bm + PO_SR) & HALTED) {
            put8(bm + PO_CR, RESET);
            for (int j = 0; j < 4096; ++j) {
                if (!(get8(bm + PO_CR) & RESET)) {
                    put32(bm + PO_BASE, (uint32_t)((uintptr_t)list - HHDM_OFFSET));
                    running = next = 0;
                    return 1;
                }
                __asm__ volatile("pause");
            }
            break;
        }
        __asm__ volatile("pause");
    }
    // A stuck engine may still own its buffers. Never free or reuse them.
    online = 0;
    return 0;
}

void ac97_init(void) {
    struct pci_device d = {0};
    pci_for_each(find_codec, &d);
    if (!d.vendor) return;
    uint32_t nam = pci_read_config(d.bus, d.slot, d.func, 0x10);
    uint32_t bar = pci_read_config(d.bus, d.slot, d.func, 0x14);
    if (!(nam & bar & 1) || nam < 0x100 || nam > 0xff01 ||
        bar < 0x100 || bar > 0xffc1) return;
    nam &= ~3u;
    bm = (uint16_t)(bar & ~3u);
    uint32_t cmd = pci_read_config(d.bus, d.slot, d.func, 4) & 0xffff;
    pci_write_config(d.bus, d.slot, d.func, 4, cmd | 5); // I/O + bus master
    put32(bm + GLOBAL_CR, 2); // release AC-link cold reset, stereo
    int tries = 0;
    while (!(get32(bm + GLOBAL_SR) & PRIMARY_READY)) {
        if (++tries >= 20000) return;
        __asm__ volatile("pause");
    }
    uint32_t p = dma_page();
    if (!p) return;
    list = (descriptor_t*)(HHDM_OFFSET + p);
    for (unsigned i = 0; i < SLOTS; ++i) {
        list[i].addr = dma_page();
        if (!list[i].addr) {
            while (i > 0) pmm_free_page((void*)(uintptr_t)list[--i].addr);
            pmm_free_page((void*)(uintptr_t)p);
            list = NULL;
            return;
        }
    }
    if (!reset_output()) return;
    put16(nam, 0);                // reset mixer
    put16(nam + 0x2a, 0);         // fixed 48 kHz, no variable-rate extension
    put16(nam + 0x02, 0);         // stereo master, 0 dB
    put16(nam + 0x18, 0x0808);    // stereo PCM, 0 dB
    online = 1;
    write_serial("[AC97] PCM output ready, stereo s16 48000 Hz\n");
}

// Only the active desktop can submit samples. Drop pending audio on exit or
// F12. A writer racing a change of owner is checked again under this lock.
void ac97_claim(int pid) {
    uint64_t flags = spin_lock_irqsave(&lock);
    if (owner != pid && online && running) reset_output();
    owner = pid;
    spin_unlock_irqrestore(&lock, flags);
}
void ac97_release(int pid) {
    uint64_t flags = spin_lock_irqsave(&lock);
    if (owner == pid) {
        owner = 0;
        if (online && running) reset_output();
    }
    spin_unlock_irqrestore(&lock, flags);
}

static long pending_frames(uint32_t snap) {
    // CIV and status come from one 32-bit read. PICB counts 16-bit samples
    // left in the active buffer. Retry if it changed slots during the read.
    for (unsigned i = 0; i < 3; ++i) {
        if (!running || ((snap >> 16) & HALTED)) return 0;
        unsigned n = get16(bm + PO_REMAIN) / 2;
        uint32_t after = get32(bm + PO_CIV);
        if (snap == after) {
            unsigned slot = ((snap & MASK) + 1) & MASK;
            for (; slot != next; slot = (slot + 1) & MASK) n += list[slot].words / 2;
            return n;
        }
        snap = after;
    }
    return (snap >> 16) & HALTED ? 0 : list[snap & MASK].words / 2;
}

static long operate(unsigned op, const void* src, uint32_t frames) {
    if (op == DESK_PCM_STOP) return !running || reset_output() ? 0 : -PX_EIO;
    uint32_t snap = get32(bm + PO_CIV);
    if ((snap >> 16) & FIFO_ERROR) {
        reset_output();
        return -PX_EIO;
    }
    if (op == DESK_PCM_QUEUED) return pending_frames(snap);
    if (op != DESK_PCM_WRITE || !src || !frames || frames > DESK_PCM_MAX_FRAMES)
        return -PX_EINVAL;
    unsigned slot = next;
    // Keep one slot empty so next == CIV is never ambiguous on a full ring.
    if (running && !((snap >> 16) & HALTED) && ((slot + 1) & MASK) == (snap & MASK))
        return 0;
    void* dst = (void*)(HHDM_OFFSET + list[slot].addr);
    size_t count = frames;
    // Each stereo frame is a dword. Kernel-owned source and destination,
    // no FPU/SIMD state touched. Publish length and data before advancing LVI.
    __asm__ volatile("cld; rep movsl" : "+D"(dst), "+S"(src), "+c"(count) :: "memory", "cc");
    list[slot].words = 2 * frames; // zero-fill on underrun, no interrupts
    __asm__ volatile("sfence" ::: "memory");
    next = (slot + 1) & MASK;
    put8(bm + PO_LVI, slot); // also resumes a previously drained channel
    if (!running) {
        put8(bm + PO_CR, RUN);
        running = 1;
    }
    return frames;
}

long ac97_pcm(int pid, unsigned op, const void* samples, uint32_t frames) {
    uint64_t flags = spin_lock_irqsave(&lock);
    long n = !online ? -PX_ENODEV : !pid || owner != pid ? -PX_EPERM :
             operate(op, samples, frames);
    spin_unlock_irqrestore(&lock, flags);
    return n;
}
