#ifndef PROXIMA_SYSCALL_H
#define PROXIMA_SYSCALL_H
#include <stdint.h>
#include "idt.h"

// syscall/syscall.c
void syscall_handler(struct regs* r);
void syscall_init(void);

#endif
