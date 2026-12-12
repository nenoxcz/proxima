#include <stdint.h>
#include <stddef.h>
#include "fb.h"
#include "mm.h"
#include "gui.h"
#include "idt.h"
#include "sched.h"
#include "fat32.h"
#include "smp.h"

// Write v in decimal into out (no terminator), return the length
static int format_uint(char* out, uint64_t v) {
    char tmp[24];
    int i = 0, n = 0;
    if (v == 0) tmp[i++] = '0';
    while (v > 0) { tmp[i++] = '0' + (v % 10); v /= 10; }
    while (i > 0) out[n++] = tmp[--i];
    return n;
}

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
    
    char line[48];
    int n = 0;
    const char* prefix = "Timer ticks: ";
    while (*prefix) line[n++] = *prefix++;
    n += format_uint(line + n, timer_ticks);
    line[n] = 0;
    draw_string(line, cx, cy + 95, 0x333333, 1);

    int tasks = 0;
    if (current_process && current_process->state == TASK_RUNNING) tasks++;
    for (process_t* p = ready_queue; p; p = p->next) tasks++;
    n = 0;
    prefix = "User tasks: ";
    while (*prefix) line[n++] = *prefix++;
    n += format_uint(line + n, (uint64_t)tasks);
    prefix = tasks ? " (running)" : " (kernel idle)";
    while (*prefix) line[n++] = *prefix++;
    line[n] = 0;
    draw_string(line, cx, cy + 115, 0x333333, 1);

    n = 0;
    prefix = "CPU cores: ";
    while (*prefix) line[n++] = *prefix++;
    n += format_uint(line + n, (uint64_t)cpus_online);
    prefix = " online";
    while (*prefix) line[n++] = *prefix++;
    line[n] = 0;
    draw_string(line, cx, cy + 135, 0x333333, 1);
}

// The file list is read from disk once and cached, because the window is
// redrawn on every mouse move and the AHCI driver polls.
#define FM_MAX_FILES 6

struct fm_file {
    char name[13];
    char size[16];
};

static struct fm_file fm_files[FM_MAX_FILES];
static int fm_count = 0;
static int fm_loaded = 0;

static void fm_collect(const fat32_dirent_t* d, void* arg) {
    (void)arg;
    if (fm_count >= FM_MAX_FILES) return;
    if (d->attr & 0x10) return; // files only
    struct fm_file* f = &fm_files[fm_count++];

    int n = 0;
    for (int j = 0; j < 8 && d->name[j] != ' '; j++) f->name[n++] = d->name[j];
    if (d->ext[0] != ' ') {
        f->name[n++] = '.';
        for (int j = 0; j < 3 && d->ext[j] != ' '; j++) f->name[n++] = d->ext[j];
    }
    f->name[n] = 0;

    uint32_t bytes = d->file_size;
    int k;
    if (bytes >= 1024) {
        k = format_uint(f->size, (bytes + 1023) / 1024);
        f->size[k++] = ' '; f->size[k++] = 'K'; f->size[k++] = 'B';
    } else {
        k = format_uint(f->size, bytes);
        f->size[k++] = ' '; f->size[k++] = 'B';
    }
    f->size[k] = 0;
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

    if (!fm_loaded) {
        fm_count = 0;
        fm_loaded = fat32_for_each_root_entry(fm_collect, NULL);
    }

    int file_y = cy + 28;
    for (int i = 0; i < fm_count; i++) {
        int y = file_y + i * 18;
        draw_fill_rect(cx, y + 1, 10, 12, 0x4682B4);
        draw_string(fm_files[i].name, cx + 18, y + 3, 0x000000, 1);
        draw_string(fm_files[i].size, cx + 180, y + 3, 0x555555, 1);
    }

    if (fm_loaded) {
        draw_string("AHCI SATA Partition: OK", cx, cy + 140, 0x006400, 1);
    } else {
        draw_string("Disk not available", cx, cy + 140, 0x8B0000, 1);
    }
}

