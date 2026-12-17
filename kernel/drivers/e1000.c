// Intel 8254x (e1000) network card, the one QEMU gives with -device e1000.
// Frames are taken from the receive ring by whoever looks (the network
// stack's tick on core 0, a program in a system call), which is a memory
// read, not a device register read. The card also raises its PCI interrupt
// line when a frame lands, so a program waiting for one can sleep instead
// of looking over and over (net.c wakes it from the interrupt).
#include <stdint.h>
#include <stddef.h>
#include "e1000.h"
#include "pci.h"
#include "mm.h"
#include "serial.h"
#include "spinlock.h"
#include "kstring.h"

#define REG_CTRL   0x0000
#define REG_STATUS 0x0008
#define REG_EERD   0x0014
#define REG_ICR    0x00C0
#define REG_IMS    0x00D0
#define REG_IMC    0x00D8
#define REG_RDTR   0x2820
#define REG_RCTL   0x0100
#define REG_TCTL   0x0400
#define REG_TIPG   0x0410
#define REG_RDBAL  0x2800
#define REG_RDBAH  0x2804
#define REG_RDLEN  0x2808
#define REG_RDH    0x2810
#define REG_RDT    0x2818
#define REG_TDBAL  0x3800
#define REG_TDBAH  0x3804
#define REG_TDLEN  0x3808
#define REG_TDH    0x3810
#define REG_TDT    0x3818
#define REG_MTA    0x5200
#define REG_RAL    0x5400
#define REG_RAH    0x5404

// 256 receive slots (one page of descriptors): a 256 KB TCP window arrives
// as up to 180 frames in one burst, and a full ring drops frames
#define RX_N 256
#define TX_N 64
#define BUF_SZ 2048

typedef struct {
    uint64_t addr;
    uint16_t length;
    uint16_t csum;
    volatile uint8_t status;
    uint8_t errors;
    uint16_t special;
} __attribute__((packed)) rx_desc_t;

typedef struct {
    uint64_t addr;
    uint16_t length;
    uint8_t cso;
    uint8_t cmd;
    volatile uint8_t status;
    uint8_t css;
    uint16_t special;
} __attribute__((packed)) tx_desc_t;

static volatile uint8_t* mmio;
static rx_desc_t* rx;
static tx_desc_t* tx;
static uint8_t* rx_buf[RX_N];
static uint8_t* tx_buf[TX_N];
static uint32_t rx_cur, tx_cur;
static spinlock_t tx_lock = SPINLOCK_INIT;
static volatile uint32_t rx_busy;
static struct pci_device nic;
uint8_t e1000_mac[6];
int e1000_ready;
uint64_t e1000_rx_count, e1000_tx_count, e1000_rx_drop, e1000_missed;
int e1000_irq_line;          // PIC line, 0: none (stay polled)
uint64_t e1000_irqs;         // interrupts taken

static inline uint32_t rd(uint32_t reg) { return *(volatile uint32_t*)(mmio + reg); }
static inline void wr(uint32_t reg, uint32_t v) { *(volatile uint32_t*)(mmio + reg) = v; }

static int find_cb(const struct pci_device* d, void* ctx) {
    (void)ctx;
    // 82540EM (QEMU's e1000), 82545EM, 82574L-compatible parts of the family
    if (d->vendor == 0x8086 && (d->device == 0x100E || d->device == 0x100F ||
                                d->device == 0x10D3 || d->device == 0x1004)) {
        nic = *d;
        return 1;
    }
    return 0;
}

static void* page(void) {
    void* p = pmm_alloc_zeroed();
    return p ? (void*)((uint64_t)p + HHDM_OFFSET) : NULL;
}

int e1000_init(void) {
    nic.vendor = 0;
    pci_for_each(find_cb, NULL);
    if (!nic.vendor) {
        write_serial("[NET] No e1000 network card.\n");
        return 0;
    }
    uint32_t bar0 = pci_read_config(nic.bus, nic.slot, nic.func, 0x10);
    uint64_t phys = bar0 & ~0xFULL;
    if ((bar0 & 0x6) == 0x4)      // 64-bit BAR
        phys |= (uint64_t)pci_read_config(nic.bus, nic.slot, nic.func, 0x14) << 32;
    // Memory space and bus mastering on, so the card can reach the rings
    uint32_t cmd = pci_read_config(nic.bus, nic.slot, nic.func, 0x04);
    pci_write_config(nic.bus, nic.slot, nic.func, 0x04, cmd | 0x6);
    mmio = (volatile uint8_t*)(phys + HHDM_OFFSET);

    wr(REG_IMC, 0xFFFFFFFF);
    wr(REG_CTRL, rd(REG_CTRL) | (1u << 26));          // reset
    for (int i = 0; i < 100000 && (rd(REG_CTRL) & (1u << 26)); i++) __asm__ volatile("pause");
    wr(REG_IMC, 0xFFFFFFFF);
    (void)rd(REG_ICR);
    // Link up, speed from the link partner
    wr(REG_CTRL, (rd(REG_CTRL) | (1u << 6) | (1u << 5)) & ~((1u << 3) | (1u << 31)));

    uint32_t ral = rd(REG_RAL), rah = rd(REG_RAH);
    if (!(rah & 0x80000000u)) {
        // Address not loaded: read it from the EEPROM
        for (int w = 0; w < 3; w++) {
            wr(REG_EERD, 1u | ((uint32_t)w << 8));
            uint32_t v;
            int spin = 0;
            while (!((v = rd(REG_EERD)) & (1u << 4)) && spin++ < 100000) __asm__ volatile("pause");
            e1000_mac[w * 2] = (uint8_t)(v >> 16);
            e1000_mac[w * 2 + 1] = (uint8_t)(v >> 24);
        }
        ral = e1000_mac[0] | e1000_mac[1] << 8 | e1000_mac[2] << 16 | (uint32_t)e1000_mac[3] << 24;
        rah = e1000_mac[4] | e1000_mac[5] << 8 | 0x80000000u;
        wr(REG_RAL, ral);
        wr(REG_RAH, rah);
    }
    for (int i = 0; i < 4; i++) e1000_mac[i] = (uint8_t)(ral >> (8 * i));
    e1000_mac[4] = (uint8_t)rah;
    e1000_mac[5] = (uint8_t)(rah >> 8);
    for (int i = 0; i < 128; i++) wr(REG_MTA + 4 * i, 0);

    rx = (rx_desc_t*)page();
    tx = (tx_desc_t*)page();
    if (!rx || !tx) return 0;
    for (int i = 0; i < RX_N; i += 2) {
        uint8_t* p = (uint8_t*)page();
        if (!p) return 0;
        rx_buf[i] = p;
        rx_buf[i + 1] = p + BUF_SZ;
    }
    for (int i = 0; i < TX_N; i += 2) {
        uint8_t* p = (uint8_t*)page();
        if (!p) return 0;
        tx_buf[i] = p;
        tx_buf[i + 1] = p + BUF_SZ;
    }
    for (int i = 0; i < RX_N; i++) rx[i].addr = (uint64_t)rx_buf[i] - HHDM_OFFSET;
    for (int i = 0; i < TX_N; i++) {
        tx[i].addr = (uint64_t)tx_buf[i] - HHDM_OFFSET;
        tx[i].status = 1;                    // free
    }
    uint64_t rxp = (uint64_t)rx - HHDM_OFFSET, txp = (uint64_t)tx - HHDM_OFFSET;
    wr(REG_RDBAL, (uint32_t)rxp);
    wr(REG_RDBAH, (uint32_t)(rxp >> 32));
    wr(REG_RDLEN, RX_N * sizeof(rx_desc_t));
    wr(REG_RDH, 0);
    wr(REG_RDT, RX_N - 1);
    // On, take broadcasts, 2 KB buffers, strip the CRC
    wr(REG_RCTL, (1u << 1) | (1u << 15) | (1u << 26));

    wr(REG_TDBAL, (uint32_t)txp);
    wr(REG_TDBAH, (uint32_t)(txp >> 32));
    wr(REG_TDLEN, TX_N * sizeof(tx_desc_t));
    wr(REG_TDH, 0);
    wr(REG_TDT, 0);
    wr(REG_TIPG, 0x0060200A);
    // On, pad short packets, collision settings for full duplex
    wr(REG_TCTL, (1u << 1) | (1u << 3) | (0x0Fu << 4) | (0x40u << 12));

    // The interrupt line the firmware routed the card to (0x3C), 0 if none
    uint32_t line = pci_read_config(nic.bus, nic.slot, nic.func, 0x3C) & 0xFF;
    if (line >= 3 && line <= 15 && line != 8 && line != 12) e1000_irq_line = (int)line;

    e1000_ready = 1;
    write_serial("[NET] e1000 ready, MAC ");
    for (int i = 0; i < 6; i++) {
        write_serial_hex(e1000_mac[i]);
        if (i < 5) write_serial(":");
    }
    write_serial("\n");
    return 1;
}

int e1000_link_up(void) {
    return e1000_ready && (rd(REG_STATUS) & 2);
}

// Doorbell batching: each write of TDT is a trip through the device model
// (in a VM an exit, on a real card a bus write). While someone holds the
// queue (a burst of TCP segments, or a batch of received frames and the ACKs
// they cause), frames are put in the ring and the card is told once at the
// end, or every TX_RING_BATCH frames so it can start on a long burst.
#define TX_RING_BATCH 16
static int tx_hold;
static uint32_t tx_unrung;
static void ring_locked(void) {
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    wr(REG_TDT, tx_cur);
    tx_unrung = 0;
}
void e1000_tx_hold(void) {
    uint64_t fl = spin_lock_irqsave(&tx_lock);
    tx_hold++;
    spin_unlock_irqrestore(&tx_lock, fl);
}
void e1000_tx_release(void) {
    uint64_t fl = spin_lock_irqsave(&tx_lock);
    if (--tx_hold <= 0) { tx_hold = 0; if (tx_unrung) ring_locked(); }
    spin_unlock_irqrestore(&tx_lock, fl);
}

int e1000_send(const void* frame, uint32_t len) {
    if (!e1000_ready || len > BUF_SZ) return 0;
    uint64_t fl = spin_lock_irqsave(&tx_lock);
    uint32_t i = tx_cur;
    // The card can't free a slot it was never told about
    if (!(tx[i].status & 1) && tx_unrung) ring_locked();
    // Wait for the card to finish with this slot (it frees them in order)
    int spin = 0;
    while (!(tx[i].status & 1) && spin++ < 1000000) __asm__ volatile("pause");
    if (!(tx[i].status & 1)) {
        spin_unlock_irqrestore(&tx_lock, fl);
        return 0;
    }
    memcpy(tx_buf[i], frame, len);
    tx[i].length = (uint16_t)len;
    tx[i].cso = 0;
    tx[i].cmd = 0x01 | 0x02 | 0x08;      // end of packet, add the CRC, report status
    tx[i].status = 0;
    tx_cur = (i + 1) % TX_N;
    if (tx_hold && ++tx_unrung < TX_RING_BATCH) { /* told at release */ }
    else ring_locked();
    spin_unlock_irqrestore(&tx_lock, fl);
    __atomic_add_fetch(&e1000_tx_count, 1, __ATOMIC_RELAXED);
    return 1;
}

// Hand every frame that has arrived to deliver. Only one core takes frames
// at a time; another core that asks meanwhile just returns (the first one
// is already taking them). Returns frames handed over.
// Anything waiting? (memory only, no trip to the card)
int e1000_rx_ready(void) { return e1000_ready && (rx[rx_cur].status & 1); }

int e1000_poll(void (*deliver)(const uint8_t* frame, uint32_t len)) {
    if (!e1000_ready) return 0;
    if (!(rx[rx_cur].status & 1)) return 0;     // the cheap check: memory, not the card
    if (__atomic_exchange_n(&rx_busy, 1, __ATOMIC_ACQUIRE)) return 0;
    uint64_t fl = irq_save();
    int n = 0;
    while (rx[rx_cur].status & 1) {
        uint32_t i = rx_cur;
        if ((rx[i].status & 2) && !rx[i].errors) deliver(rx_buf[i], rx[i].length);
        else __atomic_add_fetch(&e1000_rx_drop, 1, __ATOMIC_RELAXED);
        rx[i].status = 0;
        rx_cur = (i + 1) % RX_N;
        n++;
        // Give slots back in groups: each write to the card is a trip
        // through the device model, so one per 32 frames and one at the end
        if ((n & 31) == 0) wr(REG_RDT, i);
    }
    if (n & 31) wr(REG_RDT, (rx_cur + RX_N - 1) % RX_N);
    irq_restore(fl);
    __atomic_store_n(&rx_busy, 0, __ATOMIC_RELEASE);
    __atomic_add_fetch(&e1000_rx_count, (uint64_t)n, __ATOMIC_RELAXED);
    return n;
}

// Interrupts on: a frame received (RXT0), the ring running low or over
// (RXDMT0, RXO) and link changes. No receive delay, so the interrupt comes
// with the frame.
void e1000_irq_enable(void) {
    if (!e1000_ready || !e1000_irq_line) return;
    wr(REG_RDTR, 0);
    (void)rd(REG_ICR);
    wr(REG_IMS, (1u << 7) | (1u << 6) | (1u << 4) | (1u << 2));
}

// Read and clear the cause (this also lowers the line). Returns the causes.
// Frames the card had to drop because every receive slot was full (its
// Missed Packets Count, which clears when read)
uint64_t e1000_missed_frames(void) {
    if (!e1000_ready) return 0;
    __atomic_add_fetch(&e1000_missed, rd(0x4010), __ATOMIC_RELAXED);
    return e1000_missed;
}

uint32_t e1000_irq_ack(void) {
    if (!e1000_ready) return 0;
    __atomic_add_fetch(&e1000_irqs, 1, __ATOMIC_RELAXED);
    return rd(REG_ICR);
}
