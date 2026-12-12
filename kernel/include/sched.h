#ifndef PROXIMA_SCHED_H
#define PROXIMA_SCHED_H
#include <stdint.h>

// --- VFS File Structure ---
#define MAX_FD 16

typedef struct {
    uint32_t start_cluster;
    uint32_t size;
    uint32_t offset;
    int is_open;
} file_t;

// --- Process Control Block (PCB) & Scheduler ---
#define KERNEL_STACK_SIZE 16384 // 16 KB

typedef enum { TASK_READY, TASK_RUNNING, TASK_BLOCKED } task_state_t;

typedef struct process {
    int id;
    task_state_t state;
    uint64_t rsp;               // saved stack pointer (points to struct regs on stack)
    uint64_t cr3;               // page table root physical address
    void* kernel_stack;         // base pointer of allocated kernel stack
    file_t fds[MAX_FD];
    struct process* next;
} process_t;

// sched/sched.c
extern volatile uint64_t kernel_syscall_stack_top;
extern process_t* ready_queue;
extern process_t* current_process;
extern int next_pid;

void add_to_queue(process_t* proc);
uint64_t schedule(uint64_t current_rsp);
uint64_t create_process_pml4(void);
process_t* create_user_process(void (*entry_point)(), uint64_t user_stack_virt);

// sched/elf.c
process_t* spawn_elf_process(const char* name, const char* ext);

#endif
