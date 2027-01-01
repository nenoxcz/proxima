#include "harden.h"
#include <stdint.h>
#include <stddef.h>
#include "limine.h"
#include "px_cold.h"
#include "io.h"
#include "serial.h"
#include "console.h"
#include "fb.h"
#include "mm.h"
#include "gdt.h"
#include "idt.h"
#include "pci.h"
#include "e1000.h"
#include "ac97.h"
#include "net.h"
#include "cpu.h"
#include "ahci.h"
#include "fat32.h"
#include "fcrypt.h"
#include "mouse.h"
#include "keyboard.h"
#include "terminal.h"
#include "smp.h"
#include "gui.h"
#include "sched.h"
#include "syscall.h"
#include "headless.h"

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

// Stage 50: where the kernel's pages are in physical memory. Only Limine
// answers this (our own loader puts the kernel at physical 1 MB and leaves
// it unanswered); kmain then knows Limine started it (boot_limine_setup)
__attribute__((used, section(".limine_reqs")))
static volatile struct limine_kernel_address_request kaddr_request = {
    .id = LIMINE_KERNEL_ADDRESS_REQUEST,
    .revision = 0
};

static void halt(void);

// Stage 50 (Fall Hop): started by Limine, the fallback loader, not ours.
// Limine maps physical memory only at the direct map (HHDM), not in the
// kernel's -2 GB window as our loader does, and puts the kernel wherever it
// likes: early memory setup goes through the direct map, and the kernel
// window maps the kernel's pages where Limine put them (arch/harden.c).
PX_COLD static void boot_limine_setup(void) {
    struct limine_kernel_address_response* k = kaddr_request.response;
    if (!k) return;
    kernel_phys_delta = k->physical_base - (k->virtual_base - BOOTLOADER_OFFSET);
    phys_mem_offset = HHDM_OFFSET;
    write_serial(PX_STR("[BOOT] started by Limine (the fallback loader): kernel at physical "));
    write_serial_hex(k->physical_base);
    write_serial(PX_STR("\n"));
}

// Physical address of the RSDP, whichever way the loader reported it
static uint64_t rsdp_phys_address(void) {
    if (rsdp_request.response == NULL) return 0;
    uint64_t addr = (uint64_t)rsdp_request.response->address;
    if (addr >= BOOTLOADER_OFFSET) return addr - BOOTLOADER_OFFSET;
    if (addr >= HHDM_OFFSET) return addr - HHDM_OFFSET;
    return addr;
}

// Stage 45: for the TPM driver, which looks for ACPI's TPM2 table
PX_COLD uint64_t kmain_rsdp_phys(void) {
    if (rsdp_request.response == NULL) return 0;
    uint64_t addr = (uint64_t)rsdp_request.response->address;
    if (addr >= BOOTLOADER_OFFSET) return addr - BOOTLOADER_OFFSET;
    if (addr >= HHDM_OFFSET) return addr - HHDM_OFFSET;
    return addr;
}

// Start the first programs. The scheduler runs them on the other cores
// (or on this one when it is alone) from the next timer tick.
static void start_first_programs(void) {
    printk("[Kernel] Spawning processes from HELLO.ELF on disk...\n");
    for (int i = 0; i < 2; i++) {
        process_t* proc = spawn_elf_process("/HELLO.ELF", NULL);
        if (!proc) {
            printk("[Kernel ERROR] Failed to spawn HELLO.ELF!\n");
            return;
        }
        sched_add(proc);
    }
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

    struct limine_framebuffer_response* fbr = framebuffer_request.response;
    if (fbr == NULL || fbr->framebuffer_count < 1 || fbr->framebuffers[0]->width == 0) {
        // No screen (or Limine's empty one, as under QEMU -vga none): carry
        // on headless, with the shell on the serial port
        headless_start();
    } else {
        fb = fbr->framebuffers[0];
    }
    
    if (memmap_request.response == NULL) {
        write_serial("[PROXIMA OS] [ERROR] Memory map request failed!\r\n");
        halt();
    }

    // Initialize scrolling debug console terminal
    term_clear();
    printk("PROXIMA OS V2 -- Kernel Initializing...\n");
    printk("--------------------------------------------------\n");

    // Initialize Memory Managers
    cpu_detect();          // the memory setup below uses 1 GB pages when it can
    fpu_cpu_init(1);       // AVX for programs, before the other cores copy CR4
    harden_cpu_early();    // NX and write protect on, before the kernel's page tables
    cpu_print_features();
    boot_limine_setup();
    printk("[Kernel] Initializing physical memory bitmap...\n");
    pmm_init(memmap_request.response);
    
    printk("[Kernel] Mapping all physical memory to the HHDM offset...\n");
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
    smp_early_init();   // GS -> this CPU's data; needed by the scheduler
    idt_init();
    
    // Initialize Syscall Interface
    printk("[Kernel] Configuring system call interfaces...\n");
    syscall_init();

    // NX on the kernel's other mappings, SMEP and SMAP on: before the other
    // cores copy CR4 and before the first program
    harden_seal();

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
            // Establish the free count before painting the volume meter.
            if (fb) {
                uint64_t avail, size;
                fat32_space(&avail, &size);
            }

            // Test: find KERNEL.ELF
            uint32_t k_cluster = 0, k_size = 0;
            if (fat32_find_file("/KERNEL.ELF", &k_cluster, &k_size)) {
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

    // Network card and the network stack (DHCP starts here, answers come
    // in on core 0's timer)
    if (e1000_init()) net_init();
    ahci_irq_enable();
    ac97_init();

    // Initialize PS/2 Mouse auxiliary device
    mouse_init();
    keyboard_init();
    // Behind a test: an unconditional call to a cold function marks the rest
    // of kmain cold, and LTO then stops inlining fat32_init and net_init here
    if (__builtin_expect(px_headless, 0)) headless_input_init();   // shell on serial

    // Keep the two HELLO scheduling demos for serial tests. A graphical
    // console starts with a usable prompt, without unsolicited program output.
    if (px_headless) start_first_programs();

    // Enable hardware interrupts
    printk("[Kernel] Activating CPU interrupts (sti)...\n");
    __asm__ volatile("sti");

    // Core 0's idle loop. Timer, keyboard and mouse interrupts do the rest.
    for (;;) {
        // Order Hop: held directory entries out once saves pause
        if (__builtin_expect(fat32_commit_due, 0) && fat32_idle_commit()) continue;
        // Map Hop: the open home's map once its changes pause
        if (__builtin_expect(fcrypt_map_due, 0)) fcrypt_map_idle();
        // Idle Hop: zero spare pages first, one at a time, then sleep
        if (pmm_prezero_one()) { __asm__ volatile("sti; nop"); continue; }
        __asm__ volatile("sti; hlt");
    }
}


// Filler after kmain (kernel/layout.order): Order Hop's idle-loop check made
// kmain shorter, and this keeps the memory and scheduler code after it where
// stage 38 had it
PX_PAD(kmain_pad, 4770)   // stage 50: kmain took 121 bytes more (Limine setup call, vmm_init inlined)
