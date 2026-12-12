#include <stdint.h>
#include <stddef.h>
#include "serial.h"
#include "console.h"
#include "kstring.h"
#include "mm.h"
#include "fat32.h"
#include "idt.h"
#include "sched.h"
#include "syscall.h"
#include "cpu.h"
#include "terminal.h"


// --- Syscall entry/exit ---
// Per CPU: swapgs makes GS point at this CPU's struct cpu, which holds the
// kernel stack of the program running here (gs:8) and a scratch slot for
// the user stack pointer (gs:16). Interrupts stay off (FMASK) until the
// handler turns them on itself.
__asm__(
    ".global syscall_entry\n\t"
    "syscall_entry:\n\t"
    "swapgs\n\t"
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
);

void syscall_handler(struct regs* r) {
    uint64_t syscall_num = r->rax;
    
    if (syscall_num == 1) { // sys_write(const char* str)
        // Copy at most 255 chars; the terminal is drawn by core 0, so the
        // text is queued for it instead of drawn from this core.
        const char* str = (const char*)r->rdi;
        char line[256];
        int n = 0;
        while (str && n < 255 && str[n]) { line[n] = str[n]; n++; }
        line[n] = 0;
        write_serial("[Syscall] sys_write: ");
        write_serial(line);
        write_serial("\n");
        terminal_post(line);
        r->rax = 0;
    }
    else if (syscall_num == 2) { // sys_exit
        write_serial("[Syscall] sys_exit: program exited cleanly.\n");
        sched_exit();
    }
    else if (syscall_num == 6) { // sys_sleep(uint64_t ms)
        uint64_t ms = r->rdi;
        if (ms > 600000) ms = 600000;
        sched_sleep((uint32_t)ms);
        r->rax = 0;
    }
    else if (syscall_num == 7) { // sys_getcpu: core this program runs on
        r->rax = (uint64_t)this_cpu()->index;
    }
    else if (syscall_num == 8) { // sys_uptime_ms
        r->rax = sched_now_ms();
    }
    else if (syscall_num == 9) { // sys_getpid
        r->rax = current_process ? (uint64_t)current_process->id : 0;
    }
    else if (syscall_num == 3) { // sys_open(const char* path)
        const char* path = (const char*)r->rdi;
        if (!path || !current_process) {
            r->rax = -1;
            return;
        }
        while (*path == '/' || *path == '\\') path++;
        
        char name[9] = {0};
        char ext[4] = {0};
        int idx = 0;
        while (*path && *path != '.' && idx < 8) {
            name[idx++] = *path++;
        }
        while (*path && *path != '.') path++;
        if (*path == '.') {
            path++;
            idx = 0;
            while (*path && idx < 3) {
                ext[idx++] = *path++;
            }
        }
        
        uint32_t cluster = 0;
        uint32_t size = 0;
        if (!fat32_find_file(name, ext, &cluster, &size)) {
            r->rax = -1;
            return;
        }
        
        // Find empty fd slot
        int fd = -1;
        for (int i = 0; i < MAX_FD; i++) {
            if (!current_process->fds[i].is_open) {
                fd = i;
                break;
            }
        }
        
        if (fd == -1) {
            r->rax = -1;
            return;
        }
        
        current_process->fds[fd].start_cluster = cluster;
        current_process->fds[fd].size = size;
        current_process->fds[fd].offset = 0;
        current_process->fds[fd].is_open = 1;
        
        r->rax = fd;
        write_serial("[Syscall] sys_open: opened fd ");
        write_serial_hex(fd);
        write_serial("\n");
    }
    else if (syscall_num == 4) { // sys_read(int fd, void* buf, size_t count)
        int fd = (int)r->rdi;
        void* buf = (void*)r->rsi;
        size_t count = (size_t)r->rdx;
        
        if (!current_process || fd < 0 || fd >= MAX_FD || !current_process->fds[fd].is_open || !buf) {
            r->rax = -1;
            return;
        }
        
        file_t* f = &current_process->fds[fd];
        if (f->offset >= f->size) {
            r->rax = 0;
            return;
        }
        
        uint32_t to_read = count;
        if (f->offset + to_read > f->size) {
            to_read = f->size - f->offset;
        }
        
        uint8_t* temp = (uint8_t*)kmalloc(f->size);
        if (!temp) {
            r->rax = -1;
            return;
        }
        
        uint32_t read_bytes = fat32_read_file(f->start_cluster, f->size, temp);
        if (read_bytes != f->size) {
            kfree(temp);
            r->rax = -1;
            return;
        }
        
        memcpy(buf, temp + f->offset, to_read);
        
        f->offset += to_read;
        kfree(temp);
        r->rax = to_read;
        
        write_serial("[Syscall] sys_read: read ");
        write_serial_hex(to_read);
        write_serial(" bytes from fd ");
        write_serial_hex(fd);
        write_serial("\n");
    }
    else if (syscall_num == 5) { // sys_close(int fd)
        int fd = (int)r->rdi;
        if (!current_process || fd < 0 || fd >= MAX_FD || !current_process->fds[fd].is_open) {
            r->rax = -1;
            return;
        }
        
        current_process->fds[fd].is_open = 0;
        r->rax = 0;
        write_serial("[Syscall] sys_close: closed fd ");
        write_serial_hex(fd);
        write_serial("\n");
    }
    else {
        write_serial("[Syscall] Unknown syscall triggered!\n");
        r->rax = -1;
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
    
    wrmsr(IA32_FMASK, 0x200); // Mask IF (disable interrupts)
    write_serial("[Syscall] MSRs initialized.\n");
}
