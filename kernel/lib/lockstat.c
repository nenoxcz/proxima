// Named kernel locks, so the terminal's `locks` command can show how often
// each one was taken and how often cores had to wait for it.
#include <stdint.h>
#include "spinlock.h"

extern spinlock_t proc_lock, heap_lock, pmm_lock, serial_lock, ahci_lock, inbox_lock;

static const lockstat_entry_t entries[] = {
    { "procs", &proc_lock },
    { "heap",  &heap_lock },
    { "pmm",   &pmm_lock },
    { "serial", &serial_lock },
    { "disk",  &ahci_lock },
    { "term",  &inbox_lock },
};

int lockstat_list(const lockstat_entry_t** out) {
    *out = entries;
    return (int)(sizeof(entries) / sizeof(entries[0]));
}

// Zero the counters. Racy against a core that holds a lock right now, which
// at worst leaves one count off; fine for a measuring tool.
void lockstat_reset(void) {
    for (unsigned i = 0; i < sizeof(entries) / sizeof(entries[0]); i++) {
        entries[i].lock->acquired = 0;
        entries[i].lock->contended = 0;
        entries[i].lock->wait_cycles = 0;
    }
}
