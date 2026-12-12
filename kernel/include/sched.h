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
    uint8_t* data;      // whole file, read from disk on the first read,
                        // only when the file cache is full
    const struct fcache_file* fc;   // the cached file (shared, never freed)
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
    uint64_t map_next;  // where SYS_MAP_FILE puts the next file
    struct { const struct fcache_file* fc; uint64_t at; } maps[16];   // files mapped so far
    struct process* next;       // link in its core's run queue, sleep list or inbox
    struct process* all_next;   // list of every program (proc_lock)
    char name[13];
    volatile uint32_t on_cpu;   // 1 while some CPU is still on its kernel stack
    int cpu;                    // core it last ran on
    volatile int killed;

    // Which core owns it. Only the home core moves it between its run queue
    // and sleep list. The planner writes want_home; the home core then hands
    // the program over through the new core's inbox.
    int home;
    volatile int want_home;

    // Hail Mary core planning
    uint64_t mask;              // cores it may run on
    uint8_t heavy, dedicated;
    uint32_t demand;            // % of a core it wants (smoothed)
    uint32_t usage;             // % of a core it got (smoothed)

    // Time, in TSC cycles. The home core only adds to run_tsc and sleep_tsc;
    // the planner keeps its own marks, so the two never write the same field.
    uint64_t wake_tsc, sleep_start_tsc;
    uint64_t run_tsc;           // total CPU time
    uint64_t sleep_tsc;         // total time asleep (finished naps)
    uint64_t pl_win_start, pl_run_mark, pl_sleep_mark; // planner only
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
void sched_fpu_trap(void);                          // #NM: load this program's SSE state
void sched_yield(void);                             // sys_yield: let others run
int sched_kill(int pid);
uint64_t sched_now_ms(void);
int sched_snapshot(sched_info_t* out, int max);
int sched_task_count(void);
void sched_plan_info(uint64_t* shared_mask, uint64_t* spawn_mask);
uint64_t create_process_pml4(void);

// sched/elf.c
process_t* spawn_elf_process(const char* name, const char* ext);

#endif
