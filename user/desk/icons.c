// icons.c - the design's line icons (24x24, round caps and joins) and the
// colored app tiles, from icons.jsx. Each icon is a list of parts:
//   p:PATH  stroked path        P:PATH  filled path (no stroke)
//   c:x,y,r stroked circle      C:x,y,r filled circle
//   r:x,y,w,h,rx stroked rect   R:x,y,w,h,rx filled rect
//   f:PATH  path filled at 18% white and stroked (app glyphs)
//   g:PATH  path filled at 25% white and stroked
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "desk.h"

typedef struct { const char* name; const char* parts; } ico_t;
static const ico_t ICONS[] = {
    { "videobox", "r:2,5,20,14,4|P:M10 8L16 12L10 16Z" },
    { "star-on", "P:M12 3l2.6 5.3 5.9.9-4.2 4.1 1 5.8-5.3-2.8-5.3 2.8 1-5.8L3.5 9.2l5.9-.9z" },
    { "music", "P:M8 5L21 2V16.3C21 20.7 13.4 21.6 13.4 17.6C13.4 15.3 16.3 14.3 18.6 14.8V7.2L10.4 9V18.5C10.4 22.9 2.6 23.7 2.6 19.8C2.6 17.3 5.7 16.4 8 17Z" },
    { "next", "P:M4 5L15 12L4 19Z|R:16,5,3,14,1" },
    { "prev", "P:M20 5L9 12L20 19Z|R:5,5,3,14,1" },
    { "repeat", "p:M5 11V9Q5 6 8 6H20M16 2L20 6L16 10M19 13V15Q19 18 16 18H4M8 14L4 18L8 22" },
    { "x", "p:M6 6l12 12M18 6L6 18" },
    { "win-min", "p:M5 12h14" },
    { "win-max", "r:5,5,14,14,1.5" },
    { "win-restore", "r:7,7,11,11,1.5|p:M7 10V6.5A1.5 1.5 0 0 1 8.5 5H17" },
    { "tl-close", "p:M7 7l10 10M17 7L7 17" },
    { "tl-min", "p:M6 12h12" },
    { "tl-max", "p:M8 8h8v8|p:M8 16h8" },
    { "search", "c:11,11,7|p:M20 20l-3.5-3.5" },
    { "wifi", "p:M2 8.5a16 16 0 0 1 20 0|p:M5 12a11 11 0 0 1 14 0|p:M8.5 15.5a6 6 0 0 1 7 0|C:12,19,0.6|c:12,19,0.6" },
    { "battery", "r:2,8,17,9,2.2|p:M21 11v3|R:4,10,11,5,1" },
    { "volume", "p:M4 9v6h3l5 4V5L7 9H4z|p:M16 9a4 4 0 0 1 0 6|p:M18.5 7a7 7 0 0 1 0 10" },
    { "volume-x", "p:M4 9v6h3l5 4V5L7 9H4z|p:M22 9l-5 6M17 9l5 6" },
    { "sun", "c:12,12,4|p:M12 2v2M12 20v2M4.9 4.9l1.4 1.4M17.7 17.7l1.4 1.4M2 12h2M20 12h2M4.9 19.1l1.4-1.4M17.7 6.3l1.4-1.4" },
    { "moon", "p:M20 14.5A8 8 0 1 1 9.5 4a6.5 6.5 0 0 0 10.5 10.5z" },
    { "bell", "p:M18 9a6 6 0 1 0-12 0c0 6-2 7-2 7h16s-2-1-2-7z|p:M10 20a2 2 0 0 0 4 0" },
    { "control", "p:M4 8h10M18 8h2M4 16h2M10 16h10|c:16,8,2.2|c:8,16,2.2" },
    { "grid", "r:4,4,6,6,1.4|r:14,4,6,6,1.4|r:4,14,6,6,1.4|r:14,14,6,6,1.4" },
    { "list", "p:M9 6h11|p:M9 12h11|p:M9 18h11|C:4.5,6,1.3|C:4.5,12,1.3|C:4.5,18,1.3" },
    { "chevron-r", "p:M9 6l6 6-6 6" },
    { "chevron-l", "p:M15 6l-6 6 6 6" },
    { "chevron-d", "p:M6 9l6 6 6-6" },
    { "chevron-u", "p:M6 15l6-6 6 6" },
    { "launch", "p:M5 19L19 5M6 5H19V18" },
    { "notes", "r:3.2,2.6,17.6,18.8,3.1|p:M4 8h16M7 12.3h10M7 16.5h6" },
    { "calendar", "r:2.6,4.6,18.8,16.7,3|p:M3 10h18M7.5 2v5M16.5 2v5|C:8,14,1|C:12,14,1|C:16,14,1|C:8,17.5,1|C:12,17.5,1" },
    { "calc", "p:M3 6h7M6.5 2.5v7M14 6h7M4 14l5 5M4 19l5-5M14 15h7M14 19h7" },
    { "pictures", "r:2,3.5,20,17,3.5|c:8,9,1.7|p:M3 17l5-4 3 2.5 5.8-6 4.5 5.4" },
    { "watch", "c:12,12,9.4|p:M12 6v6l4.3 2.4" },
    { "plus", "p:M12 5v14M5 12h14" },
    { "reload", "p:M21 12a9 9 0 1 1-2.6-6.3|p:M21 4v5h-5" },
    { "lock", "r:5,11,14,9,2|p:M8 11V8a4 4 0 0 1 8 0v3" },
    { "power", "p:M12 4v8|p:M7 6a8 8 0 1 0 10 0" },
    { "user", "c:12,8,4|p:M4 20c0-4 3.5-6 8-6s8 2 8 6" },
    { "star", "p:M12 3l2.6 5.3 5.9.9-4.2 4.1 1 5.8-5.3-2.8-5.3 2.8 1-5.8L3.5 9.2l5.9-.9z" },
    { "trash", "p:M4 7h16M9 7V5a1 1 0 0 1 1-1h4a1 1 0 0 1 1 1v2M6 7l1 13h10l1-13" },
    { "folder-sm", "p:M3 7a2 2 0 0 1 2-2h4l2 2h8a2 2 0 0 1 2 2v8a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2z" },
    { "doc", "p:M6 3h8l4 4v14a1 1 0 0 1-1 1H6a1 1 0 0 1-1-1V4a1 1 0 0 1 1-1z|p:M14 3v4h4" },
    { "image", "r:4,4,16,16,2|c:9,9,1.6|p:M5 17l4.5-4.5 4 4L17 12l3 3" },
    { "play", "P:M7 5l12 7-12 7z" },
    { "pause", "R:7,5,3.5,14,1|R:13.5,5,3.5,14,1" },
    { "send", "p:M4 12l16-7-7 16-2.5-6.5z" },
    { "cpu", "r:7,7,10,10,2|p:M10 2v3M14 2v3M10 19v3M14 19v3M2 10h3M2 14h3M19 10h3M19 14h3" },
    { "stop", "R:7,7,10,10,2" },
    { "ellipsis", "C:5,12,1.4|C:12,12,1.4|C:19,12,1.4|c:5,12,1.4|c:12,12,1.4|c:19,12,1.4" },
    { "side", "r:3,5,18,14,2|p:M9 5v14" },
    { "check", "p:M5 12.5l4.5 4.5L19 7" },
    { "wand", "p:M5 19l9-9|p:M14 6l1.5-1.5M18 10l1.5-.5M16.5 13.5l1 1.5M12 4l.5 1.5|c:15.5,8.5,1.4" },
    { "disk", "r:4,4,16,16,3|c:12,12,4|C:12,12,1" },
    { "clock", "c:12,12,8.5|p:M12 7.5V12l3 2" },
    { "timer", "c:12,13.5,7.5|p:M12 13.5V10|p:M10 3h4|p:M18.5 6.5l1.5-1.5" },
    { "network", "c:12,12,8.5|p:M3.5 12h17M12 3.5c2.5 2.4 2.5 14.6 0 17M12 3.5c-2.5 2.4-2.5 14.6 0 17" },
    // app glyphs (white, stroke 1.9)
    { "folder", "f:M3 7.5a2 2 0 0 1 2-2h3.5l2 2H19a2 2 0 0 1 2 2v7a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2z" },
    { "terminal", "p:M5 7l5 5-5 5|p:M12 17h7" },
    { "gear", "c:12,12,3.4|p:M12 3v2.5M12 18.5V21M4.2 7l2.2 1.3M17.6 15.7l2.2 1.3M4.2 17l2.2-1.3M17.6 8.3l2.2-1.3" },
    { "globe", "c:12,12,8.5|p:M3.5 12h17M12 3.5c2.5 2.4 2.5 14.6 0 17M12 3.5c-2.5 2.4-2.5 14.6 0 17" },
    { "spark", "g:M12 4l1.8 4.4L18 10l-4.2 1.6L12 16l-1.8-4.4L6 10l4.2-1.6z|C:17.5,17.5,1.4" },
    { "tray", "p:M3 13l3-8h12l3 8|p:M3 13v5a2 2 0 0 0 2 2h14a2 2 0 0 0 2-2v-5h-5.5a2.5 2.5 0 0 1-5 0z" },
    { "copy", "r:8,8,12,12,2.5|p:M16 8V6a2 2 0 0 0-2-2H6a2 2 0 0 0-2 2v8a2 2 0 0 0 2 2h2" },
    { "layers", "p:M12 3l8 4.2-8 4.2-8-4.2z|p:M4 12l8 4.2 8-4.2|p:M4 16.4l8 4.2 8-4.2" },
    { "studio", "p:M6 18l8-8|p:M14 7l1.6-1.6M18 11l1.6-.6M9 5l.6 1.6|c:15.5,8.5,1.6" },
    { "chars", "p:M4 18L9 6M20 18L15 6M12 9v9" },
    { "pulse", "p:M3 13h3.5l2-6 3.5 12 2.5-7 1.5 1H21" },
    { "rocket", "p:M12 3c3 1.5 5 5 5 9l-2.5 2.5h-5L7 12c0-4 2-7.5 5-9z|c:12,9.5,1.5|p:M9.5 17c-1 1.5-1 3.5-1 3.5s2 0 3.5-1M14.5 17c1 1.5 1 3.5 1 3.5s-2 0-3.5-1" },
};

static void setc(col_t c) {
    plutovg_canvas_set_rgba(cv, ((c >> 16) & 255) / 255.f, ((c >> 8) & 255) / 255.f, (c & 255) / 255.f, (c >> 24) / 255.f);
}

static void draw_parts(const char* parts, float x, float y, float size, float stroke, col_t c) {
    plutovg_canvas_save(cv);
    plutovg_canvas_translate(cv, x, y);
    plutovg_canvas_scale(cv, size / 24.f, size / 24.f);
    plutovg_canvas_set_line_width(cv, stroke);
    plutovg_canvas_set_line_cap(cv, PLUTOVG_LINE_CAP_ROUND);
    plutovg_canvas_set_line_join(cv, PLUTOVG_LINE_JOIN_ROUND);
    char buf[512];
    const char* p = parts;
    while (*p) {
        const char* e = strchr(p, '|');
        int n = e ? (int)(e - p) : (int)strlen(p);
        if (n > 511) n = 511;
        memcpy(buf, p, (size_t)n);
        buf[n] = 0;
        char k = buf[0];
        const char* a = buf + 2;
        plutovg_canvas_new_path(cv);
        if (k == 'p' || k == 'P' || k == 'f' || k == 'g') {
            plutovg_path_t* path = plutovg_path_create();
            plutovg_path_parse(path, a, -1);
            plutovg_canvas_add_path(cv, path);
            plutovg_path_destroy(path);
        } else if (k == 'c' || k == 'C') {
            float cx, cy, r;
            sscanf(a, "%f,%f,%f", &cx, &cy, &r);
            plutovg_canvas_circle(cv, cx, cy, r);
        } else if (k == 'r' || k == 'R') {
            float rx, ry, rw, rh, rr;
            sscanf(a, "%f,%f,%f,%f,%f", &rx, &ry, &rw, &rh, &rr);
            plutovg_canvas_round_rect(cv, rx, ry, rw, rh, rr, rr);
        }
        if (k == 'f' || k == 'g') {
            setc(with_alpha(HEX(0xFFFFFF), k == 'f' ? 0.18f : 0.25f));
            plutovg_canvas_fill_preserve(cv);
        }
        setc(c);
        if (k == 'P' || k == 'C' || k == 'R') plutovg_canvas_fill(cv);
        else plutovg_canvas_stroke(cv);
        p += n;
        if (*p == '|') p++;
    }
    plutovg_canvas_restore(cv);
}

static const char* find(const char* name) {
    for (size_t i = 0; i < sizeof ICONS / sizeof ICONS[0]; i++)
        if (!strcmp(ICONS[i].name, name)) return ICONS[i].parts;
    return "";
}

void icon(const char* name, float x, float y, float size, float stroke, col_t c) {
    draw_parts(find(name), x, y, size, stroke, c);
}

void app_glyph(const char* name, float x, float y, float size) {
    float g = size * 0.58f;
    draw_parts(find(name), x + (size - g) / 2, y + (size - g) / 2, g, 1.9f, HEX(0xFFFFFF));
}

const appmeta_t APPS[A_COUNT] = {
    { "launcher", "Project Launcher", HEX(0xffb13a), HEX(0xf0732a), "rocket", 680, 520 },
    { "finder", "File Explorer", HEX(0x3aa0ff), HEX(0x0066cc), "folder", 780, 520 },
    { "browser", "Chrome Browser", HEX(0x36c6d3), HEX(0x1f7fd6), "globe", 860, 580 },
    { "logos", "LOGOS", HEX(0x7c5cff), HEX(0x2997ff), "spark", 560, 620 },
    { "studio", "Studio", HEX(0xff7a59), HEX(0xe0398a), "studio", 760, 520 },
    { "models", "Model Manager", HEX(0x5b7cff), HEX(0x3b3fd0), "layers", 620, 540 },
    { "monitor", "System Monitor", HEX(0x34d27b), HEX(0x11a36b), "pulse", 720, 540 },
    { "terminal", "Terminal", HEX(0x3a3a42), HEX(0x16161a), "terminal", 640, 420 },
    { "settings", "Settings", HEX(0x9aa0aa), HEX(0x5a6068), "gear", 720, 612 },
    { "ascii", "ascii.js", HEX(0x2b2b31), HEX(0x0a0a0c), "chars", 540, 722 },
    { "music", "Music", HEX(0xff6973), HEX(0xe91d54), "music", 992, 610 },
    { "photos", "Photos", HEX(0x39c9c4), HEX(0x087e94), "pictures", 956, 618 },
    { "notes", "Notes", HEX(0xffd665), HEX(0xe79612), "notes", 800, 528 },
    { "calendar", "Calendar", HEX(0xff7560), HEX(0xeb3450), "calendar", 842, 532 },
    { "calculator", "Calculator", HEX(0x565666), HEX(0x262530), "calc", 556, 488 },
    { "clock", "Clock", HEX(0x5b6095), HEX(0x232344), "watch", 580, 500 },
    { "lock", "Lock Screen", HEX(0x738497), HEX(0x2d3d51), "lock", 0, 0 },
    { "program", "Programs", HEX(0x6b7488), HEX(0x2f3442), "layers", 640, 480 },
};

// Both live tiles share a reading. Align expiry to the wall clock, so the
// cached hands also update on the first draw after a long sleep.
typedef struct { int day,weekday,hour,minute; } tile_time_t;
static tile_time_t tile_time(void) {
    static uint64_t next;
    static int tz;
    static tile_time_t t;
    uint64_t now=now_ms();
    if(now>=next || tz!=P.tz) {
        int year,month;
        local_time(&year,&month,&t.day,&t.weekday,&t.hour,&t.minute);
        tz=P.tz;
#ifdef DESK_HOST
        next=now+60000-now%60000;
#else
        struct timespec wall;
        next=now+60000;
        if(!clock_gettime(CLOCK_REALTIME,&wall))
            next-=(wall.tv_sec%60)*1000+wall.tv_nsec/1000000;
#endif
    }
    return t;
}

// Geometry is in a 100-unit artboard, clipped to the selected icon shape.
// Text uses framebuffer coordinates so small dates retain font hinting.
static void calendar_art(float x,float y,float size) {
    static const char* days[]={"SUN","MON","TUE","WED","THU","FRI","SAT"};
    tile_time_t t=tile_time();
    grad_rrect(-1,-1,102,102,1,HEX(0xffffff),HEX(0xe4e7f0),178);
    grad_rrect(-1,-1,102,34,1,HEX(0xff7560),HEX(0xec284a),170);
    fill_rrect(-1,33,102,2,1,RGBA(81,11,33,35));
    char date[12]; snprintf(date,sizeof date,"%d",t.day);
    text_c(F_BOLD,size*.196f,x+size*.5f,y+size*.059f,HEX(0xffffff),days[t.weekday%7]);
    text_c(F_MED,size*.553f,x+size*.5f,y+size*.306f,HEX(0x191d28),date);
}
static void paper_art(void) {
    grad_rrect(-1,-1,102,102,1,HEX(0xfffef9),HEX(0xece8dc),178);
    for(int i=0;i<4;i++)
        fill_rrect(-1,43+i*15,102,1.8f,.9f,HEX(0xb9c5d0));
    fill_rrect(24,28,1.5f,73,.6f,RGBA(238,94,81,122));
    grad_rrect(-1,27,102,9,1,RGBA(114,77,10,80),RGBA(140,90,10,0),180);
    grad_rrect(-1,-1,102,29,1,HEX(0xffe969),HEX(0xffac08),165);
    fill_rrect(-1,25,102,1.5f,.7f,RGBA(255,255,249,160));
    for(int i=0;i<9;i++) fill_rrect(7+i*10,20,5,1.8f,.9f,RGBA(179,95,0,105));
}
static void radial_line(float turns,float a,float b) {
    float angle=turns*6.2831853f;
    float dx=sinf(angle),dy=-cosf(angle);
    plutovg_canvas_move_to(cv,50+dx*a,50+dy*a);
    plutovg_canvas_line_to(cv,50+dx*b,50+dy*b);
}
static void clock_art(void) {
    tile_time_t t=tile_time();
    grad_rrect(-1,-1,102,102,1,HEX(0x464b5d),HEX(0x11121b),158);
    grad_rrect(5,5,90,90,45,HEX(0xfdfdff),HEX(0xe0e4ed),176);
    stroke_circle(50,50,44,1.2f,RGBA(17,22,45,65));
    plutovg_canvas_set_line_cap(cv,PLUTOVG_LINE_CAP_ROUND);
    plutovg_canvas_new_path(cv);
    for(int i=0;i<12;i++) radial_line(i/12.f,i%3?36:33,39);
    setc(HEX(0x323749)); plutovg_canvas_set_line_width(cv,3); plutovg_canvas_stroke(cv);
    radial_line((t.hour*60+t.minute)/720.f,-3,21);
    setc(HEX(0x131720)); plutovg_canvas_set_line_width(cv,6.5f); plutovg_canvas_stroke(cv);
    radial_line(t.minute/60.f,-6,30);
    setc(HEX(0xf45831)); plutovg_canvas_set_line_width(cv,4); plutovg_canvas_stroke(cv);
    fill_circle(50,50,5,HEX(0x181d27));
    fill_circle(50,50,2.5f,HEX(0xff8651));
}
static void keys_art(float x,float y,float size) {
    grad_rrect(-1,-1,102,102,1,HEX(0x5c6271),HEX(0x242632),159);
    grad_rrect(17,12,66,22,6,HEX(0x171924),HEX(0x343845),180);
    stroke_rrect(17,12,66,22,6,1.4f,RGBA(240,244,255,54));
    text_r(F_SEMI,size*.17f,x+size*.765f,y+size*.129f,HEX(0xf0f6ff),"42");
    for(int i=0;i<3;i++) for(int j=0;j<3;j++) {
        float xx=17+j*23,yy=40+i*17;
        fill_rrect(xx,yy+2,20,14,5,RGBA(0,0,0,100));
        grad_rrect(xx,yy,20,14,5,j==2?HEX(0xffcf54):HEX(0xe8ecf5),
                    j==2?HEX(0xff8317):HEX(0x939bad),176);
    }
    fill_rrect(68,45.5f,10,3,1.5f,HEX(0xfff6e8));
    fill_rrect(71.5f,42,3,10,1.5f,HEX(0xfff6e8));
    fill_rrect(68,62.5f,10,3,1.5f,HEX(0xfff6e8));
    fill_rrect(68,77,10,2.5f,1,HEX(0xfff6e8));
    fill_rrect(68,82,10,2.5f,1,HEX(0xfff6e8));
}
static void photos_art(void) {
    // An evening sun between two ridgelines, reflected in a lake.
    grad_rrect(-1,-1,102,72,1,HEX(0x7c52ee),HEX(0xff9781),170);
    grad_rrect(39,18,38,38,19,HEX(0xfff8cd),HEX(0xffbc52),176);
    plutovg_canvas_new_path(cv);
    plutovg_canvas_move_to(cv,0,68);
    plutovg_canvas_line_to(cv,34,44); plutovg_canvas_line_to(cv,47,54);
    plutovg_canvas_line_to(cv,74,33); plutovg_canvas_line_to(cv,100,53);
    plutovg_canvas_line_to(cv,100,70);
    setc(HEX(0x7542bf)); plutovg_canvas_fill(cv);
    plutovg_canvas_move_to(cv,0,50); plutovg_canvas_line_to(cv,18,37);
    plutovg_canvas_line_to(cv,40,55); plutovg_canvas_line_to(cv,100,72);
    plutovg_canvas_line_to(cv,0,72);
    setc(HEX(0x412c87)); plutovg_canvas_fill(cv);
    grad_rrect(-1,66,102,36,1,HEX(0x4be5de),HEX(0x2861d4),172);
    fill_rrect(36,70,38,3,1.5f,RGBA(255,249,208,192));
    fill_rrect(49,77,15,3,1.5f,RGBA(243,255,254,152));
    plutovg_canvas_move_to(cv,100,46);
    plutovg_canvas_cubic_to(cv,83,57,69,60,68,66);
    plutovg_canvas_line_to(cv,100,73);
    setc(HEX(0x251d60)); plutovg_canvas_fill(cv);
}

static void folder_art(void) {
    grad_rrect(-1,-1,102,102,1,HEX(0x9ae8ff),HEX(0x1785eb),166);
    fill_rrect(12,21,36,28,7,HEX(0x1966bd));
    fill_rrect(12,28,76,52,8,HEX(0x1966bd));
    fill_rrect(17,33,66,39,5,HEX(0x99cffa));
    fill_rrect(18,37,64,39,4,HEX(0xeafaff));
    fill_rrect(11,45,78,38,8,RGBA(12,63,139,100));
    grad_rrect(11,43,78,38,8,HEX(0x71d9ff),HEX(0x1a8df5),180);
    stroke_rrect(11,43,78,38,8,1.6f,RGBA(236,253,255,172));
}
static void browser_art(void) {
    grad_rrect(-1,-1,102,102,1,HEX(0xf8fdff),HEX(0xc4d5eb),165);
    grad_rrect(7,7,86,86,43,HEX(0x15d9f9),HEX(0x1052df),178);
    stroke_circle(50,50,42,1.4f,RGBA(9,60,143,100));
    plutovg_canvas_new_path(cv);
    for(int i=0;i<24;i++) radial_line(i/24.f,i%3?35:32,38);
    setc(HEX(0xe0faff)); plutovg_canvas_set_line_width(cv,2);
    plutovg_canvas_stroke(cv);
    plutovg_canvas_move_to(cv,50,49);
    plutovg_canvas_line_to(cv,79,21); plutovg_canvas_line_to(cv,59,59);
    plutovg_canvas_line_to(cv,21,79); plutovg_canvas_line_to(cv,41,41);
    setc(HEX(0xffffff)); plutovg_canvas_fill(cv);
    plutovg_canvas_move_to(cv,41,41);
    plutovg_canvas_line_to(cv,79,21); plutovg_canvas_line_to(cv,59,59);
    setc(HEX(0xff4151)); plutovg_canvas_fill(cv);
    fill_circle(50,50,3,HEX(0x2c4373));
}
static void music_art(void) {
    grad_rrect(-1,-1,102,102,1,HEX(0xff8370),HEX(0xd80051),162);
    plutovg_canvas_move_to(cv,0,24);
    plutovg_canvas_cubic_to(cv,30,52,78,28,100,6);
    plutovg_canvas_line_to(cv,100,0); plutovg_canvas_line_to(cv,0,0);
    setc(RGBA(255,245,226,34)); plutovg_canvas_fill(cv);
    icon("music",12,15,76,1,RGBA(148,0,55,85));
    icon("music",12,12,76,1,HEX(0xffffff));
}

// Keep the small monochrome glyphs in compact controls.
void app_icon(int app, float x, float y, float size, float radius) {
    const appmeta_t* m = &APPS[app];
    float r = radius >= 0 ? radius : size * (P.icons == 0 ? 0.24f : P.icons == 1 ? 0.14f : 0.5f);
    shadow(x, y, size, size, r, 4, 10, 0, RGBA(0, 0, 0, 46));
    if(size>=36 && ((app>=A_MUSIC && app<=A_CLOCK) || app==A_FINDER || app==A_BROWSER)) {
        plutovg_canvas_save(cv);
        plutovg_canvas_translate(cv,x,y);
        plutovg_canvas_scale(cv,size/100,size/100);
        float cr=100*r/size;
        plutovg_canvas_new_path(cv);
        plutovg_canvas_round_rect(cv,0,0,100,100,cr,cr);
        plutovg_canvas_clip(cv);
        switch(app) {
            case A_FINDER: folder_art(); break;
            case A_BROWSER: browser_art(); break;
            case A_MUSIC: music_art(); break;
            case A_PHOTOS: photos_art(); break;
            case A_NOTES: paper_art(); break;
            case A_CALENDAR: calendar_art(x,y,size); break;
            case A_CLOCK: clock_art(); break;
            case A_CALC: keys_art(x,y,size); break;
        }
        stroke_rrect(1,1,98,98,cr>1?cr-1:0,2,RGBA(255,255,255,88));
        plutovg_canvas_restore(cv);
        return;
    }
    grad_rrect(x, y, size, size, r, m->g0, m->g1, 160);
    // inset 0 1px 0 rgba(255,255,255,0.3): the top edge
    clip_push(R((int)x, (int)y, (int)size, 2));
    stroke_rrect(x + 0.5f, y + 1.0f, size - 1, size - 1.5f, r, 1.0f, RGBA(255, 255, 255, 60));
    clip_pop();
    app_glyph(m->glyph, x, y, size);
}
