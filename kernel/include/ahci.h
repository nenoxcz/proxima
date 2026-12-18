#ifndef PROXIMA_AHCI_H
#define PROXIMA_AHCI_H
#include <stdint.h>

// AHCI SATA driver (drivers/ahci.c). ahci_init() runs the PCI scan itself.
void ahci_init(void);
int ahci_read(uint64_t lba, uint32_t count, uint16_t* buf);
// Write count sectors from buf (physically contiguous HHDM memory)
int ahci_write(uint64_t lba, uint32_t count, const uint16_t* buf);
// Scatter-gather: count sectors to or from n physical pieces (bytes[i]
// even, the pieces add up to count * 512), one command for all of them
// 56 pieces fill a 1 KB command table (128 bytes of header + 16 a piece):
// a command can carry 224 KB of scattered pages, or up to 4 MB of runs
#define AHCI_MAX_PRD 56
#define AHCI_CT_BYTES 1024
int ahci_rw_pieces(uint64_t lba, uint32_t count, const uint64_t* phys,
                   const uint32_t* bytes, int n, int write);
extern uint64_t ahci_writes, ahci_cmds;
// Overlap Hop (see ahci.c): the file system writer sends writes without
// waiting and drains them before anything that must come after them. The
// memory of an unfinished write must stay put until the drain.
int ahci_write_async(uint64_t lba, uint32_t count, const uint64_t* phys,
                     const uint32_t* bytes, int n);
int ahci_write_drain(void);
int ahci_write_idle(void);
// Order Hop: make every finished write safe from a power cut (FLUSH CACHE);
// 1 at once when the drive has no write cache
int ahci_flush(void);
extern int ahci_wcache;
extern uint64_t ahci_flushes, ahci_flush_cycles;
// Batched reads: send several, then wait for all (slots stay taken meanwhile)
typedef struct { uint32_t mask; int ok; } ahci_batch_t;
void ahci_batch_init(ahci_batch_t* b);
int ahci_batch_read(ahci_batch_t* b, uint64_t lba, uint32_t count, const uint64_t* phys,
                    const uint32_t* bytes, int n);
int ahci_batch_wait(ahci_batch_t* b);
extern uint64_t ahci_async, ahci_overlap_waits;
// Completion interrupts (after the PIC is set up). A read through
// ahci_rw_pieces sleeps instead of spinning when the calling program has
// disk_sleep set (see Disk Hop in ahci.c).
void ahci_irq_enable(void);
extern int ahci_irq_line;
extern uint64_t ahci_irqs, ahci_sleeps;

#endif
