// Screen keyboard for the kernel console. Include after the console drawing
// helpers in wm.c. Characters follow the same routing as PS/2 input.
#ifndef PROXIMA_CONSOLE_KEYS_H
#define PROXIMA_CONSOLE_KEYS_H

#include <stdint.h>
#include "handle.h"
#include "consent.h"
#include "users.h"

enum {
    CK_SHIFT=128, CK_CAPS, CK_HELP, CK_LS, CK_CD, CK_PWD, CK_CAT, CK_CLEAR
};
typedef struct { uint8_t span, code, upper; } ck_key_t;
static uint8_t ck_shift, ck_caps;

static int ck_shortcuts(void) {
    return !users_prompting() && !users_locked() && !consent_asking && !(px_dev_focus&1);
}

// Widths in quarter keys. Every row occupies exactly 60 units. Computing
// both edges from the accumulated width keeps uneven pixel widths aligned.
#define CK_LETTER(k) {4,k,0}
#define CK_PAIR(k,s) {4,k,s}
static const ck_key_t ck_keys[] = {
    CK_PAIR('`','~'), CK_PAIR('1','!'), CK_PAIR('2','@'), CK_PAIR('3','#'),
    CK_PAIR('4','$'), CK_PAIR('5','%'), CK_PAIR('6','^'), CK_PAIR('7','&'),
    CK_PAIR('8','*'), CK_PAIR('9','('), CK_PAIR('0',')'), CK_PAIR('-','_'),
    CK_PAIR('=','+'), {8,'\b',0},

    {6,'\t',0}, CK_LETTER('q'), CK_LETTER('w'), CK_LETTER('e'), CK_LETTER('r'),
    CK_LETTER('t'), CK_LETTER('y'), CK_LETTER('u'), CK_LETTER('i'), CK_LETTER('o'),
    CK_LETTER('p'), CK_PAIR('[','{'), CK_PAIR(']','}'), {6,'\\','|'},

    {7,CK_CAPS,0}, CK_LETTER('a'), CK_LETTER('s'), CK_LETTER('d'), CK_LETTER('f'),
    CK_LETTER('g'), CK_LETTER('h'), CK_LETTER('j'), CK_LETTER('k'), CK_LETTER('l'),
    CK_PAIR(';',':'), CK_PAIR('\'','"'), {9,'\n',0},

    {9,CK_SHIFT,0}, CK_LETTER('z'), CK_LETTER('x'), CK_LETTER('c'), CK_LETTER('v'),
    CK_LETTER('b'), CK_LETTER('n'), CK_LETTER('m'), CK_PAIR(',','<'),
    CK_PAIR('.','>'), CK_PAIR('/','?'), {11,CK_SHIFT,0},

    {7,CK_HELP,0}, {5,CK_LS,0}, {6,CK_CD,0}, {24,' ',0},
    {6,CK_PWD,0}, {5,CK_CAT,0}, {7,CK_CLEAR,0}
};
#undef CK_LETTER
#undef CK_PAIR

static const char* ck_label(int code,int compact) {
    switch(code) {
        case '\b':     return compact?"BS":"BACKSPACE";
        case '\t':     return "TAB";
        case '\n':     return compact?"RET":"RETURN";
        case ' ':      return "SPACE";
        case CK_SHIFT: return compact?"SH":"SHIFT";
        case CK_CAPS:  return compact?"CAP":"CAPS";
        case CK_HELP:  return compact?"?":"HELP";
        case CK_LS:    return "LS";
        case CK_CD:    return "CD";
        case CK_PWD:   return "PWD";
        case CK_CAT:   return compact?"C":"CAT";
        case CK_CLEAR: return compact?"CL":"CLEAR";
        default:       return 0;
    }
}

static void ck_paint(const ck_key_t* k,int x,int y,int w,int h,int hover,int down) {
    int code=k->code, pressed=hover && down;
    int disabled=code>=CK_HELP && !ck_shortcuts();
    if(disabled) hover=pressed=0;
    int active=(code==CK_CAPS && ck_caps) || (code==CK_SHIFT && ck_shift);
    int px=w<30?1:3, py=h<32?1:4;
    uint32_t ink=disabled?C_MUTE:pressed?C_BG:C_INK, dim=pressed?C_BG:C_MUTE;
    if(pressed) draw_fill_rect(x+px,y+py,w-2*px,h-2*py,C_INK);
    else if(hover || code==' ' || code=='\n' || active)
        draw_rect(x+px,y+py,w-2*px,h-2*py,(hover || active)?C_INK:C_LINE);

    int cx=x+w/2, cy=y+h/2;
    const char* label=ck_label(code,0);
    if(label) {
        int room=w-2*px-4;
        if(ct_width(C_SMALL,label)>room) label=ck_label(code,1);
        int big=h>=30 && ct_width(C_TEXT,label)<=room;
        int font=big?C_TEXT:C_SMALL;
        int width=ct_width(font,label);
        if(width<=w) ct(cx-width/2,cy-(big?8:6),ink,font,label);
        if(active && h>=29) draw_fill_rect(cx-6,y+h-py-4,12,2,ink);
        return;
    }

    // Uppercase legends stay fixed. Shift lights the alternate glyph above
    // each number or punctuation key, without hiding the original symbol.
    char base[2]={(char)(code>='a' && code<='z'?code-'a'+'A':code),0};
    int height=h>=37?20:h>=30?16:12;
    if(!k->upper && h>=24) height=20;
    int font=height==20?C_KEY:height==16?C_TEXT:C_SMALL;
    int top=cy-height/2;
    if(k->upper) {
        char alt[2]={(char)k->upper,0};
        if(h>=25) {
            top=cy-(12+height)/2;
            ct(cx-3,top,ck_shift?ink:dim,C_SMALL,alt);
            top+=12;
        } else if(w>=18) {
            ct(cx+2,cy-6,ck_shift?ink:dim,C_SMALL,alt);
            cx-=5;
        } else if(ck_shift) base[0]=alt[0];
    }
    ct(cx-ct_width(font,base)/2,top,ck_shift && k->upper && (h>=25 || w>=18)?dim:ink,font,base);
}

// draw=0 is a hit test. A shared, half-open rectangle for every key means
// the pointer highlights exactly the key that a click will activate.
static const ck_key_t* ck_layout(int x,int y,int w,int h,int mx,int my,int draw,int down) {
    if(w<180 || h<70) return 0;
    int unit=0,row=0;
    for(unsigned i=0;i<sizeof ck_keys/sizeof ck_keys[0];i++) {
        const ck_key_t* k=&ck_keys[i];
        int x0=x+w*unit/60, x1=x+w*(unit+k->span)/60;
        int y0=y+h*row/5, y1=y+h*(row+1)/5;
        int hover=mx>=x0 && mx<x1 && my>=y0 && my<y1;
        if(draw) ck_paint(k,x0,y0,x1-x0,y1-y0,hover,down);
        else if(hover) return k;
        unit+=k->span;
        if(unit==60) { unit=0; ++row; }
    }
    return 0;
}
static void ck_draw(int x,int y,int w,int h,int mx,int my,int down) {
    ck_layout(x,y,w,h,mx,my,1,down);
}
static void ck_click(int x,int y,int w,int h,int mx,int my) {
    const ck_key_t* k=ck_layout(x,y,w,h,mx,my,0,0);
    if(!k) return;
    int c=k->code;
    if(c==CK_SHIFT) { ck_shift^=1; return; }
    if(c==CK_CAPS) { ck_caps^=1; return; }
    if(c>=CK_HELP && !ck_shortcuts()) return;
    int shifted=ck_shift;
    ck_shift=0;
    if(c>=CK_HELP) {
        // These insert editable words. Only the return key submits a line.
        static const char words[][6]={"help","ls","cd ","pwd","cat ","clear"};
        for(const char* p=words[c-CK_HELP];*p && ck_shortcuts();p++) handle_key_route(*p);
        return;
    }
    if(c>='a' && c<='z') {
        if(shifted!=ck_caps) c+='A'-'a';
    } else if(shifted && k->upper) c=k->upper;
    handle_key_route((char)c);
}

#endif
