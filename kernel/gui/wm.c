#include <stdint.h>
#include <stddef.h>
#include "limine.h"
#include "serial.h"
#include "kstring.h"
#include "mm.h"
#include "fb.h"
#include "gui.h"
#include "terminal.h"
#include "px_cold.h"
#include "desk.h"


#include "console.h"

static uint32_t* bg_cache;
uint32_t* fb_shadow;
static int shadow_valid;

static void fill_background(uint32_t* dst) {
    for(uint32_t y=0;y<fb_h;y++)
        for(uint32_t x=0;x<fb_w;x++)dst[(size_t)y*fb_stride+x]=((y&15)==1&&(x&15)==8)?C_DOT:C_BG;
}

// Send rows [y0, y1) x [x0, x1) of the back buffer to the screen, only the
// part of each row that differs from what the screen shows
static void present_rect(uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
    uint32_t* screen = (uint32_t*)fb->address;
    for (uint32_t y = y0; y < y1; y++) {
        size_t off = (size_t)y * fb_stride;
        const uint32_t* a = backbuffer + off;
        const uint32_t* b = fb_shadow + off;
        uint32_t s = x0;
        if ((s & 1) && s < x1 && a[s] == b[s]) s++;
        if (!(s & 1))   // rows start 8-byte aligned (pitch is a multiple of 8)
            while (s + 2 <= x1 && *(const uint64_t*)(a + s) == *(const uint64_t*)(b + s)) s += 2;
        while (s < x1 && a[s] == b[s]) s++;
        if (s == x1) continue;
        uint32_t e = x1;
        while (e > s && a[e - 1] == b[e - 1]) e--;
        memcpy(screen + off + s, a + s, (size_t)(e - s) * 4);
        memcpy(fb_shadow + off + s, a + s, (size_t)(e - s) * 4);
    }
}

// Map fresh pages at virt for size bytes; NULL when out of memory
static uint32_t* map_buffer(uint64_t virt, size_t size) {
    size_t num_pages = (size + 4095) / 4096;
    for (size_t i = 0; i < num_pages; i++) {
        void* phys = pmm_alloc_page();
        if (!phys) return NULL;
        vmm_map_page(kernel_pml4, virt + i * 4096, (uint64_t)phys, PTE_PRESENT | PTE_WRITE);
    }
    return (uint32_t*)virt;
}

void init_backbuffer() {
    write_serial("[GUI] init_backbuffer start. kernel_pml4="); write_serial_hex((uint64_t)kernel_pml4); write_serial("\n");
    if (!fb) {
        write_serial("[GUI] fb is NULL!\n");
        return;
    }
    write_serial("[GUI] fb width="); write_serial_hex(fb->width); write_serial("\n");
    write_serial("[GUI] fb height="); write_serial_hex(fb->height); write_serial("\n");
    write_serial("[GUI] fb pitch="); write_serial_hex(fb->pitch); write_serial("\n");
    write_serial("[GUI] fb bpp="); write_serial_hex(fb->bpp); write_serial("\n");
    
    size_t size = fb->pitch * fb->height;
    size_t num_pages = (size + 4095) / 4096;
    write_serial("[GUI] size="); write_serial_hex(size); write_serial(" pages="); write_serial_hex(num_pages); write_serial("\n");
    
    uint64_t virt_start = 0xffff900010000000ULL;
    
    write_serial("[GUI] mapping pages...\n");
    for (size_t i = 0; i < num_pages; i++) {
        void* phys = pmm_alloc_page();
        if (i == 0 || i == num_pages - 1) {
            write_serial(" i="); write_serial_hex(i);
            write_serial(" phys="); write_serial_hex((uint64_t)phys);
            write_serial("\n");
        }
        vmm_map_page(kernel_pml4, virt_start + i * 4096, (uint64_t)phys, PTE_PRESENT | PTE_WRITE);
    }
    
    write_serial("[GUI] pages mapped. reloading CR3...\n");
    // Flush TLB (reload CR3) to activate new page tables
    __asm__ volatile("mov %%cr3, %%rax; mov %%rax, %%cr3" : : : "rax", "memory");
    write_serial("[GUI] CR3 reloaded. filling backbuffer...\n");
    
    backbuffer = (uint32_t*)virt_start;
    fb_cache_dims();
    
    // Background cache and screen shadow after the back buffer, 2 MB aligned,
    // below the LAPIC window at virt_start + 256 MB
    uint64_t slot = (size + 0x1FFFFF) & ~0x1FFFFFULL;
    if (3 * slot <= 0x10000000ULL) {
        bg_cache = map_buffer(virt_start + slot, size);
        if (bg_cache) fb_shadow = map_buffer(virt_start + 2 * slot, size);
        __asm__ volatile("mov %%cr3, %%rax; mov %%rax, %%cr3" : : : "rax", "memory");
        if (bg_cache) fill_background(bg_cache);
    }
    

    write_serial("[GUI] Native kernel console ready\n");
    graphics_compose();
}

static int pointer_batch;
static void reset_rows(int first,int last) {
    if(bg_cache) {
        size_t start=(size_t)first*fb_stride;
        memcpy(backbuffer+start,bg_cache+start,(size_t)(last-first)*fb_stride*4);
    }else {
        draw_fill_rect(0,first,fb_w,last-first,C_BG);
        for(int y=(first+14)/16*16+1;y<last;y+=16)
            for(int x=8;x<(int)fb_w;x+=16)draw_pixel(x,y,C_DOT);
    }
}
static void paint_floor(layout_t a) {
    panel_files(a,0);
    ck_draw(a.kx,a.base,a.kw,a.kh,mouse_x,mouse_y,con.down);
}
static void push_rows(int first,int last) {
    if(shadow_valid) {present_rect(0,first,fb_w,last);return;}
    blit_rect(0,first,fb_w,last-first);
    shadow_valid=fb_shadow!=NULL;
}

// Approx. one sample/second. Other frames update only the terminal and
// affected controls. Ownership changes invalidate the framebuffer shadow.
PX_SIDE5 void graphics_compose(void) {
    if(!fb||!backbuffer||pointer_batch)return;
    if(desk_compose_check()){shadow_valid=0;con.refresh=1;return;}
    layout_t a=layout();
    int masked=users_locked()||users_prompting();
    int full=!shadow_valid||con.tick!=timer_ticks/18||con.refresh||!con.samples||masked!=con.masked;
    con.masked=masked;
    fb_clip_none();
    if(full){
        reset_rows(0,fb_h);
        sample();
        if(!a.compact){
            get_directory();
            panel_system(a);panel_net(a);
            paint_floor(a);
        }
    }else restore_cursor(mouse_x,mouse_y);
    panel_shell(a);
    backup_cursor(mouse_x,mouse_y);
    draw_cursor(mouse_x,mouse_y);
    if(full)push_rows(0,fb_h);
    else present_rect(a.l,0,a.r,a.end);
}

void wm_handle_mouse(int dx,int dy,int left) {
    if(!fb||!backbuffer||desk_on())return;
    int ox=mouse_x,oy=mouse_y;
    mouse_x=cmin(fb_w-1,cmax(0,ox+dx));
    mouse_y=cmin(fb_h-1,cmax(0,oy-dy));
    layout_t a=layout();
    int edge=left&&!con.down,changed=left!=con.down;
    con.down=left;
    if(edge){
        pointer_batch=1;
        if(mouse_y>=a.top&&mouse_y<a.top+26&&mouse_x>=a.l&&mouse_x<a.r)
            con.tab=(mouse_x-a.l)*5/(a.r-a.l);
        if(!a.compact&&mouse_y>=a.base){
            if(mouse_x>=a.kx)ck_click(a.kx,a.base,a.kw,a.kh,mouse_x,mouse_y);
            else panel_files(a,1);
        }
        pointer_batch=0;
    }
    if(changed||!shadow_valid){
        shadow_valid=0;
        graphics_compose();
        return;
    }
    restore_cursor(ox,oy);
    int floor=!a.compact&&(oy>=a.base||mouse_y>=a.base);
    if(floor) {
        // Only replace the lower strip when a file or key hover changes.
        const ck_key_t *p=ck_layout(a.kx,a.base,a.kw,a.kh,ox,oy,0,0);
        const ck_key_t *q=ck_layout(a.kx,a.base,a.kw,a.kh,mouse_x,mouse_y,0,0);
        floor=p!=q || ox<a.kx || mouse_x<a.kx;
        if(floor){reset_rows(a.base,fb_h);paint_floor(a);}
    }
    backup_cursor(mouse_x,mouse_y);
    draw_cursor(mouse_x,mouse_y);
    if(floor)push_rows(a.base,fb_h);
    blit_rect(ox,oy,16,16);
    blit_rect(mouse_x,mouse_y,16,16);
}
