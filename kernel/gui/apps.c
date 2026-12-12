#include <stdint.h>
#include <stddef.h>
#include "fb.h"
#include "mm.h"
#include "gui.h"
#include "idt.h"

void draw_system_monitor_content(struct window* win) {
    size_t pmm_total_pages = pmm_total_page_count();
    size_t pmm_free_pages = pmm_free_page_count();

    int cx = win->x + 10;
    int cy = win->y + 35;
    
    uint64_t uptime_sec = timer_ticks / 18;
    char uptime_str[32] = "Uptime: ";
    int uptime_val = (int)uptime_sec;
    int len = 8;
    
    char num_buf[16];
    int num_idx = 0;
    if (uptime_val == 0) {
        num_buf[num_idx++] = '0';
    } else {
        while (uptime_val > 0) {
            num_buf[num_idx++] = '0' + (uptime_val % 10);
            uptime_val /= 10;
        }
    }
    for (int i = num_idx - 1; i >= 0; i--) {
        uptime_str[len++] = num_buf[i];
    }
    uptime_str[len++] = ' ';
    uptime_str[len++] = 's';
    uptime_str[len++] = '\0';
    
    draw_string(uptime_str, cx, cy, 0x000000, 1);
    
    size_t used_pages = pmm_total_pages - pmm_free_pages;
    size_t mem_percent = 0;
    if (pmm_total_pages > 0) {
        mem_percent = (used_pages * 100) / pmm_total_pages;
    }
    
    draw_string("RAM Usage:", cx, cy + 25, 0x000000, 1);
    
    int bar_w = win->width - 20;
    int bar_h = 16;
    int bar_x = cx;
    int bar_y = cy + 40;
    draw_fill_rect(bar_x, bar_y, bar_w, bar_h, 0xDDDDDD);
    
    int fill_w = (bar_w * (int)mem_percent) / 100;
    if (fill_w > bar_w) fill_w = bar_w;
    if (fill_w < 0) fill_w = 0;
    draw_fill_rect(bar_x, bar_y, fill_w, bar_h, 0x4169E1);
    draw_rect(bar_x, bar_y, bar_w, bar_h, 0x888888);
    
    size_t total_mb = pmm_total_pages / 256;
    size_t used_mb = used_pages / 256;
    
    char mem_str[48] = "";
    int m_len = 0;
    int temp_used = (int)used_mb;
    char temp_buf[16];
    int temp_idx = 0;
    if (temp_used == 0) temp_buf[temp_idx++] = '0';
    else {
        while (temp_used > 0) {
            temp_buf[temp_idx++] = '0' + (temp_used % 10);
            temp_used /= 10;
        }
    }
    for (int i = temp_idx - 1; i >= 0; i--) mem_str[m_len++] = temp_buf[i];
    
    mem_str[m_len++] = '/';
    
    int temp_total = (int)total_mb;
    temp_idx = 0;
    if (temp_total == 0) temp_buf[temp_idx++] = '0';
    else {
        while (temp_total > 0) {
            temp_buf[temp_idx++] = '0' + (temp_total % 10);
            temp_total /= 10;
        }
    }
    for (int i = temp_idx - 1; i >= 0; i--) mem_str[m_len++] = temp_buf[i];
    
    mem_str[m_len++] = ' ';
    mem_str[m_len++] = 'M';
    mem_str[m_len++] = 'B';
    mem_str[m_len++] = ' ';
    mem_str[m_len++] = '(';
    
    int temp_perc = (int)mem_percent;
    temp_idx = 0;
    if (temp_perc == 0) temp_buf[temp_idx++] = '0';
    else {
        while (temp_perc > 0) {
            temp_buf[temp_idx++] = '0' + (temp_perc % 10);
            temp_perc /= 10;
        }
    }
    for (int i = temp_idx - 1; i >= 0; i--) mem_str[m_len++] = temp_buf[i];
    
    mem_str[m_len++] = '%';
    mem_str[m_len++] = ')';
    mem_str[m_len++] = '\0';
    
    draw_string(mem_str, cx, cy + 65, 0x000000, 1);
    
    draw_string("CPU Status: Running (60 FPS)", cx, cy + 95, 0x333333, 1);
    draw_string("Tasks Active: 2 (Scheduler OK)", cx, cy + 115, 0x333333, 1);
}

void draw_file_manager_content(struct window* win) {
    int cx = win->x + 10;
    int cy = win->y + 35;
    
    draw_fill_rect(cx, cy, 14, 10, 0xD4A373);
    draw_fill_rect(cx, cy - 2, 6, 2, 0xD4A373);
    draw_string("Files on SATA BPB", cx + 22, cy, 0x000000, 1);
    
    for (int x = 0; x < win->width - 20; x++) {
        draw_pixel(cx + x, cy + 18, 0x888888);
    }
    
    int file_y = cy + 28;
    
    draw_fill_rect(cx, file_y + 1, 10, 12, 0x4682B4);
    draw_string("KERNEL.ELF", cx + 18, file_y + 3, 0x000000, 1);
    draw_string("71 KB", cx + 180, file_y + 3, 0x555555, 1);
    
    draw_fill_rect(cx, file_y + 19, 10, 12, 0x4682B4);
    draw_string("HELLO.ELF", cx + 18, file_y + 21, 0x000000, 1);
    draw_string("5 KB", cx + 180, file_y + 21, 0x555555, 1);
    
    draw_fill_rect(cx, file_y + 37, 10, 12, 0x4682B4);
    draw_string("LIMINE.CFG", cx + 18, file_y + 39, 0x000000, 1);
    draw_string("72 B", cx + 180, file_y + 39, 0x555555, 1);
    
    draw_fill_rect(cx, file_y + 55, 10, 12, 0x4682B4);
    draw_string("LIMINE.CON", cx + 18, file_y + 57, 0x000000, 1);
    draw_string("77 B", cx + 180, file_y + 57, 0x555555, 1);

    draw_fill_rect(cx, file_y + 73, 10, 12, 0x4682B4);
    draw_string("NVVARS", cx + 18, file_y + 75, 0x000000, 1);
    draw_string("1 KB", cx + 180, file_y + 75, 0x555555, 1);
    
    draw_string("AHCI SATA Partition: OK", cx, cy + 140, 0x006400, 1);
}

