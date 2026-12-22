#include <stdint.h>
#include <stddef.h>
#include "serial.h"
#include "console.h"
#include "kstring.h"
#include "mm.h"
#include "fat32.h"
#include "fcrypt.h"
#include "fatname.h"
#include "idt.h"
#include "sched.h"
#include "syscall.h"
#include "cpu.h"
#include "terminal.h"
#include "smp.h"
#include "fcache.h"
#include "net.h"
#include "futex.h"
#include "uvm.h"
#include "rtc.h"
#include "px_cold.h"
#include "harden.h"
#include "handle.h"


// --- Rabbit Gate --------------------------------------------------------
// Every trip from a program into the kernel passes here: one table lookup
// picks the handler, and every pointer a program hands in is checked
// against its own page tables before the kernel touches it.
//
// The cheapest calls never leave this assembly: getpid, getcpu and
// uptime_ms are answered straight from this CPU's data (GS) without
// switching stacks or saving registers.

#define STR_(x) #x
#define STR(x) STR_(x)

// --- Syscall entry/exit ---
// Per CPU: swapgs makes GS point at this CPU's struct cpu, which holds the
// kernel stack of the program running here (gs:8) and a scratch slot for
// the user stack pointer (gs:16). Interrupts stay off (FMASK) until the
// handler turns them on itself.
__asm__(
    ".global syscall_entry\n\t"
    "syscall_entry:\n\t"
    "swapgs\n\t"
    "cmpq $" STR(SYS_GETPID) ", %rax\n\t"
    "je 2f\n\t"
    "cmpq $" STR(SYS_GETCPU) ", %rax\n\t"
    "je 3f\n\t"
    "cmpq $" STR(SYS_UPTIME_MS) ", %rax\n\t"
    "je 4f\n\t"
    "movq %rsp, %gs:16\n\t"
    "movq %gs:8, %rsp\n\t"
    
    // Construct interrupt regs struct layout on stack
    "pushq $0x1B\n\t"                  // User SS (0x1B)
    "pushq %gs:16\n\t"                 // User RSP
    "pushq %r11\n\t"                   // User RFLAGS
    "pushq $0x23\n\t"                  // User CS (0x23)
    "pushq %rcx\n\t"                   // User RIP
    "pushq $0\n\t"                     // Err
    "pushq $0x80\n\t"                  // Syscall pseudo Int No
    
    "pushq %r15; pushq %r14; pushq %r13; pushq %r12\n\t"
    "pushq %r11; pushq %r10; pushq %r9; pushq %r8\n\t"
    "pushq %rdi; pushq %rsi; pushq %rbp; pushq %rdx\n\t"
    "pushq %rcx; pushq %rbx; pushq %rax\n\t"
    
    "movq %rsp, %rdi\n\t"
    "call syscall_handler\n\t"
    
    "popq %rax; popq %rbx; popq %rcx; popq %rdx\n\t"
    "popq %rbp; popq %rsi; popq %rdi; popq %r8\n\t"
    "popq %r9; popq %r10; popq %r11; popq %r12\n\t"
    "popq %r13; popq %r14; popq %r15\n\t"
    
    "addq $16, %rsp\n\t"               // Skip int_no, err_code
    
    "popq %rcx\n\t"                    // Restore User RIP
    "addq $8, %rsp\n\t"                // Skip User CS
    "popq %r11\n\t"                    // Restore User RFLAGS
    "cli\n\t"                          // no interrupt between swapgs and sysret
    "swapgs\n\t"
    "popq %rsp\n\t"                    // Restore User RSP
    "sysretq\n\t"

    // Fast paths: still on the user stack with interrupts off, so only
    // RAX (and RDX, saved in the scratch slot) may change.
    "2:\n\t"                           // getpid
    "movslq %gs:" STR(CPU_OFF_CURRENT_PID) ", %rax\n\t"
    "swapgs\n\t"
    "sysretq\n\t"
    "3:\n\t"                           // getcpu
    "movslq %gs:" STR(CPU_OFF_INDEX) ", %rax\n\t"
    "swapgs\n\t"
    "sysretq\n\t"
    "4:\n\t"                           // uptime_ms from the TSC, like sched_now_ms
    "movq %rdx, %gs:16\n\t"
    "cmpq $0, tsc_ms_mult(%rip)\n\t"
    "je 5f\n\t"
    "rdtsc\n\t"
    "shlq $32, %rdx\n\t"
    "orq %rdx, %rax\n\t"
    "subq tsc_boot(%rip), %rax\n\t"
    "mulq tsc_ms_mult(%rip)\n\t"     // high half of (tsc - boot) * mult
    "movq %rdx, %rax\n\t"
    "movq %gs:16, %rdx\n\t"
    "swapgs\n\t"
    "sysretq\n\t"
    "5:\n\t"                           // not calibrated yet: timer_ticks * 54925 / 1000
    "movq timer_ticks(%rip), %rax\n\t"
    "imulq $54925, %rax, %rax\n\t"
    "shrq $3, %rax\n\t"
    "movabsq $0x20C49BA5E353F7CF, %rdx\n\t"
    "mulq %rdx\n\t"
    "movq %rdx, %rax\n\t"
    "shrq $4, %rax\n\t"
    "movq %gs:16, %rdx\n\t"
    "swapgs\n\t"
    "sysretq\n\t"
);

// Program output also goes to the serial port when this is on (slow: the
// port is written one byte at a time). The terminal's `serial` command
// flips it.
volatile int syscall_serial_echo = 0;

// --- Checking user pointers ---
// A program may only hand the kernel addresses that are below the kernel
// half and mapped in its own page tables with the user bit (and the write
// bit when the kernel will write there).

#define USER_TOP 0x0000800000000000ULL

static int user_page_ok(uint64_t* pml4, uint64_t va, int write) {
    uint64_t need = PTE_PRESENT | PTE_USER | (write ? PTE_WRITE : 0);
    uint64_t* t = pml4;
    for (int level = 3; level >= 0; level--) {
        uint64_t e = t[(va >> (12 + 9 * level)) & 0x1FF];
        if (!(e & PTE_PRESENT) && (e & PTE_LAZY) && level <= 1) {
            // reserved, not filled yet: the copy's first touch fills it
            return (e & PTE_USER) && (!write || (e & PTE_WRITE));
        }
        if ((e & need) != need) return 0;
        if (level == 0 || ((e & PTE_HUGE) && level <= 2)) return 1;
        t = (uint64_t*)((e & 0x000FFFFFFFFFF000ULL) + HHDM_OFFSET);
    }
    return 1;
}

static inline uint64_t* user_pml4(void) {
    uint64_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    return (uint64_t*)((cr3 & 0x000FFFFFFFFFF000ULL) + HHDM_OFFSET);
}

// 1 when [addr, addr+len) is all usable by the program
int user_range_ok(uint64_t addr, uint64_t len, int write) {
    if (addr == 0) return 0;
    if (len == 0) return 1;
    uint64_t end = addr + len;
    if (end < addr || end > USER_TOP) return 0;
    uint64_t* pml4 = user_pml4();
    for (uint64_t va = addr & ~0xFFFULL; va < end; va += PAGE_SIZE) {
        if (!user_page_ok(pml4, va, write)) return 0;
    }
    harden_stac();   // checked: the kernel may touch it until it returns to the program
    return 1;
}

// Copy a NUL-terminated string from the program, checking each page as the
// copy reaches it. Returns its length, or -1 for a bad pointer. The copy
// is cut at max-1 chars and always terminated.
static long copy_user_string(char* dst, const char* src, long max) {
    uint64_t a = (uint64_t)src;
    if (a == 0 || a >= USER_TOP) return -1;
    uint64_t* pml4 = user_pml4();
    uint64_t checked_page = 1;   // not a page address
    long n = 0;
    harden_stac();               // each page is checked below before it is read
    while (n < max - 1) {
        uint64_t va = a + (uint64_t)n;
        if (va >= USER_TOP) return -1;
        if ((va & ~0xFFFULL) != checked_page) {
            if (!user_page_ok(pml4, va, 0)) return -1;
            checked_page = va & ~0xFFFULL;
        }
        char ch = src[n];
        if (!ch) break;
        dst[n++] = ch;
    }
    dst[n] = 0;
    return n;
}

// --- System calls ---

static void sys_write(struct regs* r) {
    // The terminal is drawn by core 0, so the text is queued for it instead
    // of drawn from this core.
    char line[256];
    if (copy_user_string(line, (const char*)r->rdi, sizeof line) < 0) {
        r->rax = (uint64_t)-1;
        return;
    }
    if (syscall_serial_echo) {
        write_serial(line);
    }
    if (line[0]) terminal_post(line);
    r->rax = 0;
}

// The process lock. While it waits, it answers TLB flush requests: the
// holder may be unmapping memory and waiting for this very core to flush.

static void sys_exit(struct regs* r) {
    (void)r;
    process_t* g = proc_group(current_process);
    sched_quiesce_group(current_process);  // its other threads stop first
    uvm_lock(g);
    syscall_close_all(g);                  // files being written are saved
    uvm_unlock(g);
    sched_exit();
}

// --- Threads, memory, futex ---

// A thread ends; the first thread ending ends the whole process
// A thread ends. rdi/rsi may name its own stack (base, length): it is given
// back here, on the kernel stack, once nothing in the program runs on it.
static void sys_thread_exit(struct regs* r) {
    if (!current_process->group) { sys_exit(r); return; }
    uint64_t base = r->rdi, len = r->rsi;
    if (base && len) {
        process_t* g = proc_group(current_process);
        uvm_lock(g);
        uvm_unmap(g, base, len);    // a bad range is refused; the thread ends anyway
        uvm_unlock(g);
    }
    sched_exit();
}

static void sys_thread_create(struct regs* r) {
    uint64_t entry = r->rdi, stack = r->rsi;
    if (entry >= USER_TOP || stack < 16 || !user_range_ok(stack - 16, 16, 1)) {
        r->rax = (uint64_t)-PX_EINVAL;
        return;
    }
    r->rax = (uint64_t)sched_thread_create(entry, stack, r->rdx);
}

// Zeroed memory for the program (heap, thread stacks, anything mlibc's
// malloc and mmap want): see mm/uvm.c. mm_lock is held (dispatch).
static void sys_mem_map(struct regs* r) {
    r->rax = (uint64_t)uvm_map(proc_group(current_process), 0, r->rdi, UVM_WRITE);
}
static void sys_vm_map(struct regs* r) {
    int prot = (r->rdx & PX_VM_WRITE ? UVM_WRITE : 0) | (r->rdx & PX_VM_FIXED ? UVM_FIXED : 0) |
               (r->rdx & PX_VM_SMALL ? UVM_SMALL : 0) | (r->rdx & PX_VM_EXEC ? UVM_EXEC : 0);
    r->rax = (uint64_t)uvm_map(proc_group(current_process), r->rdi, r->rsi, prot);
}
static void sys_vm_unmap(struct regs* r) {
    r->rax = (uint64_t)uvm_unmap(proc_group(current_process), r->rdi, r->rsi);
}
static void sys_vm_protect(struct regs* r) {
    r->rax = (uint64_t)uvm_protect(proc_group(current_process), r->rdi, r->rsi,
                                   (r->rdx & PX_VM_WRITE ? UVM_WRITE : 0) |
                                   (r->rdx & PX_VM_EXEC ? UVM_EXEC : 0));
}

// Thread pointer: mlibc keeps each thread's control block behind FS
static void sys_set_fs(struct regs* r) {
    uint64_t v = r->rdi;
    if (v >= USER_TOP) { r->rax = (uint64_t)-PX_EINVAL; return; }
    current_process->fs_base = v;
    wrmsr(0xC0000100, v);
    this_cpu()->fs_live = v;
    r->rax = 0;
}

static void sys_seek(struct regs* r) {
    process_t* g = proc_group(current_process);
    int fd = (int)r->rdi;
    if (fd < 0 || fd >= MAX_FD || !g->fds[fd].is_open) { r->rax = (uint64_t)-PX_EBADF; return; }
    file_t* f = &g->fds[fd];
    int64_t size = f->writing ? (int64_t)f->wlen : (int64_t)f->size;
    int64_t base = r->rdx == 0 ? 0 : r->rdx == 1 ? (int64_t)f->offset : r->rdx == 2 ? size : -1;
    int64_t to = base + (int64_t)r->rsi;
    if (f->writing) {
        // Writes only append: asking where the end is (what stdio does
        // before its first write) is fine, moving anywhere else is not
        int64_t at = (int64_t)f->wlen;
        if (r->rdx == 1) base = at;
        r->rax = (base >= 0 && base + (int64_t)r->rsi == at) ? (uint64_t)at : (uint64_t)-PX_EINVAL;
        return;
    }
    if (base < 0 || to < 0 || to > 0xFFFFFFFFLL) {
        r->rax = (uint64_t)-PX_EINVAL;
        return;
    }
    f->offset = (uint32_t)to;
    r->rax = (uint64_t)to;
}

static void sys_fstat(struct regs* r) {
    process_t* g = proc_group(current_process);
    int fd = (int)r->rdi;
    if (fd < 0 || fd >= MAX_FD || !g->fds[fd].is_open) { r->rax = (uint64_t)-PX_EBADF; return; }
    if (!user_range_ok(r->rsi, sizeof(px_stat_t), 1)) { r->rax = (uint64_t)-PX_EINVAL; return; }
    file_t* f = &g->fds[fd];
    px_stat_t* st = (px_stat_t*)r->rsi;
    st->size = f->writing ? f->wlen : f->size;
    st->kind = f->is_dir ? 3 : 1;
    st->attr = 0;
    r->rax = 0;
}

// Real time = clock at boot (CMOS, read once) + time since boot
static uint64_t ns_since_boot(void) {
    if (!tsc_per_ms) return sched_now_ms() * 1000000ULL;
    uint64_t t;
    __asm__ volatile("rdtsc; shl $32, %%rdx; or %%rdx, %%rax" : "=a"(t) : : "rdx");
    uint64_t d = t - tsc_boot;     // same sum programs do from the time page
    return (uint64_t)(((unsigned __int128)d * tsc_ns_mult) >> 32);
}
static int64_t days_from_civil(int64_t y, unsigned m, unsigned d) {
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}
static uint64_t boot_epoch_ns;
static void sys_clock(struct regs* r) {
    uint64_t up = ns_since_boot();
    if (r->rdi == 1) { r->rax = up; return; }
    if (!boot_epoch_ns) {
        rtc_time_t t;
        rtc_read(&t);
        int64_t secs = days_from_civil(t.year, t.month, t.day) * 86400 + t.hour * 3600 + t.min * 60 + t.sec;
        boot_epoch_ns = (uint64_t)secs * 1000000000ULL - up;
        uint64_t tpp = __atomic_load_n(&time_page_phys, __ATOMIC_ACQUIRE);
        if (tpp) __atomic_store_n((uint64_t*)(tpp + HHDM_OFFSET) + 4, boot_epoch_ns, __ATOMIC_RELEASE);
    }
    r->rax = boot_epoch_ns + up;
}

// Bytes to the terminal; unlike SYS_WRITE they need no NUL and may hold any
// length (posted in pieces of up to 255)
static void sys_console_write(struct regs* r) {
    uint64_t buf = r->rdi, len = r->rsi;
    if (len > (1 << 20) || !user_range_ok(buf, len, 0)) { r->rax = (uint64_t)-PX_EINVAL; return; }
    char line[256];
    for (uint64_t done = 0; done < len;) {
        int n = 0;
        while (done < len && n < 255) {
            char ch = ((const char*)buf)[done++];
            if (ch) line[n++] = ch;
        }
        line[n] = 0;
        if (syscall_serial_echo) write_serial(line);
        if (n) terminal_post(line);
    }
    r->rax = len;
}

static void sys_futex_wait(struct regs* r) {
    r->rax = (uint64_t)futex_wait(r->rdi, (uint32_t)r->rsi, (uint32_t)r->rdx);
}
static void sys_futex_wake(struct regs* r) {
    r->rax = (uint64_t)futex_wake(r->rdi, (uint32_t)r->rsi);
}
// Cores programs can use (all of them)
static void sys_ncpu(struct regs* r) {
    r->rax = (uint64_t)sched_program_cores();
}

static uint64_t ring_drain(struct regs* r);

static void sys_sleep(struct regs* r) {
    if (current_process->ring) ring_drain(r);   // it gives up the core anyway
    uint64_t ms = r->rdi;
    if (ms > 600000) ms = 600000;
    sched_sleep((uint32_t)ms);
    r->rax = 0;
}

static void sys_yield(struct regs* r) {
    if (current_process->ring) ring_drain(r);
    sched_yield();
    r->rax = 0;
}

// Only reached when the assembly fast path is skipped (it never is today),
// kept so the table stays complete.
static void sys_getcpu(struct regs* r) { r->rax = (uint64_t)this_cpu()->index; }
static void sys_uptime_ms(struct regs* r) { r->rax = sched_now_ms(); }
static void sys_getpid(struct regs* r) {
    r->rax = current_process ? (uint64_t)current_process->id : 0;
}

static long fs_error(int rc);

// A path from the program, made absolute against its working directory, and
// inside its folder when it is kept in one (stage 42). Out of line since
// stage 42 (kernel/layout.order puts it beside the calls; their _pad fillers
// keep them at their stage 41 size)
__attribute__((noinline)) static long user_path(process_t* g, uint64_t up, char* out) {
    char buf[FS_PATH_MAX];
    if (copy_user_string(buf, (const char*)up, sizeof buf) < 0) return -PX_EINVAL;
    if (fs_path_join(g->cwd, buf, out, FS_PATH_MAX) < 0) return -PX_ENAMETOOLONG;
    if (__builtin_expect(g->pg != 0, 0) && !handle_jail_ok(g->pg, out)) { g->denied++; return -PX_EPERM; }
    return 0;
}

static void sys_open(struct regs* r) {
    if (!current_process) { r->rax = (uint64_t)-1; return; }
    process_t* g = proc_group(current_process);
    char path[FS_PATH_MAX];
    long e = user_path(g, r->rdi, path);
    if (e) { r->rax = (uint64_t)e; return; }
    fat32_info_t in;
    int rc = fat32_lookup(path, &in, 1);
    if (rc != FSE_OK) { r->rax = (uint64_t)fs_error(rc); return; }
    uint32_t cluster = in.cluster, size = in.size;
    uint8_t attr = in.attr, gen = in.gen;
    // System files are for programs that can administer the machine
    if ((attr & FAT_ATTR_SYS) && !(current_process->caps & CAP_ADMIN)) {
        current_process->denied++;
        r->rax = (uint64_t)-PX_EPERM;
        return;
    }

    int fd = -1;
    for (int i = 0; i < MAX_FD; i++) {
        if (!proc_group(current_process)->fds[i].is_open) {
            fd = i;
            break;
        }
    }
    if (fd == -1) {
        r->rax = (uint64_t)-1;
        return;
    }

    proc_group(current_process)->fds[fd].start_cluster = cluster;
    proc_group(current_process)->fds[fd].size = size;
    proc_group(current_process)->fds[fd].offset = 0;
    proc_group(current_process)->fds[fd].is_open = 1;
    proc_group(current_process)->fds[fd].data = NULL;
    proc_group(current_process)->fds[fd].fc = NULL;
    proc_group(current_process)->fds[fd].gen = gen;
    proc_group(current_process)->fds[fd].writing = 0;
    proc_group(current_process)->fds[fd].is_dir = (attr & 0x10) != 0;
    if (attr & 0x10) proc_group(current_process)->fds[fd].size = 0;
    r->rax = (uint64_t)fd;
}

static void sys_read(struct regs* r) {
    int fd = (int)r->rdi;
    uint64_t buf = r->rsi;
    uint64_t count = r->rdx;

    if (!current_process || fd < 0 || fd >= MAX_FD || !proc_group(current_process)->fds[fd].is_open) {
        r->rax = (uint64_t)-1;
        return;
    }

    file_t* f = &proc_group(current_process)->fds[fd];
    if (f->is_dir) { r->rax = (uint64_t)-PX_EISDIR; return; }
    if (f->offset >= f->size) {
        r->rax = 0;
        return;
    }

    uint32_t to_read = count > f->size - f->offset ? f->size - f->offset : (uint32_t)count;
    if (!user_range_ok(buf, to_read, 1)) {
        r->rax = (uint64_t)-1;
        return;
    }

    // Zero-copy Hop: the file comes from the shared page cache, read from
    // the disk once while it stays cached. Only when the cache has no room
    // does the program get its own copy (read once per open).
    if (!f->fc && !f->data) f->fc = fcache_get_wait(f->start_cluster, f->size, f->gen, 1);
    if (f->fc) {
        to_read = fcache_copy(f->fc, f->offset, (void*)buf, to_read);
    } else {
        if (!f->data) {
            uint8_t* data = (uint8_t*)kmalloc(f->size);
            if (!data) {
                r->rax = (uint64_t)-1;
                return;
            }
            if (fcrypt_read_file(f->start_cluster, f->size, data) != f->size) {
                kfree(data);
                r->rax = (uint64_t)-1;
                return;
            }
            f->data = data;
        }
        memcpy((void*)buf, f->data + f->offset, to_read);
    }
    f->offset += to_read;
    r->rax = to_read;
}

static long fs_error(int rc) {
    switch (rc) {
    case FSE_OK: return 0;
    case FSE_PERM: return -PX_EPERM;
    case FSE_NOENT: return -PX_ENOENT;
    case FSE_SPACE: return -PX_ENOSPC;
    case FSE_NAME: return -PX_EINVAL;
    case FSE_EXISTS: return -PX_EEXIST;
    case FSE_BUSY: return -PX_EBUSY;
    case FSE_ISDIR: return -PX_EISDIR;
    case FSE_NOTDIR: return -PX_ENOTDIR;
    case FSE_NOTEMPTY: return -PX_ENOTEMPTY;
    default: return -PX_EIO;
    }
}

// A file opened for writing goes to the disk at close
PX_SIDE static long close_save(process_t* p, file_t* f) {
    long ret = 0;
    uint32_t fl = (f->append ? FSW_APPEND : 0) | ((p->caps & CAP_ADMIN) ? FSW_ROOT : 0);
    if (f->wsynced && f->wlen == f->wsync_len) {
        kfree(f->wbuf);           // fsync already saved it as it is
    } else {
        // The buffer is the file system's now: it frees it once the
        // writes from it have ended, so close need not wait for them
        ret = fs_error(fat32_save(f->wpath, f->wbuf, f->wlen, fl | FSW_GIFT));
        if (ret == -PX_EPERM) p->denied++;
    }
    f->wbuf = NULL;
    kfree(f->wpath);
    f->wpath = NULL;
    f->writing = 0;
    return ret;
}

// Close one descriptor
__attribute__((noinline)) static long close_fd(process_t* p, int fd) {
    file_t* f = &p->fds[fd];
    long ret = 0;
    if (f->writing) ret = close_save(p, f);
    f->is_open = 0;
    kfree(f->data);
    f->data = NULL;
    fcache_put(f->fc);
    f->fc = NULL;
    return ret;
}

// close_fd's saving part moved to close_save; this keeps what follows
// where it was (kernel/layout.order)
PX_PAD(close_fd_pad, 192)

void syscall_close_all(process_t* p) {
    for (int i = 0; i < MAX_FD; i++)
        if (p->fds[i].is_open) close_fd(p, i);
}

static void sys_close(struct regs* r) {
    int fd = (int)r->rdi;
    if (!current_process || fd < 0 || fd >= MAX_FD || !proc_group(current_process)->fds[fd].is_open) {
        r->rax = (uint64_t)-1;
        return;
    }
    r->rax = (uint64_t)close_fd(proc_group(current_process), fd);
}

// Open a file for writing. Nothing reaches the disk until close: then the
// whole file is written to new clusters and swapped in (fat32.c)
static void sys_create(struct regs* r) {
    process_t* p = proc_group(current_process);
    char path[FS_PATH_MAX];
    long e = user_path(p, r->rdi, path);
    if (e) { r->rax = (uint64_t)e; return; }
    // Refuse early when the file is protected, is a directory or has no
    // directory to go in, so the program learns at open and not at close
    fat32_info_t in;
    int rc = fat32_lookup(path, &in, 0);
    if (rc == FSE_OK) {
        if (in.attr & 0x18) { r->rax = (uint64_t)-PX_EISDIR; return; }
        if ((in.attr & (FAT_ATTR_RO | FAT_ATTR_SYS)) && !(p->caps & CAP_ADMIN)) {
            p->denied++;
            r->rax = (uint64_t)-PX_EPERM;
            return;
        }
    } else if (rc == FSE_NOENT) {
        int cut = 0;
        for (int i = 0; path[i]; i++) if (path[i] == '/') cut = i;
        fat_name_t nm;
        int nlen = 0;
        while (path[cut + 1 + nlen]) nlen++;
        if (!fat_name_parse(path + cut + 1, nlen, &nm)) { r->rax = (uint64_t)-PX_EINVAL; return; }
        if (cut) {                          // its directory must be there
            path[cut] = 0;
            rc = fat32_lookup(path, &in, 0);
            path[cut] = '/';
            if (rc != FSE_OK) { r->rax = (uint64_t)fs_error(rc); return; }
            if (!(in.attr & 0x10)) { r->rax = (uint64_t)-PX_ENOTDIR; return; }
        }
    } else {
        r->rax = (uint64_t)fs_error(rc);
        return;
    }
    int plen = 0;
    while (path[plen]) plen++;
    char* wp = (char*)kmalloc((size_t)plen + 1);
    if (!wp) { r->rax = (uint64_t)-PX_ENOMEM; return; }
    memcpy(wp, path, (size_t)plen + 1);
    int fd = -1;
    for (int i = 0; i < MAX_FD; i++) if (!p->fds[i].is_open) { fd = i; break; }
    if (fd < 0) { kfree(wp); r->rax = (uint64_t)-1; return; }
    file_t* f = &p->fds[fd];
    memset(f, 0, sizeof *f);
    f->is_open = 1;
    f->writing = 1;
    f->append = r->rsi == 1;
    f->wpath = wp;
    r->rax = (uint64_t)fd;
}

static void sys_fwrite(struct regs* r) {
    process_t* p = proc_group(current_process);
    int fd = (int)r->rdi;
    uint64_t buf = r->rsi, len = r->rdx;
    if (fd < 0 || fd >= MAX_FD || !p->fds[fd].is_open || !p->fds[fd].writing ||
        !user_range_ok(buf, len, 0)) {
        r->rax = (uint64_t)-1;
        return;
    }
    file_t* f = &p->fds[fd];
    if ((uint64_t)f->wlen + len > FAT32_WRITE_MAX) { r->rax = (uint64_t)-PX_ENOSPC; return; }
    if (f->wlen + len > f->wcap) {
        uint32_t cap = f->wcap ? f->wcap : 512;
        while (cap < f->wlen + len) cap *= 2;
        uint8_t* nb = (uint8_t*)kmalloc(cap);
        if (!nb) { r->rax = (uint64_t)-PX_ENOSPC; return; }
        if (f->wlen) memcpy(nb, f->wbuf, f->wlen);
        kfree(f->wbuf);
        f->wbuf = nb;
        f->wcap = cap;
    }
    memcpy(f->wbuf + f->wlen, (const void*)buf, len);
    f->wlen += (uint32_t)len;
    r->rax = len;
}

static void sys_unlink(struct regs* r) {
    process_t* p = proc_group(current_process);
    char path[FS_PATH_MAX];
    long ret = user_path(p, r->rdi, path);
    if (!ret) ret = fs_error(fat32_delete(path, (p->caps & CAP_ADMIN) ? FSW_ROOT : 0));
    if (ret == -PX_EPERM) p->denied++;
    r->rax = (uint64_t)ret;
}

static void sys_mkdir(struct regs* r) {
    process_t* p = proc_group(current_process);
    char path[FS_PATH_MAX];
    long ret = user_path(p, r->rdi, path);
    if (!ret) ret = fs_error(fat32_mkdir(path, 0));
    r->rax = (uint64_t)ret;
}

static void sys_rmdir(struct regs* r) {
    process_t* p = proc_group(current_process);
    char path[FS_PATH_MAX];
    long ret = user_path(p, r->rdi, path);
    if (!ret) ret = fs_error(fat32_rmdir(path, (p->caps & CAP_ADMIN) ? FSW_ROOT : 0));
    if (ret == -PX_EPERM) p->denied++;
    r->rax = (uint64_t)ret;
}

static void sys_rename(struct regs* r) {
    process_t* p = proc_group(current_process);
    char from[FS_PATH_MAX], to[FS_PATH_MAX];
    long ret = user_path(p, r->rdi, from);
    if (!ret) ret = user_path(p, r->rsi, to);
    if (!ret) ret = fs_error(fat32_rename(from, to, (p->caps & CAP_ADMIN) ? FSW_ROOT : 0));
    if (ret == -PX_EPERM) p->denied++;
    r->rax = (uint64_t)ret;
}

static void sys_stat(struct regs* r) {
    process_t* p = proc_group(current_process);
    char path[FS_PATH_MAX];
    long ret = user_path(p, r->rdi, path);
    if (ret) { r->rax = (uint64_t)ret; return; }
    if (!user_range_ok(r->rsi, sizeof(px_stat_t), 1)) { r->rax = (uint64_t)-PX_EINVAL; return; }
    fat32_info_t in;
    int rc = fat32_lookup(path, &in, 0);
    if (rc != FSE_OK) { r->rax = (uint64_t)fs_error(rc); return; }
    if (in.attr & 0x08) { r->rax = (uint64_t)-PX_ENOENT; return; }
    px_stat_t* st = (px_stat_t*)r->rsi;
    st->size = (in.attr & 0x10) ? 0 : in.size;
    st->kind = (in.attr & 0x10) ? 3 : 1;
    st->attr = in.attr;
    r->rax = 0;
}

struct rd_ctx { uint8_t* buf; uint32_t len, used; int full; };

static int rd_put(const char* name, int n, const fat32_dirent_t* d, uint32_t slot, void* x) {
    struct rd_ctx* c = (struct rd_ctx*)x;
    if (!name) { c->used = 0; c->full = 0; return 0; }   // the directory changed: start over
    if (n > 255) n = 255;
    uint32_t rl = (uint32_t)(sizeof(px_dirent_t) + n + 1 + 7) & ~7u;
    if (c->used + rl > c->len) { c->full = 1; return 1; }
    px_dirent_t* e = (px_dirent_t*)(c->buf + c->used);
    uint32_t cl = ((uint32_t)d->fst_clus_hi << 16) | d->fst_clus_lo;
    e->ino = cl ? cl : 0x100000000ULL + slot;
    e->next = slot + 1;
    e->reclen = (uint16_t)rl;
    e->type = (d->attr & 0x10) ? 3 : 1;
    e->namelen = (uint8_t)n;
    memcpy(e->name, name, (size_t)n);
    e->name[n] = 0;
    c->used += rl;
    return 0;
}

static void sys_readdir(struct regs* r) {
    process_t* g = proc_group(current_process);
    int fd = (int)r->rdi;
    if (fd < 0 || fd >= MAX_FD || !g->fds[fd].is_open) { r->rax = (uint64_t)-PX_EBADF; return; }
    file_t* f = &g->fds[fd];
    if (!f->is_dir) { r->rax = (uint64_t)-PX_ENOTDIR; return; }
    uint32_t len = r->rdx > 65536 ? 65536 : (uint32_t)r->rdx;
    if (!user_range_ok(r->rsi, len, 0)) { r->rax = (uint64_t)-PX_EINVAL; return; }
    struct rd_ctx c = { (uint8_t*)r->rsi, len, 0, 0 };
    uint32_t next = f->offset;
    int rc = fat32_list_dir(f->start_cluster, f->offset, rd_put, &c, &next);
    if (rc != FSE_OK) { r->rax = (uint64_t)fs_error(rc); return; }
    if (!c.used && c.full) { r->rax = (uint64_t)-PX_EINVAL; return; }   // not even one fits
    f->offset = next;
    r->rax = c.used;
}

static void sys_chdir(struct regs* r) {
    process_t* g = proc_group(current_process);
    char path[FS_PATH_MAX];
    long ret = user_path(g, r->rdi, path);
    if (ret) { r->rax = (uint64_t)ret; return; }
    fat32_info_t in;
    int rc = fat32_lookup(path, &in, 0);
    if (rc != FSE_OK) { r->rax = (uint64_t)fs_error(rc); return; }
    if (!(in.attr & 0x10)) { r->rax = (uint64_t)-PX_ENOTDIR; return; }
    memcpy(g->cwd, path, FS_PATH_MAX);
    r->rax = 0;
}

static void sys_getcwd(struct regs* r) {
    process_t* g = proc_group(current_process);
    const char* c = g->cwd[0] ? g->cwd : "/";
    uint64_t n = 0;
    while (c[n]) n++;
    if (r->rsi < n + 1) { r->rax = (uint64_t)-PX_ERANGE; return; }
    if (!user_range_ok(r->rdi, n + 1, 0)) { r->rax = (uint64_t)-PX_EINVAL; return; }
    memcpy((void*)r->rdi, c, n + 1);
    r->rax = n;
}

// fsync (fd) and sync (fd -1): saves so far are on the disk, safe from a
// power cut. A file open for writing is saved first, as it is now (an
// appended part then leaves the buffer: it is in the file).
// (px_ name: its error jump table, .rodata.px_sys_fsync, goes to the cold
// segment with it rather than moving every table after it in .rodata)
PX_SIDE static void px_sys_fsync(struct regs* r) {
    process_t* p = proc_group(current_process);
    long fd = (long)r->rdi;
    long ret = 0;
    if (fd >= 0) {
        if (fd >= MAX_FD || !p->fds[fd].is_open) { r->rax = (uint64_t)-PX_EBADF; return; }
        file_t* f = &p->fds[fd];
        if (f->writing && !(f->wsynced && f->wlen == f->wsync_len)) {
            uint32_t fl = (f->append ? FSW_APPEND : 0) | ((p->caps & CAP_ADMIN) ? FSW_ROOT : 0);
            ret = fs_error(fat32_save(f->wpath, f->wbuf, f->wlen, fl));
            if (ret == -PX_EPERM) p->denied++;
            if (!ret) {
                if (f->append) f->wlen = 0;
                f->wsynced = 1;
                f->wsync_len = f->wlen;
            }
        }
    }
    if (!fat32_fsync() && !ret) ret = -PX_EIO;
    r->rax = (uint64_t)ret;
}

static void sys_whoami(struct regs* r) {
    process_t* p = proc_group(current_process);
    r->rax = (uint64_t)p->uid | ((uint64_t)p->caps << 32);
}

// Give abilities up for good (like OpenBSD's pledge): a program that only
// needs to compute can drop everything before it reads its input
static void sys_dropcap(struct regs* r) {
    process_t* p = proc_group(current_process);
    p->caps &= ~(uint32_t)r->rdi;
    r->rax = p->caps;
}

// Map an open file into the program, read-only, and return its address.
// The pages are the file cache's own: nothing is copied, and every program
// that maps the same file shares the same memory.
#define MAP_BASE 0x10000000ULL
#define MAP_TOP  0x40000000ULL
// Mapping a file is done once per program: beside the cold code, with a
// filler in its old place so the system calls after it stay put
PX_PAD(sys_map_file_pad, 1008)   // stage 42: + user_path (144) in front
PX_SIDE static void sys_map_file(struct regs* r) {
    int fd = (int)r->rdi;
    process_t* p = proc_group(current_process);
    if (!p || fd < 0 || fd >= MAX_FD || !p->fds[fd].is_open) {
        r->rax = 0;
        return;
    }
    file_t* f = &p->fds[fd];
    if (f->is_dir || f->writing) { r->rax = 0; return; }
    if (!f->fc) f->fc = fcache_get_wait(f->start_cluster, f->size, f->gen, 1);
    if (!f->fc || f->fc->npages == 0) {
        r->rax = 0;
        return;
    }
    // A file is mapped once per program: mapping it again gives back the
    // same address (the pages never change, so there is nothing to redo)
    int slot = -1;
    for (int i = 0; i < 16; i++) {
        if (p->maps[i].fc == f->fc) {
            r->rax = p->maps[i].at;
            return;
        }
        if (!p->maps[i].fc && slot < 0) slot = i;
    }
    if (slot < 0) {
        r->rax = 0;
        return;
    }
    if (p->map_next < MAP_BASE) p->map_next = MAP_BASE;
    uint64_t at = p->map_next;
    uint64_t len = (uint64_t)f->fc->npages * PAGE_SIZE;
    if (at + len > MAP_TOP) {
        r->rax = 0;
        return;
    }
    p->map_next = at + len + PAGE_SIZE;   // leave a gap page between files
    uint64_t* pml4 = (uint64_t*)(p->cr3 + HHDM_OFFSET);
    for (uint32_t i = 0; i < f->fc->npages; i++)
        vmm_map_page(pml4, at + (uint64_t)i * PAGE_SIZE, f->fc->phys[i],
                     PTE_PRESENT | PTE_USER | PTE_SHARED | pte_nx);
    fcache_hold(f->fc);              // the mapping outlives the open file
    p->maps[slot].fc = f->fc;
    p->maps[slot].at = at;
    r->rax = at;
}

// --- Network ---
// udp_send: rdi = ip | dport << 32 | sport << 48, rsi = buf, rdx = len
static void sys_udp_send(struct regs* r) {
    uint64_t a = r->rdi, len = r->rdx;
    if (len > 1472 || !user_range_ok(r->rsi, len, 0)) { r->rax = (uint64_t)-PX_EINVAL; return; }
    int ok = net_udp_send((uint32_t)a, (uint16_t)(a >> 32), (uint16_t)(a >> 48),
                          (const void*)r->rsi, (uint32_t)len);
    r->rax = ok ? len : (uint64_t)-PX_EIO;
}

// udp_recv: rdi = port, rsi = buf, rdx = max | timeout ms << 32;
// the length, with the sender's address in r8 (ip | port << 32)
static void sys_udp_recv(struct regs* r) {
    uint32_t max = (uint32_t)r->rdx, timeout = (uint32_t)(r->rdx >> 32);
    if (max > 1472) max = 1472;
    if (timeout > 60000) timeout = 60000;
    if (!user_range_ok(r->rsi, max, 1)) { r->rax = (uint64_t)-PX_EINVAL; return; }
    // Received into the kernel first: the program's page is only touched
    // once the data is there
    uint8_t tmp[1472];
    uint32_t ip = 0;
    uint16_t port = 0;
    long n = net_udp_recv((uint16_t)r->rdi, tmp, max, timeout, &ip, &port, 1);
    if (n < 0) { r->rax = (uint64_t)-PX_EIO; return; }
    memcpy((void*)r->rsi, tmp, (uint64_t)n);
    r->r8 = (uint64_t)ip | ((uint64_t)port << 32);
    r->rax = (uint64_t)n;
}

static void sys_ping(struct regs* r) {
    uint32_t timeout = (uint32_t)r->rsi;
    if (timeout == 0 || timeout > 10000) timeout = 1000;
    long us = net_ping((uint32_t)r->rdi, timeout, 1);
    r->rax = us < 0 ? (uint64_t)-PX_EIO : (uint64_t)us;
}

// TCP: the handle's connection belongs to the calling program. Data is
// copied straight between the program's buffer (checked here) and the
// connection's rings.
static void sys_tcp_connect(struct regs* r) {
    uint32_t t = (uint32_t)r->rsi;
    if (t == 0 || t > 60000) t = 5000;
    r->rax = (uint64_t)tcp_connect((uint32_t)r->rdi, (uint16_t)(r->rdi >> 32), t);
}

static void sys_tcp_listen(struct regs* r) { r->rax = (uint64_t)tcp_listen((uint16_t)r->rdi); }

static void sys_tcp_accept(struct regs* r) {
    uint32_t t = (uint32_t)r->rsi, ip = 0;
    uint16_t port = 0;
    if (t > 600000) t = 600000;
    long h = tcp_accept((long)r->rdi, t, &ip, &port);
    if (h >= 0) r->r8 = (uint64_t)ip | ((uint64_t)port << 32);
    r->rax = (uint64_t)h;
}

static void sys_tcp_send(struct regs* r) {
    uint64_t len = r->rdx;
    if (len > (1u << 24) || !user_range_ok(r->rsi, len, 0)) { r->rax = (uint64_t)-PX_EINVAL; return; }
    r->rax = (uint64_t)tcp_send((long)r->rdi, (const void*)r->rsi, (uint32_t)len, 30000);
}

static void sys_tcp_recv(struct regs* r) {
    uint32_t max = (uint32_t)r->rdx, t = (uint32_t)(r->rdx >> 32);
    if (t > 600000) t = 600000;
    if (!max || !user_range_ok(r->rsi, max, 1)) { r->rax = (uint64_t)-PX_EINVAL; return; }
    r->rax = (uint64_t)tcp_recv((long)r->rdi, (void*)r->rsi, max, t);
}

static void sys_tcp_close(struct regs* r) { r->rax = (uint64_t)tcp_close((long)r->rdi); }

static void sys_batch(struct regs* r);
static void sys_ring_setup(struct regs* r);
static void sys_ring_enter(struct regs* r);

typedef void (*syscall_fn)(struct regs*);

static const syscall_fn syscall_table[SYS_COUNT] = {
    [SYS_WRITE]     = sys_write,
    [SYS_EXIT]      = sys_exit,
    [SYS_OPEN]      = sys_open,
    [SYS_READ]      = sys_read,
    [SYS_CLOSE]     = sys_close,
    [SYS_SLEEP]     = sys_sleep,
    [SYS_GETCPU]    = sys_getcpu,
    [SYS_UPTIME_MS] = sys_uptime_ms,
    [SYS_GETPID]    = sys_getpid,
    [SYS_YIELD]     = sys_yield,
    [SYS_MAP_FILE]  = sys_map_file,
    [SYS_BATCH]     = sys_batch,
    [SYS_CREATE]    = sys_create,
    [SYS_FWRITE]    = sys_fwrite,
    [SYS_UNLINK]    = sys_unlink,
    [SYS_WHOAMI]    = sys_whoami,
    [SYS_DROPCAP]   = sys_dropcap,
    [SYS_UDP_SEND]  = sys_udp_send,
    [SYS_UDP_RECV]  = sys_udp_recv,
    [SYS_PING]      = sys_ping,
    [SYS_RING_SETUP] = sys_ring_setup,
    [SYS_RING_ENTER] = sys_ring_enter,
    [SYS_TCP_CONNECT] = sys_tcp_connect,
    [SYS_TCP_LISTEN] = sys_tcp_listen,
    [SYS_TCP_ACCEPT] = sys_tcp_accept,
    [SYS_TCP_SEND]  = sys_tcp_send,
    [SYS_TCP_RECV]  = sys_tcp_recv,
    [SYS_TCP_CLOSE] = sys_tcp_close,
    [SYS_MEM_MAP]   = sys_mem_map,
    [SYS_THREAD_CREATE] = sys_thread_create,
    [SYS_THREAD_EXIT] = sys_thread_exit,
    [SYS_FUTEX_WAIT] = sys_futex_wait,
    [SYS_FUTEX_WAKE] = sys_futex_wake,
    [SYS_NCPU]      = sys_ncpu,
    [SYS_SET_FS]    = sys_set_fs,
    [SYS_VM_MAP]    = sys_vm_map,
    [SYS_VM_UNMAP]  = sys_vm_unmap,
    [SYS_VM_PROTECT] = sys_vm_protect,
    [SYS_SEEK]      = sys_seek,
    [SYS_CLOCK]     = sys_clock,
    [SYS_FSTAT]     = sys_fstat,
    [SYS_CONSOLE_WRITE] = sys_console_write,
    [SYS_MKDIR]     = sys_mkdir,
    [SYS_RMDIR]     = sys_rmdir,
    [SYS_RENAME]    = sys_rename,
    [SYS_STAT]      = sys_stat,
    [SYS_READDIR]   = sys_readdir,
    [SYS_CHDIR]     = sys_chdir,
    [SYS_GETCWD]    = sys_getcwd,
    [SYS_FSYNC]     = px_sys_fsync,
};

// One byte per call: the abilities it needs (Rabbit Gate, the low bits)
// and SC_LOCK for calls that touch the process's file table or page
// tables. Those run under the process's mm_lock, so two threads of one
// process never edit them at once; none of them sleeps. A call with a zero
// byte (most of them) goes straight to its handler after one test.
#define SC_LOCK 0x80
static const uint8_t syscall_flags[SYS_COUNT] = {
    [SYS_OPEN]     = CAP_FS_READ | SC_LOCK,
    [SYS_READ]     = SC_LOCK,
    [SYS_CLOSE]    = SC_LOCK,
    [SYS_MAP_FILE] = SC_LOCK,
    [SYS_CREATE]   = CAP_FS_WRITE | SC_LOCK,
    [SYS_FWRITE]   = SC_LOCK,
    [SYS_MEM_MAP]  = SC_LOCK,
    [SYS_VM_MAP]   = SC_LOCK,
    [SYS_VM_UNMAP] = SC_LOCK,
    [SYS_VM_PROTECT] = SC_LOCK,
    [SYS_SEEK]     = SC_LOCK,
    [SYS_FSTAT]    = SC_LOCK,
    [SYS_UNLINK]   = CAP_FS_WRITE,
    [SYS_MKDIR]    = CAP_FS_WRITE,
    [SYS_RMDIR]    = CAP_FS_WRITE,
    [SYS_RENAME]   = CAP_FS_WRITE,
    [SYS_STAT]     = CAP_FS_READ,
    [SYS_READDIR]  = CAP_FS_READ | SC_LOCK,
    [SYS_CHDIR]    = CAP_FS_READ,
    [SYS_UDP_SEND] = CAP_NET,
    [SYS_UDP_RECV] = CAP_NET,
    [SYS_PING]     = CAP_NET,
    [SYS_TCP_CONNECT] = CAP_NET,
    [SYS_TCP_LISTEN] = CAP_NET,
    [SYS_TCP_ACCEPT] = CAP_NET,
    // Sending, receiving and closing need no CAP_NET (stage 47): only the
    // socket's owner can use it, and a worker may be handed a connection
    // (SYS_H_TCPTAKE) without being able to make its own
};
uint64_t syscall_denied;   // refusals, all programs, for `locks`

// Stage 49 (Dev Hop): the process's own abilities don't cover the call.
// Handles it holds may lend the rest (handle.c, px_gate_more, which also
// counts a refusal); then the call runs as usual. Out of line and cold: a
// call its abilities allow never comes here.
PX_SIDE static void gate_slow(uint64_t nr, struct regs* t, process_t* g, uint32_t f) {
    if (!px_gate_more(g, f & CAP_ALL)) { t->rax = (uint64_t)-PX_EPERM; return; }
    if (f & SC_LOCK) {
        uvm_lock(g);
        syscall_table[nr](t);
        uvm_unlock(g);
    } else {
        syscall_table[nr](t);
    }
}

// Gate, then run (under the process lock for file and memory calls)
static inline void run_call(uint64_t nr, struct regs* t) {
    uint32_t f = syscall_flags[nr];
    if (__builtin_expect(f == 0, 1)) { syscall_table[nr](t); return; }
    process_t* g = proc_group(current_process);
    uint32_t need = f & CAP_ALL;
    if (need & ~g->caps) { gate_slow(nr, t, g, f); return; }   // stage 49: lent abilities
    if (f & SC_LOCK) {
        uvm_lock(g);
        syscall_table[nr](t);
        uvm_unlock(g);
    } else {
        syscall_table[nr](t);
    }
}

// Batch Hop: run up to BATCH_MAX system calls for one trip into the kernel.
// Each entry goes through the same table and the same pointer checks as a
// call on its own; a batch inside a batch is refused. Returns how many
// entries ran. Aligned, like ring_drain, so its loop never straddles a 4 KB
// page: QEMU can't chain translated jumps across pages, which cost about
// 40 cycles a call. On real hardware it changes nothing.
__attribute__((aligned(512)))
static void sys_batch(struct regs* r) {
    uint64_t arr = r->rdi;
    uint64_t n = r->rsi;
    if (n > BATCH_MAX || !user_range_ok(arr, n * sizeof(sys_batch_t), 1)) {
        r->rax = (uint64_t)-1;
        return;
    }
    sys_batch_t* e = (sys_batch_t*)arr;
    struct regs t = *r;
    uint64_t i;
    for (i = 0; i < n; i++) {
        uint64_t nr = e[i].nr;
        t.rax = nr;
        t.rdi = e[i].a;
        t.rsi = e[i].b;
        t.rdx = e[i].c;
        if (nr < SYS_COUNT && nr != SYS_BATCH && syscall_table[nr]) {
            run_call(nr, &t);
        } else {
            t.rax = (uint64_t)-1;
        }
        e[i].ret = t.rax;
    }
    r->rax = i;
}

// Ring Hop: the program posts calls into a page of its own and the kernel
// runs them the next time it is in the kernel for that program anyway
// (yield, sleep) or on SYS_RING_ENTER. The page is checked once, at setup,
// and stays mapped for the life of the program (nothing unmaps user
// memory), so a drain needs no pointer check of its own. Entries go
// through the same table and gate as SYS_BATCH; batch and ring calls
// inside the ring are refused.
static void sys_ring_setup(struct regs* r) {
    uint64_t a = r->rdi;
    if (a == 0) { current_process->ring = 0; r->rax = 0; return; }
    if ((a & 0xFFF) || !user_range_ok(a, sizeof(sys_ring_t), 1)) {
        r->rax = (uint64_t)-PX_EINVAL;
        return;
    }
    sys_ring_t* ring = (sys_ring_t*)a;
    ring->tail = ring->head;      // start empty
    current_process->ring = a;
    r->rax = 0;
}

__attribute__((aligned(512)))
static uint64_t ring_drain(struct regs* r) {
    sys_ring_t* ring = (sys_ring_t*)current_process->ring;
    uint32_t tail = ring->tail;
    uint32_t head = __atomic_load_n(&ring->head, __ATOMIC_ACQUIRE);
    uint32_t todo = head - tail;
    if (todo > RING_SLOTS) {      // the program broke the ring: drop it all
        ring->tail = head;
        return 0;
    }
    struct regs t = *r;
    for (uint32_t i = 0; i < todo; i++, tail++) {
        sys_batch_t* e = &ring->slot[tail & (RING_SLOTS - 1)];
        uint64_t nr = e->nr;
        t.rax = nr;
        t.rdi = e->a;
        t.rsi = e->b;
        t.rdx = e->c;
        if (nr < SYS_COUNT && nr != SYS_BATCH && nr != SYS_RING_SETUP &&
            nr != SYS_RING_ENTER && syscall_table[nr]) {
            run_call(nr, &t);
        } else {
            t.rax = (uint64_t)-1;
        }
        e->ret = t.rax;
    }
    // The program is not running while its ring drains (it is in this
    // system call), so one store at the end is enough
    __atomic_store_n(&ring->tail, tail, __ATOMIC_RELEASE);
    return todo;
}

static void sys_ring_enter(struct regs* r) {
    r->rax = current_process->ring ? ring_drain(r) : (uint64_t)-PX_EINVAL;
}

void syscall_handler(struct regs* r) {
    uint64_t n = r->rax;
    if (n < SYS_COUNT && syscall_table[n]) {
        process_t* me = current_process;
        if (me) me->in_sys = 1;
        run_call(n, r);
        if (me) me->in_sys = 0;
    } else {
        sys_other(r);        // stage 42: Key Hop calls (sched/handle.c), else -1
    }
}

#define IA32_EFER   0xC0000080
#define IA32_STAR   0xC0000081
#define IA32_LSTAR  0xC0000082
#define IA32_FMASK  0xC0000084

extern void syscall_entry();

void syscall_init() {
    uint64_t efer = rdmsr(IA32_EFER);
    efer |= 1; // SCE
    wrmsr(IA32_EFER, efer);
    
    wrmsr(IA32_LSTAR, (uint64_t)syscall_entry);
    
    // User Base (0x13 -> SS=0x1B, CS=0x23), Kernel Base (0x08)
    uint64_t star = ((uint64_t)0x0013 << 48) | ((uint64_t)0x0008 << 32);
    wrmsr(IA32_STAR, star);
    
    wrmsr(IA32_FMASK, 0x40200); // Mask IF (interrupts off) and AC (program memory closed)
    write_serial("[Syscall] MSRs initialized.\n");
}

PX_PAD(user_range_ok_pad, 16)
PX_PAD(sys_thread_create_pad, 16)
PX_PAD(sys_open_pad, 80)        // stage 42: user_path out of line
PX_PAD(sys_create_pad, 48)
PX_PAD(sys_unlink_pad, 32)
PX_PAD(sys_mkdir_pad, 48)
PX_PAD(sys_rmdir_pad, 32)
PX_PAD(sys_rename_pad, 48)
PX_PAD(sys_stat_pad, 32)
PX_PAD(sys_chdir_pad, 16)
