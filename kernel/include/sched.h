#ifndef PROXIMA_SCHED_H
#define PROXIMA_SCHED_H
#include <stdint.h>
#include "smp.h"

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
#define PIT_TICK_MS 55          // boot CPU timer (PIT, 18.2 Hz)

typedef enum { TASK_READY, TASK_RUNNING, TASK_BLOCKED, TASK_SLEEPING, TASK_DEAD } task_state_t;

typedef struct process {
    uint8_t fpu[512] __attribute__((aligned(16))); // SSE/x87 state (fxsave)
    int id;
    volatile task_state_t state;
    uint64_t rsp;               // saved stack pointer (points to struct regs on stack)
    uint64_t cr3;               // page table root physical address
    void* kernel_stack;         // base pointer of allocated kernel stack
    file_t fds[MAX_FD];
    struct process* next;       // ready queue
    struct process* all_next;   // list of every program
    char name[13];
    volatile uint32_t on_cpu;   // 1 while some CPU is still on its kernel stack
    int cpu;                    // core it last ran on
    volatile int killed;

    // Hail Mary core planning
    uint64_t mask;              // cores it may run on
    uint8_t heavy, dedicated;
    uint32_t demand;            // % of a core it wants (smoothed)
    uint32_t usage;             // % of a core it got (smoothed)

    // Time accounting, in ms since boot
    uint64_t wake_ms, sleep_start_ms;
    uint64_t win_start_ms, win_run_ms, win_sleep_ms;
    uint64_t run_ms;            // total CPU time
} process_t;

// Program running on this CPU (NULL when the CPU is idle)
#define current_process (this_cpu()->current)

// What `ps` shows
typedef struct {
    int id;
    task_state_t state;
    int cpu;
    uint32_t demand, usage;
    uint64_t mask;
    uint8_t dedicated;
    uint64_t run_ms;
    char name[13];
} sched_info_t;

// sched/sched.c
void sched_init_process(process_t* p, const char* name);
void sched_add(process_t* p);                       // make a new program runnable
uint64_t schedule(uint64_t current_rsp, uint32_t tick_ms);  // timer interrupt
uint64_t sched_exit_current(uint64_t current_rsp);  // a user fault: drop this program
void sched_exit(void) __attribute__((noreturn));    // sys_exit
void sched_sleep(uint32_t ms);                      // sys_sleep
int sched_kill(int pid);
uint64_t sched_now_ms(void);
int sched_snapshot(sched_info_t* out, int max);
int sched_task_count(void);
void sched_plan_info(uint64_t* shared_mask, uint64_t* spawn_mask);
uint64_t create_process_pml4(void);

// sched/elf.c
process_t* spawn_elf_process(const char* name, const char* ext);

#endif
