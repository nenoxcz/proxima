#ifndef PROXIMA_KSTACK_H
#define PROXIMA_KSTACK_H
// Kernel stacks with an unmapped guard below each (mm/kstack.c)
void* kstack_alloc(void);       // KERNEL_STACK_SIZE bytes, or 0
void kstack_free(void* stack);
void kstack_set_owner(void* stack, struct process* p);   // stage 42: handle.c
#endif
