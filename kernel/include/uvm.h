#ifndef PROXIMA_UVM_H
#define PROXIMA_UVM_H
#include <stdint.h>
#include "sched.h"

// A program's anonymous memory (mm/uvm.c). All calls need the process's
// mm_lock; addresses outside [UVM_BASE, UVM_TOP) are refused.
#define UVM_BASE  0x100000000ULL           // 4 GB
#define UVM_TOP   0x10100000000ULL         // 4 GB + 1 TB of address space
#define UVM_LIMIT (1ULL << 30)             // bytes one process may hold

#define UVM_WRITE 0x1                      // prot bits for map and protect
#define UVM_FIXED 0x2                      // map: exactly at this address

long uvm_map(process_t* g, uint64_t want, uint64_t len, int prot);   // address or -error
long uvm_unmap(process_t* g, uint64_t a, uint64_t len);
long uvm_protect(process_t* g, uint64_t a, uint64_t len, int prot);

extern uint64_t anon_huge_pages, anon_small_pages;

#endif
