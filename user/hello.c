// hello.c - A simple user-space ELF test program for Proxima OS V2
// This program tests sys_write, sys_open, sys_read, sys_close, and sys_exit.

void _start() {
    // 1. Say hello
    const char hello_msg[] = "=== [Ring 3 User Program] Hello World from ELF on Disk! ===\n";
    __asm__ volatile(
        "movq $1, %%rax\n\t"
        "movq %0, %%rdi\n\t"
        "syscall\n\t"
        :
        : "r"(hello_msg)
        : "rax", "rdi", "rcx", "r11", "memory"
    );
    
    // 2. Open limine.conf (sys_open = 3; a long name since stage 52)
    const char file_path[] = "limine.conf";
    long fd = -1;
    __asm__ volatile(
        "movq $3, %%rax\n\t"
        "movq %1, %%rdi\n\t"
        "syscall\n\t"
        "movq %%rax, %0\n\t"
        : "=r"(fd)
        : "r"(file_path)
        : "rax", "rdi", "rcx", "r11", "memory"
    );
    
    if (fd >= 0) {
        // 3. Read content from limine.conf (sys_read = 4)
        char read_buf[64];
        // Ensure null termination for print
        for (int i = 0; i < 64; i++) read_buf[i] = 0;
        
        long bytes_read = -1;
        __asm__ volatile(
            "movq $4, %%rax\n\t"
            "movq %1, %%rdi\n\t"
            "movq %2, %%rsi\n\t"
            "movq %3, %%rdx\n\t"
            "syscall\n\t"
            "movq %%rax, %0\n\t"
            : "=r"(bytes_read)
            : "r"(fd), "r"(read_buf), "r"(60L)
            : "rax", "rdi", "rsi", "rdx", "rcx", "r11", "memory"
        );
        
        if (bytes_read > 0) {
            // Print out the content read
            const char read_success_msg[] = "[Ring 3 User Program] Successfully read limine.conf: \n--- CONTENT ---\n";
            __asm__ volatile(
                "movq $1, %%rax\n\t"
                "movq %0, %%rdi\n\t"
                "syscall\n\t"
                :
                : "r"(read_success_msg)
                : "rax", "rdi", "rcx", "r11", "memory"
            );
            
            __asm__ volatile(
                "movq $1, %%rax\n\t"
                "movq %0, %%rdi\n\t"
                "syscall\n\t"
                :
                : "r"(read_buf)
                : "rax", "rdi", "rcx", "r11", "memory"
            );
            
            const char line_break[] = "\n----------------\n";
            __asm__ volatile(
                "movq $1, %%rax\n\t"
                "movq %0, %%rdi\n\t"
                "syscall\n\t"
                :
                : "r"(line_break)
                : "rax", "rdi", "rcx", "r11", "memory"
            );
        } else {
            const char err_read[] = "[Ring 3 User Program] Error reading file.\n";
            __asm__ volatile(
                "movq $1, %%rax\n\t"
                "movq %0, %%rdi\n\t"
                "syscall\n\t"
                :
                : "r"(err_read)
                : "rax", "rdi", "rcx", "r11", "memory"
            );
        }
        
        // 4. Close fd (sys_close = 5)
        __asm__ volatile(
            "movq $5, %%rax\n\t"
            "movq %0, %%rdi\n\t"
            "syscall\n\t"
            :
            : "r"(fd)
            : "rax", "rdi", "rcx", "r11", "memory"
        );
    } else {
        const char err_open[] = "[Ring 3 User Program] Error opening limine.conf.\n";
        __asm__ volatile(
            "movq $1, %%rax\n\t"
            "movq %0, %%rdi\n\t"
            "syscall\n\t"
            :
            : "r"(err_open)
            : "rax", "rdi", "rcx", "r11", "memory"
        );
    }
    
    // 5. Exit cleanly (sys_exit = 2)
    __asm__ volatile(
        "movq $2, %%rax\n\t"
        "syscall\n\t"
        :
        :
        : "rax", "rcx", "r11"
    );
    
    // Infinite loop fallback
    for (;;);
}
