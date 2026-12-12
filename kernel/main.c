#include <stdint.h>
#include <stddef.h>
#include "limine.h"
#include "io.h"
#include "serial.h"
#include "console.h"
#include "fb.h"
#include "mm.h"
#include "gdt.h"
#include "idt.h"
#include "pci.h"
#include "ahci.h"
#include "fat32.h"
#include "mouse.h"
#include "keyboard.h"
#include "terminal.h"
#include "smp.h"
#include "gui.h"
#include "sched.h"
#include "syscall.h"

// Ensure Limine knows we support its base revision (version 3)
__attribute__((used, section(".limine_reqs")))
static volatile LIMINE_BASE_REVISION(3);

// Request the Framebuffer from Limine
__attribute__((used, section(".limine_reqs")))
static volatile struct limine_framebuffer_request framebuffer_request = {
    .id = LIMINE_FRAMEBUFFER_REQUEST,
    .revision = 0
};

// Request the Memory Map from Limine
__attribute__((used, section(".limine_reqs")))
static volatile struct limine_memmap_request memmap_request = {
    .id = LIMINE_MEMMAP_REQUEST,
    .revision = 0
};

// Request the ACPI RSDP (used to find the other CPUs)
__attribute__((used, section(".limine_reqs")))
static volatile struct limine_rsdp_request rsdp_request = {
    .id = LIMINE_RSDP_REQUEST,
    .revision = 0
};

static void halt(void);

// Physical address of the RSDP, whichever way the loader reported it
static uint64_t rsdp_phys_address(void) {
    if (rsdp_request.response == NULL) return 0;
    uint64_t addr = (uint64_t)rsdp_request.response->address;
    if (addr >= BOOTLOADER_OFFSET) return addr - BOOTLOADER_OFFSET;
    if (addr >= HHDM_OFFSET) return addr - HHDM_OFFSET;
    return addr;
}

void setup_and_enter_user() {
    printk("[Kernel] Spawning processes from HELLO.ELF on disk...\n");
    write_serial("[Kernel] Spawning Task A from HELLO.ELF\n");
    process_t* proc_a = spawn_elf_process("HELLO", "ELF");
    if (!proc_a) {
        printk("[Kernel ERROR] Failed to spawn Task A from HELLO.ELF!\n");
        halt();
    }
    
    write_serial("[Kernel] Spawning Task B from HELLO.ELF\n");
    process_t* proc_b = spawn_elf_process("HELLO", "ELF");
    if (!proc_b) {
        printk("[Kernel ERROR] Failed to spawn Task B from HELLO.ELF!\n");
        halt();
    }
    
    // Add B to scheduler queue
    add_to_queue(proc_b);
    
    proc_a->state = TASK_RUNNING;
    current_process = proc_a;
    
    uint64_t rsp0 = (uint64_t)proc_a->kernel_stack + KERNEL_STACK_SIZE;
    tss_set_rsp0(rsp0);
    kernel_syscall_stack_top = rsp0;
    
    printk("[Kernel] Starting isolated multitask scheduler. Swapping CR3 to Task A...\n");
    
    // Switch CPU to Task A's page table root
    __asm__ volatile("mov %0, %%cr3" : : "r"(proc_a->cr3));
    
    uintptr_t entry_point = 0x400000;
    uintptr_t user_stack = 0x700000 + 4088;
    
    enter_user_mode(entry_point, user_stack);
}

// --- Halt Helper ---
static void halt(void) {
    __asm__ volatile ("cli");
    for (;;) {
        __asm__ volatile ("hlt");
    }
}

// --- Kernel Entry Point ---
void kmain(void) {
    init_serial();
    write_serial("\r\n[PROXIMA OS] COM1 Serial Port initialized.\r\n");

    if (LIMINE_BASE_REVISION_SUPPORTED == 0) {
        write_serial("[PROXIMA OS] [ERROR] Base revision mismatch!\r\n");
        halt();
    }

    if (framebuffer_request.response == NULL || framebuffer_request.response->framebuffer_count < 1) {
        write_serial("[PROXIMA OS] [ERROR] Framebuffer request failed!\r\n");
        halt();
    }
    fb = framebuffer_request.response->framebuffers[0];
    
    if (memmap_request.response == NULL) {
        write_serial("[PROXIMA OS] [ERROR] Memory map request failed!\r\n");
        halt();
    }

    // Initialize scrolling debug console terminal
    term_clear();
    printk("PROXIMA OS V2 -- Kernel Initializing...\n");
    printk("--------------------------------------------------\n");

    // Initialize Memory Managers
    printk("[Kernel] Initializing physical memory bitmap...\n");
    pmm_init(memmap_request.response);
    
    printk("[Kernel] Mapping first 4GB to HHDM offset...\n");
    vmm_init();
    
    printk("[Kernel] Initializing kernel heap allocator...\n");
    kheap_init();
    
    // Diagnostic heap tests
    write_serial("[Heap Test] Performing dynamic allocation checks...\n");
    void* ptr_a = kmalloc(128);
    void* ptr_b = kmalloc(256);
    void* ptr_c = kmalloc(512);
    write_serial(" - Allocated: A="); write_serial_hex((uint64_t)ptr_a);
    write_serial(", B="); write_serial_hex((uint64_t)ptr_b);
    write_serial(", C="); write_serial_hex((uint64_t)ptr_c);
    write_serial("\n");
    
    kfree(ptr_b);
    write_serial(" - Freed B. Re-allocating D (128 bytes, should fit in B's space)\n");
    void* ptr_d = kmalloc(128);
    write_serial(" - Allocated: D="); write_serial_hex((uint64_t)ptr_d); write_serial("\n");
    
    kfree(ptr_a);
    kfree(ptr_d); // Coalesce A and B/D
    kfree(ptr_c); // Coalesce C
    
    write_serial(" - All blocks freed. Allocating large block (1024 bytes) to test coalescing...\n");
    void* ptr_e = kmalloc(1024);
    write_serial(" - Allocated: E="); write_serial_hex((uint64_t)ptr_e); write_serial("\n");
    kfree(ptr_e);
    write_serial("[Heap Test] Dynamic allocation checks complete.\n");
    
    // Initialize GDT and IDT
    printk("[Kernel] Setting up GDT and IDT descriptors...\n");
    gdt_init();
    idt_init();
    
    // Initialize Syscall Interface
    printk("[Kernel] Configuring system call interfaces...\n");
    syscall_init();

    // Wake the other CPU cores (interrupts are still off here)
    printk("[Kernel] Starting other CPU cores...\n");
    smp_set_memmap(memmap_request.response);
    smp_init(rsdp_phys_address());
    printk("[Kernel] CPUs online: %u of %u\n", (unsigned int)cpus_online, (unsigned int)cpu_count);

    // Initialize GUI Backbuffer (Double Buffering)
    terminal_init();
    init_backbuffer();

    // Initialize AHCI SATA controller
    printk("[Kernel] Initializing AHCI SATA controller...\n");
    ahci_init();

    // Test read sector 0 (MBR)
    if (ahci_found) {
        void* test_phys = pmm_alloc_page();
        if (test_phys) {
            uint16_t* test_buf = (uint16_t*)((uint64_t)test_phys + HHDM_OFFSET);
            printk("[Kernel] Testing AHCI read on LBA 0...\n");
            if (ahci_read(0, 1, test_buf)) {
                printk("[Kernel] AHCI LBA 0 OK. Sig=0x%x\n", (unsigned int)test_buf[255]);
            } else {
                printk("[Kernel] AHCI read LBA 0 failed!\n");
            }
            pmm_free_page(test_phys);
        }

        // Initialize FAT32 file system
        printk("[Kernel] Initializing FAT32 file system...\n");
        if (fat32_init()) {
            printk("[Kernel] FAT32 initialized. Listing root directory...\n");
            fat32_list_root();

            // Test: find KERNEL.ELF
            uint32_t k_cluster = 0, k_size = 0;
            if (fat32_find_file("KERNEL", "ELF", &k_cluster, &k_size)) {
                printk("[Kernel] KERNEL.ELF found: cluster=%x size=%x\n",
                       (unsigned int)k_cluster, (unsigned int)k_size);

                // Read first 16 bytes of KERNEL.ELF to verify ELF magic
                uint8_t* elf_buf = (uint8_t*)kmalloc(k_size);
                if (elf_buf) {
                    uint32_t bytes_read = fat32_read_file(k_cluster, k_size, elf_buf);
                    printk("[Kernel] Read %u bytes from KERNEL.ELF\n", bytes_read);
                    if (bytes_read >= 4 && elf_buf[0] == 0x7F &&
                        elf_buf[1] == 'E' && elf_buf[2] == 'L' && elf_buf[3] == 'F') {
                        printk("[Kernel] ELF magic verified!\n");
                        write_serial("[FS] ELF magic OK: 7F 45 4C 46\n");
                    } else {
                        printk("[Kernel] ELF magic mismatch!\n");
                    }
                    kfree(elf_buf);
                }
            } else {
                printk("[Kernel] KERNEL.ELF not found!\n");
            }
        } else {
            printk("[Kernel] FAT32 init failed!\n");
        }
    }

    // Initialize PS/2 Mouse auxiliary device
    mouse_init();
    keyboard_init();

    // Enable hardware interrupts
    printk("[Kernel] Activating CPU interrupts (sti)...\n");
    __asm__ volatile("sti");

    // Launch User Space task (Ring 3)
    setup_and_enter_user();

    halt();
}

