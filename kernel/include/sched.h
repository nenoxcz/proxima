#ifndef PROXIMA_SCHED_H
#define PROXIMA_SCHED_H
#include <stdint.h>
#include "smp.h"
#include "cpu.h"
#include "spinlock.h"

// --- VFS File Structure ---
#define MAX_FD 16

typedef struct {
    uint32_t start_cluster;
    uint32_t size;
    uint32_t offset;
    int is_open;
    uint8_t* data;      // whole file, read from disk on the first read,
                        // only when the file cache is full
    const struct fcache_file* fc;   // the cached file (shared; this file holds a reference)
    uint8_t gen;                    // the first cluster's generation at open
    // Opened for writing (SYS_CREATE): bytes gather here and go to the disk
    // in one copy-on-write commit at close or exit
    uint8_t writing, append;
    uint8_t* wbuf;
    uint32_t wlen, wcap;
    char* wpath;        // where it goes (kmalloc'd, freed at close)
    uint8_t is_dir;     // a directory opened for its entries (offset: next slot)
    uint8_t wsynced;    // fsync saved wbuf when it was wsync_len long (writes
    uint32_t wsync_len; // only append, so close need not save it again)
} file_t;

// --- Permissions (Rabbit Gate) ---
// Every program carries a user id and a set of abilities. The gate checks
// the ability a system call needs with one AND before the handler runs.
// uid 0 (root) starts with all of them; anyone can give abilities up
// (SYS_DROPCAP), nobody can take one back.
#define CAP_FS_READ   0x01   // open and read files
#define CAP_FS_WRITE  0x02   // create, write and delete files
#define CAP_SPAWN     0x04   // start programs
#define CAP_NET       0x08   // send and receive on the network
#define CAP_KILL      0x10   // stop programs of other users
#define CAP_ADMIN     0x20   // read system files, change read-only and system files
#define CAP_ALL       0x3F
#define CAP_USER      (CAP_FS_READ | CAP_FS_WRITE | CAP_SPAWN | CAP_NET)

// --- Process Control Block (PCB) & Scheduler ---
#define KERNEL_STACK_SIZE 16384 // 16 KB
#define PIT_TICK_MS 55          // boot CPU timer (PIT, 18.2 Hz)

typedef enum { TASK_READY, TASK_RUNNING, TASK_BLOCKED, TASK_SLEEPING, TASK_DEAD } task_state_t;

typedef struct process {
    // x87/SSE/AVX state. xsave needs 64-byte alignment and the heap gives 16,
    // so fpu points at the first 64-byte boundary inside fpu_raw.
    uint8_t fpu_raw[FPU_AREA_MAX + 48] __attribute__((aligned(16)));
    uint8_t* fpu;
    int id;
    volatile task_state_t state;
    uint64_t rsp;               // saved stack pointer (points to struct regs on stack)
    uint64_t cr3;               // page table root physical address
    void* kernel_stack;         // base pointer of allocated kernel stack
    file_t fds[MAX_FD];
    uint64_t map_next;  // where SYS_MAP_FILE puts the next file
    struct { const struct fcache_file* fc; uint64_t at; } maps[16];   // files mapped so far (each holds a reference)
    const struct fcache_file* exe_fc;   // its program file, whose cache pages it maps
    struct process* next;       // link in its core's run queue, sleep list or inbox
    struct process* all_next;   // list of every program (proc_lock)
    char name[13];
    uint8_t caps_start;         // Dev Hop (stage 49): its abilities when it started, so a
                                // lent ability never gives back one it dropped (in the
                                // padding after name: process_t keeps its size)
    uint8_t win;                // Win Hop (stage 66): a Windows program (sched/pe.c), also in that padding
    uint32_t uid;
    uint32_t caps;              // CAP_* this program still has
    uint32_t denied;            // system calls the gate refused
    volatile uint32_t on_cpu;   // 1 while some CPU is still on its kernel stack
    int cpu;                    // core it last ran on
    volatile int killed;
    volatile uint8_t wake_flag;  // sched_wake: end its sched_wait early
    uint64_t ring;               // Ring Hop: its call ring (user address) or 0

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

    // Thread Hop: a thread is a process_t that shares its leader's page
    // tables, files and maps. group is the leader, NULL for the leader itself.
    // The leader is freed last, after every thread of it.
    struct process* group;
    int threads;                // leader: live threads besides itself
    int counted_dead;           // thread: already taken off its leader's count
    spinlock_t mm_lock;         // leader: page table edits by any of its threads
    int mm_owner;               // leader: 1 + index of the core holding mm_lock, 0 if free
    uint64_t anon_next;         // leader: where SYS_MEM_MAP puts the next block
    uint64_t fs_base;           // this thread's FS base (thread pointer)
    uint64_t anon_bytes;        // leader: bytes handed out so far

    // Futex wait: a link in one bucket's list (futex.c), under that bucket's lock
    struct process* fx_next;
    struct process* fx_prev;
    uint64_t fx_mm, fx_addr;
    volatile int fx_bucket;     // 1 + bucket while it is linked, 0 otherwise
    int fx_counted;             // 1 + bucket while it counts in that bucket's waiters

    // Disk Hop (fcache.c, ahci.c): while it fills the file cache for a
    // program, a disk read may sleep, and a kill waits until the cache entry
    // is published (others wait on it)
    int disk_sleep;
    int kill_hold;
    // Inside a system call: kernel code running for this program may sleep
    // (an interrupt handler borrowing the core may not)
    int in_sys;
    // Leader: its working directory ("" is the root). Last, away from the
    // fields the scheduler touches all the time
    char cwd[256];
    // Key Hop (sched/handle.c), leader only
    struct pgate* pg;           // the folder it is kept in, or NULL
    struct htab* ht;            // its handles (made on first use)
    struct kobj* pobj;          // the object its process handles point at
} process_t;

// The process that owns p's memory and files
// Stage 51: fn(p, arg) on the program with this number, under proc_lock;
// -PX_ENOENT (-2) when there is none, else what fn returned
int sched_with_proc(int pid, int (*fn)(process_t*, void*), void* arg);

static inline process_t* proc_group(process_t* p) { return p && p->group ? p->group : p; }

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
    uint32_t uid, caps;
    char name[13];
} sched_info_t;

// sched/sched.c
void sched_init_process(process_t* p, const char* name);
void sched_add(process_t* p);                       // make a new program runnable
uint64_t schedule(uint64_t current_rsp, uint32_t tick_ms);  // timer interrupt
uint64_t sched_exit_current(uint64_t current_rsp);  // a user fault: drop this program
void sched_exit(void) __attribute__((noreturn));    // sys_exit
void sched_sleep(uint32_t ms);                      // sys_sleep
// Event Hop: sleep up to ms, or until sched_wake(p) from any core or an
// interrupt. Clear p->wake_flag, look at the condition, then wait: a wake
// that lands in between makes the wait return at once. Returns 1 if woken.
int sched_wait(uint32_t ms);
void sched_wake(process_t* p);
void sched_fpu_trap(void);                          // #NM: load this program's SSE state
void sched_yield(void);                             // sys_yield: let others run
int sched_kill(int pid);
void sched_kill_group(process_t* p);               // p and every thread of its process
// Kill the other threads of cur's process and wait until none of them is on a core
void sched_quiesce_group(process_t* cur);
// Start a thread of the running process at entry with rsp = stack, rdi = arg.
// Returns its id, or a negative PX_E* code.
long sched_thread_create(uint64_t entry, uint64_t stack, uint64_t arg);
int sched_owner(int pid, uint32_t* uid);          // 0 if there is no such program
uint64_t sched_now_ms(void);
int sched_wait_side(uint32_t ms);                  // stage 42: for handle.c
void sched_wake_side(process_t* p);
int sched_kill_side(int pid);
int sched_snapshot(sched_info_t* out, int max);
int sched_task_count(void);
int sched_program_cores(void);
uint64_t sched_lend_count(void);
// Leaves for good if the current program was killed while kill_hold was set
void sched_die_if_killed(void);
int sched_core_wanted(void);  // ready programs handed to an idle core (Lend Hop)
void sched_plan_info(uint64_t* shared_mask, uint64_t* spawn_mask);
uint64_t create_process_pml4(void);

// sched/elf.c
process_t* spawn_elf_process(const char* path, const char* cwd);   // cwd may be NULL

// sched/pe.c (stage 66): Windows programs
process_t* spawn_pe_args(const char* path, const char* cwd, const char* args);
process_t* spawn_pe_process(const char* path, const char* cwd);
int pe_is_exe(const char* path);
void handle_win_code(process_t* g, uint32_t code);          // stage 72
long handle_win_code_of(process_t* g, long proc_handle);
struct cpu;
void fs_switch_late(struct cpu* c, process_t* next);
struct regs;
long sys_win(struct regs* r);

#endif
