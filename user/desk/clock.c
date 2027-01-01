// Clock shares the countdown with the shell. Pausing detaches the deadline
// and resuming reinstates it without losing the original progress fraction.
#include "desk.h"
#include <math.h>
#include <stdio.h>

enum { MAX_LAPS=100 };
static int watch,typing;
static unsigned seconds=300;
static uint64_t held,duration;
static int running,nlaps,first_lap;
static uint64_t elapsed,origin,laps[MAX_LAPS],last_draw;
static const unsigned presets[]={30,60,300,600,900,1500};
static const char* labels[]={"30 sec","1 min","5 min","10 min","15 min","25 min"};

static uint64_t measured(void) {
    return elapsed+(running?now_ms()-origin:0);
}
static void sync_timer(void) {
    if(timer_length()) held=duration=0;
}
void clock_start_timer(unsigned value) {
    // Island presets also replace a paused countdown while Clock is closed.
    typing=0;
    seconds=value;
    timer_program(seconds*1000u,seconds*1000u);
    sync_timer();
}
static void main_action(void) {
    typing=0;
    if(watch) {
        if(running) { elapsed=measured(); running=0; }
        else { origin=now_ms(); running=1; }
        return;
    }
    sync_timer();
    uint64_t left=timer_left();
    if(left) {
        duration=timer_length(); held=left;
        timer_program(0,0);
    } else if(held) {
        timer_program(duration,held);
        held=duration=0;
    } else if(seconds) clock_start_timer(seconds);
}
static void secondary_action(void) {
    typing=0;
    if(!watch) { held=duration=0; timer_program(0,0); return; }
    if(!running) { elapsed=0; nlaps=first_lap=0; }
    else if(nlaps<MAX_LAPS) {
        laps[nlaps++]=measured();
        first_lap=0;
    }
}
static void set_minutes(int value) {
    if(value>=0 && value<=999) seconds=(unsigned)value*60;
}
static void adjust(int step) {
    typing=0;
    int minutes=(int)(seconds/60)+step;
    set_minutes(minutes<1?1:minutes);
}
int clock_key(char c) {
    if(c=='\t' || c=='t' || c=='s') {
        watch=c=='\t'?!watch:c=='s'; typing=0;
    } else if(c==' ' || c=='\n' || c=='\r') main_action();
    else if(c=='r' || c=='l' || c=='c') {
        if((watch && (running?c=='l':c=='r')) || (!watch && c=='c')) secondary_action();
    } else if(!watch && c>='0' && c<='9') {
        set_minutes((typing?(int)(seconds/60):0)*10+c-'0'); typing=1;
    } else if(!watch && (c=='\b' || c==127)) {
        set_minutes((int)(seconds/600)); typing=1;
    } else if(!watch && (c=='+' || c=='=' || c=='-')) adjust(c=='-'?-1:1);
    else return 0;
    return 1;
}

typedef struct { rect_t pane,action[2]; int cx,cy,r; } geometry_t;
static geometry_t geometry(rect_t b) {
    int left=b.w*53/100, r=(b.h-159)/2;
    if(r>left/2-25) r=left/2-25;
    if(r>160) r=160;
    int width=left>338?140:(left-54)/2;
    geometry_t g={
        .pane=R(b.x+left,b.y+65,b.w-left-18,b.h-84),
        .cx=b.x+left/2,.cy=b.y+60+(b.h-140)/2,.r=r
    };
    for(int i=0;i<2;++i) g.action[i]=R(g.cx+(i?6:-6-width),b.y+b.h-65,width,42);
    return g;
}
static rect_t tab(rect_t b,int i) { return R(b.x+b.w/2-128+i*128,b.y+16,128,31); }
static rect_t preset(rect_t p,int i) {
    int w=(p.w-30)/2,h=(p.h-154)/3;
    if(h>62) h=62;
    return R(p.x+15+i%2*w+3,p.y+47+i/2*h,w-6,h-7);
}
static rect_t field(rect_t p) { return R(p.x+16,p.y+p.h-66,p.w-32,46); }
static int rows(rect_t p) { return (p.h-86)/40; }
int clock_click(rect_t b,int x,int y) {
    for(int i=0;i<2;i++) if(in_rect(tab(b,i),x,y)) {
        watch=i; typing=0; return 1;
    }
    geometry_t g=geometry(b);
    if(in_rect(g.action[0],x,y)) { secondary_action(); return 1; }
    if(in_rect(g.action[1],x,y)) { main_action(); return 1; }
    rect_t p=g.pane;
    if(!watch) {
        typing=0;
        for(int i=0;i<6;i++) if(in_rect(preset(p,i),x,y)) {
            seconds=presets[i]; return 1;
        }
        rect_t q=field(p);
        if(in_rect(q,x,y)) {
            if(x<q.x+44) adjust(-1);
            else if(x>=q.x+q.w-44) adjust(1);
            else { seconds=0; typing=1; }
        }
    } else if(in_rect(R(p.x,p.y+p.h-42,p.w,42),x,y)) {
        int n=rows(p);
        if(x<p.x+p.w/2) first_lap=first_lap>n?first_lap-n:0;
        else if(first_lap+n<nlaps) first_lap+=n;
    }
    return 1;
}

static void time_string(char* out,uint64_t ms,int fractions) {
    unsigned s=(unsigned)(fractions ? ms/1000 : (ms+999)/1000);
    if(s>=3600) snprintf(out,32,"%u:%02u:%02u",s/3600,s/60%60,s%60);
    else snprintf(out,32,"%02u:%02u",s/60,s%60);
    if(fractions) {
        char* end=out;
        while(*end) ++end;
        snprintf(end,5,".%u",(unsigned)(ms/100%10));
    }
}
static col_t tint(void) {
    if(watch) return P.theme?HEX(0x007965):HEX(0x50dfbb);
    return P.theme?HEX(0xb45600):HEX(0xffaa48);
}
static void arc(int x,int y,int radius,float f,col_t c) {
    stroke_circle(x,y,radius,8,T.track);
    if(f>=1) { stroke_circle(x,y,radius,8,c); return; }
    if(f<=0) return;
    plutovg_canvas_save(cv);
    plutovg_canvas_set_line_width(cv,8);
    plutovg_canvas_set_line_cap(cv,PLUTOVG_LINE_CAP_ROUND);
    plutovg_canvas_set_rgba(cv,((c>>16)&255)/255.f,((c>>8)&255)/255.f,(c&255)/255.f,1);
    plutovg_canvas_new_path(cv);
    plutovg_canvas_arc(cv,x,y,radius,-1.57079633f,-1.57079633f+6.28318531f*f,0);
    plutovg_canvas_stroke(cv);
    plutovg_canvas_restore(cv);
}
static void lap_list(rect_t p) {
    int left=p.x+18, right=p.x+p.w-18;
    text(F_SEMI,16,left,p.y+17,T.text,"Laps");
    char line[32]; snprintf(line,sizeof line,"%d / %d",nlaps,MAX_LAPS);
    text_r(F_MED,12,right,p.y+19,T.muted,line);
    if(!nlaps) {
        int cx=p.x+p.w/2,y=p.y+p.h/2;
        fill_circle(cx,y-12,23,with_alpha(tint(),.12f));
        icon("timer",cx-13,y-25,26,1.8f,tint());
        text_c(F_MED,13,cx,y+27,T.muted,"Press Lap to mark a split");
        return;
    }
    int n=rows(p);
    for(int j=0;j<n;j++) {
        int i=nlaps-1-first_lap-j;
        if(i<0) break;
        int y=p.y+46+40*j;
        line_h(left,y,right-left,T.hairline);
        snprintf(line,sizeof line,"Lap %02d",i+1);
        text(F_MED,13,left,y+12,T.muted,line);
        time_string(line,laps[i]-(i?laps[i-1]:0),1);
        text_r(F_MONO,15,right,y+11,i==nlaps-1?tint():T.text,line);
    }
    if(first_lap || nlaps>n) {
        text(F_MED,12,left,p.y+p.h-28,first_lap?tint():T.faint,"Newer");
        text_r(F_MED,12,right,p.y+p.h-28,first_lap+n<nlaps?tint():T.faint,"Older");
    }
}
static void presets_draw(rect_t p,int active) {
    col_t c=tint();
    text(F_SEMI,16,p.x+18,p.y+15,T.text,active?"Next timer":"Quick timers");
    for(int i=0;i<6;++i) {
        rect_t r=preset(p,i);
        int on=seconds==presets[i];
        fill_rrect(r.x,r.y,r.w,r.h,11,on?with_alpha(c,.16f):T.surface3);
        if(on) stroke_rrect(r.x,r.y,r.w,r.h,11,1.2f,with_alpha(c,.75f));
        text_c(F_SEMI,14,r.x+r.w*.5f,r.y+r.h*.5f-8,on?c:T.text,labels[i]);
    }
    rect_t q=field(p);
    text(F_MED,13,q.x+2,q.y-26,T.muted,"Custom minutes");
    fill_rrect(q.x,q.y,q.w,q.h,12,T.surface);
    stroke_rrect(q.x,q.y,q.w,q.h,12,1.1f,typing?c:T.hairline);
    text_c(F_MED,21,q.x+22,q.y+10,c,"−");
    text_c(F_MED,21,q.x+q.w-22,q.y+10,c,"+");
    char v[20]; snprintf(v,sizeof v,"%u",seconds/60);
    text_c(F_SEMI,18,q.x+q.w*.5f,q.y+12,typing?c:T.text,seconds==30?"0.5":v);
}
void clock_draw(rect_t b) {
    geometry_t g=geometry(b);
    col_t c=tint();
    fill_rect(b,T.surface);
    rect_t t=tab(b,0);
    fill_rrect(t.x-3,t.y-3,t.w*2+6,t.h+6,12,T.surface2);
    for(int i=0;i<2;i++) {
        t=tab(b,i);
        if(watch==i) fill_rrect(t.x,t.y,t.w,t.h,10,T.surface3);
        icon(i?"timer":"clock",t.x+(i?13:23),t.y+7,17,1.8f,watch==i?c:T.muted);
        text_c(F_SEMI,13,t.x+t.w/2+10,t.y+8,watch==i?T.text:T.muted,i?"Stopwatch":"Timer");
    }
    uint64_t full=held?duration:timer_length();
    uint64_t left=held?held:timer_left();
    int active=full && left;
    uint64_t ms=watch?measured():full?left:seconds*1000u;
    int go=watch?running:active&&!held;
    float frac=watch?(float)(ms%60000)/60000:full?(float)left/full:1;
    int cx=g.cx,cy=g.cy;
    arc(cx,cy,g.r,frac,c);
    const char* status=watch?(running?"Running":elapsed?"Paused":"Stopwatch"):
        held?"Paused":active?"Remaining":full?"Time’s up":"Duration";
    text_c(F_SEMI,14,cx,cy-59,c,status);
    char digits[32];
    time_string(digits,ms,watch);
    float sz=g.r>130?49:44;
    while(sz>16 && text_w(F_MONO,sz,digits)>g.r*2-32) sz-=1;
    text_c(F_MONO,sz,cx,cy-sz*.59f,T.text,digits);
    char detail[48];
    if(watch) snprintf(detail,sizeof detail,"%d %s",nlaps,nlaps==1?"lap":"laps");
    else if(full) { time_string(digits,full,0); snprintf(detail,sizeof detail,"Total  %s",digits); }
    else snprintf(detail,sizeof detail,"Space to start");
    text_c(F_MED,13,cx,cy+41,T.muted,detail);
    const char* left_label=watch?(running?"Lap":"Reset"):active?"Cancel":full?"Done":"Reset";
    const char* right_label=go?"Pause":watch?(elapsed?"Resume":"Start"):held?"Resume":full?"Restart":"Start";
    for(int i=0;i<2;++i) {
        rect_t r=g.action[i];
        int enabled=i?(watch||active||seconds):(watch?(running?nlaps<MAX_LAPS:elapsed!=0):full!=0);
        col_t bg=i?with_alpha(c,.17f):T.surface2;
        fill_rrect(r.x,r.y,r.w,r.h,21,bg);
        text_c(F_SEMI,15,r.x+r.w*.5f,r.y+12,enabled?(i?c:T.text):T.faint,i?right_label:left_label);
    }
    rect_t p=g.pane;
    fill_rrect(p.x,p.y,p.w,p.h,17,T.surface2);
    if(watch) lap_list(p); else presets_draw(p,active);
}
int clock_pump(rect_t b) {
    if(!watch || !running) return 0;
    uint64_t tick=measured()/100;
    if(tick!=last_draw) {
        geometry_t g=geometry(b);
        damage(R(g.cx-g.r-7,g.cy-g.r-7,2*g.r+14,2*g.r+14));
        last_draw=tick;
    }
    return 1;
}
