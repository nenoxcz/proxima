#include <stdint.h>
#include <stddef.h>
#include "serial.h"
#include "kstring.h"
#include "mm.h"
#include "fat32.h"
#include "idt.h"
#include "sched.h"

// --- ELF64 Structures ---
#define EI_NIDENT 16
#define PT_LOAD 1

typedef struct {
    uint8_t  e_ident[EI_NIDENT];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint64_t e_entry;
    uint64_t e_phoff;
    uint64_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} Elf64_Ehdr;

typedef struct {
    uint32_t p_type;
    uint32_t p_flags;
    uint64_t p_offset;
    uint64_t p_vaddr;
    uint64_t p_paddr;
    uint64_t p_filesz;
    uint64_t p_memsz;
    uint64_t p_align;
} Elf64_Phdr;


process_t* spawn_elf_process(const char* name, const char* ext) {
    uint32_t cluster = 0;
    uint32_t size = 0;
    
    // Find ELF file on FAT32
    if (!fat32_find_file(name, ext, &cluster, &size)) {
        write_serial("[ELF] Failed to find ELF file\n");
        return NULL;
    }
    
    // Allocate buffer for ELF contents
    uint8_t* elf_buf = (uint8_t*)kmalloc(size);
    if (!elf_buf) {
        write_serial("[ELF] Failed to allocate buffer for ELF file\n");
        return NULL;
    }
    
    // Read file from disk
    uint32_t bytes_read = fat32_read_file(cluster, size, elf_buf);
    if (bytes_read != size) {
        write_serial("[ELF] Failed to read ELF file completely\n");
        kfree(elf_buf);
        return NULL;
    }
    
    // Validate ELF Header
    Elf64_Ehdr* ehdr = (Elf64_Ehdr*)elf_buf;
    if (ehdr->e_ident[0] != 0x7F || ehdr->e_ident[1] != 'E' ||
        ehdr->e_ident[2] != 'L' || ehdr->e_ident[3] != 'F') {
        write_serial("[ELF] Invalid ELF Magic\n");
        kfree(elf_buf);
        return NULL;
    }
    if (ehdr->e_ident[4] != 2) { // ELFCLASS64
        write_serial("[ELF] Not 64-bit ELF\n");
        kfree(elf_buf);
        return NULL;
    }
    if (ehdr->e_machine != 62) { // EM_X86_64
        write_serial("[ELF] Not x86_64 ELF\n");
        kfree(elf_buf);
        return NULL;
    }
    
    // Create new process PML4 page tables
    uint64_t pml4_phys = create_process_pml4();
    if (!pml4_phys) {
        write_serial("[ELF] Failed to create process PML4\n");
        kfree(elf_buf);
        return NULL;
    }
    uint64_t* pml4 = (uint64_t*)(pml4_phys + HHDM_OFFSET);
    
    // Loop program headers to map PT_LOAD segments
    Elf64_Phdr* phdr = (Elf64_Phdr*)(elf_buf + ehdr->e_phoff);
    for (int i = 0; i < ehdr->e_phnum; i++) {
        if (phdr[i].p_type == PT_LOAD) {
            uint64_t p_vaddr = phdr[i].p_vaddr;
            uint64_t p_offset = phdr[i].p_offset;
            uint64_t p_filesz = phdr[i].p_filesz;
            uint64_t p_memsz = phdr[i].p_memsz;
            
            uint64_t start_vaddr = p_vaddr & ~0xFFFULL;
            uint64_t end_vaddr = (p_vaddr + p_memsz + 4095) & ~0xFFFULL;
            
            for (uint64_t v = start_vaddr; v < end_vaddr; v += 4096) {
                void* phys = pmm_alloc_page();
                vmm_map_page(pml4, v, (uint64_t)phys, PTE_PRESENT | PTE_WRITE | PTE_USER);
                
                // Zero the page
                uint8_t* dest_page = (uint8_t*)((uint64_t)phys + HHDM_OFFSET);
                memset(dest_page, 0, 4096);
                
                // Copy segment file data into this page
                uint64_t file_start = p_vaddr;
                uint64_t file_end = p_vaddr + p_filesz;
                
                uint64_t overlap_start = (v > file_start) ? v : file_start;
                uint64_t overlap_end = ((v + 4096) < file_end) ? (v + 4096) : file_end;
                
                if (overlap_start < overlap_end) {
                    uint64_t dest_offset = overlap_start - v;
                    uint64_t src_offset = p_offset + (overlap_start - file_start);
                    uint64_t copy_size = overlap_end - overlap_start;
                    
                    uint8_t* src = (uint8_t*)elf_buf + src_offset;
                    uint8_t* dest = dest_page + dest_offset;
                    memcpy(dest, src, copy_size);
                }
            }
        }
    }
    
    // Allocate stack page at 0x700000
    uint64_t user_stack_virt = 0x700000;
    void* stack_phys = pmm_alloc_page();
    vmm_map_page(pml4, user_stack_virt, (uint64_t)stack_phys, PTE_PRESENT | PTE_WRITE | PTE_USER);
    // Clear stack page
    uint8_t* stack_page = (uint8_t*)((uint64_t)stack_phys + HHDM_OFFSET);
    memset(stack_page, 0, 4096);
    
    // Create process control block (PCB)
    process_t* proc = (process_t*)kmalloc(sizeof(process_t));
    if (!proc) {
        kfree(elf_buf);
        return NULL;
    }
    char pname[13];
    int pn = 0;
    for (int i = 0; name[i] && pn < 8; i++) pname[pn++] = name[i];
    pname[pn] = 0;
    sched_init_process(proc, pname);
    proc->cr3 = pml4_phys;
    
    // Allocate kernel stack
    proc->kernel_stack = kmalloc(KERNEL_STACK_SIZE);
    if (!proc->kernel_stack) {
        kfree(proc);
        kfree(elf_buf);
        return NULL;
    }
    uint8_t* kstack_top = (uint8_t*)proc->kernel_stack + KERNEL_STACK_SIZE;
    struct regs* r = (struct regs*)(kstack_top - sizeof(struct regs));
    
    memset(r, 0, sizeof(struct regs));
    
    r->ss = 0x1B;                              // User Data Selector
    r->rsp = user_stack_virt + 4088;           // User stack top
    r->rflags = 0x202;                         // IF = 1
    r->cs = 0x23;                              // User Code Selector
    r->rip = ehdr->e_entry;                    // Entry point from ELF Header
    
    proc->rsp = (uint64_t)r;
    
    kfree(elf_buf);
    write_serial("[ELF] Successfully loaded ");
    write_serial(name);
    write_serial(".");
    write_serial(ext);
    write_serial(" at entry point ");
    write_serial_hex(ehdr->e_entry);
    write_serial("\n");
    
    return proc;
}

