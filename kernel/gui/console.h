// Native system console. Draw only on the console CPU while it owns the screen.
// Layout is recomputed from the framebuffer. No hosted renderer or external UI assets.
#include "idt.h"
#include "users.h"
#include "handle.h"
#include "net.h"
#include "rtc.h"
#include "fat32.h"
#include "fatname.h"
#include "console_type.h"

enum { C_BG=0x0c1014, C_DOT=0x1e292e, C_LINE=0x42595e, C_MUTE=0x79a1a6,
       C_INK=0xa9d2d5, C_HI=0xd1f3f6, C_SMALL=6, C_TEXT=8, C_KEY=10 };

static int cmin(int a,int b){return a<b?a:b;}
static int cmax(int a,int b){return a>b?a:b;}
static int clen(const char *s) { int n=0;while(s[n])n++;return n; }
static int ct_width(int f,const char *s){return f*clen(s);}
static uint32_t cover(uint32_t bg,uint32_t fg,int a) {
    unsigned t=16-a;
    return ((((bg&0xff00ff)*t+(fg&0xff00ff)*a)>>4)&0xff00ff) |
           ((((bg&0xff00)*t+(fg&0xff00)*a)>>4)&0xff00);
}
__attribute__((noinline)) static void ct(int x,int y,uint32_t color,int f,const char *s){
    uint32_t ramp[16];
    for(int i=1;i<=15;i++)ramp[i]=cover(color==C_BG?C_INK:C_BG,color,cmin(16,i+2));
    for(;*s;s++,x+=f) {
        int idx=(unsigned char)*s-32;
        if(!idx)continue;
        if(idx<0||idx>=95)idx='?'-32;
        const unsigned char *p=f==6?cface6[idx]:f==8?cface8[idx]:cface10[idx];
        for(int j=0;j<f*2;j++)for(int i=0;i<f;i+=2){
            int v=*p++;
            if(v>>4)draw_pixel(x+i,y+j,ramp[v>>4]);
            if(v&15)draw_pixel(x+i+1,y+j,ramp[v&15]);
        }
    }
}
static void right_text(int right,int y,uint32_t color,int f,const char *s) {
    ct(right-ct_width(f,s),y,color,f,s);
}
static void centered(int cx,int y,uint32_t color,int f,const char *s) {
    ct(cx-ct_width(f,s)/2,y,color,f,s);
}
static void rule(int x,int y,int width){
    draw_fill_rect(x,y,width,1,C_LINE);
    for(int i=0;i<width;i+=16)draw_fill_rect(x+i,y,1,3,C_LINE);
    draw_fill_rect(x,y-3,1,7,C_LINE);
    draw_fill_rect(x+width-1,y-3,1,7,C_LINE);
}
static void ct_bar(int x,int y,int w,const char *a,const char *b){
    ct(x+6,y,C_INK,C_SMALL,a);right_text(x+w-6,y,C_INK,C_SMALL,b);
    rule(x,y+15,w);
}
// Decimal and IPv4 formatting. Callers provide at least 48 bytes.
__attribute__((noinline)) static char *add_s(char *dst,const char *s){
    while(*s)*dst++=*s++;
    *dst=0;return dst;
}
__attribute__((noinline)) static char *add_u(char *dst,uint64_t u,int digits){
    char tmp[22];int n=0;
    do {tmp[n++]='0'+u%10;u/=10;}while(u);
    while(n<digits)tmp[n++]='0';
    while(n)*dst++=tmp[--n];
    *dst=0;return dst;
}
static char *value(char *b,uint64_t n,const char *units) { add_s(add_u(b,n,1),units);return b; }
static char *pair_u(char *b,uint64_t n,uint64_t m,const char *units) {
    add_s(add_u(add_s(add_u(b,n,1)," / "),m,1),units);return b;
}
static char *hms(char *b,uint64_t seconds){
    char *q=add_u(b,seconds/3600,2);
    q=add_u(add_s(q,":"),seconds/60%60,2);add_u(add_s(q,":"),seconds%60,2);return b;
}
__attribute__((noinline)) static char *ipv4(char *b,uint32_t a){
    char *q=b;
    for(int i=24;i>=0;i-=8){q=add_u(q,(a>>i)&255,1);if(i)q=add_s(q,".");}
    return b;
}
static void seg(int x,int y,int x1,int y1,uint32_t c) {
    int dx=x1-x,dy=y1-y,steps=cmax(dx<0?-dx:dx,dy<0?-dy:dy);
    if(!steps){draw_pixel(x,y,c);return;}
    for(int i=0;i<=steps;i++)draw_pixel(x+i*dx/steps,y+i*dy/steps,c);
}

#include "console_keys.h"
#include "console_globe.h"

#define HIST 72
static struct {
    px_desk_info_t sys;
    net_info_t net;
    px_desk_proc_t proc[32];
    int np;
    rtc_time_t utc;
    uint64_t tick,rx,tx;
    unsigned series[4][HIST],samples;
    int down,tab,refresh,entered,masked;
} con;

typedef struct { int w,h,side,l,r,top,end,base,kx,kw,kh,compact; } layout_t;
static layout_t layout(void) {
    int w=fb_w,h=fb_h,side=cmax(170,w/6-8);
    int compact=w<900||h<560;
    int l=compact?8:side+19;
    int end=compact?h-12:h*665/1000;
    int base=end+19,kx=w*445/1000;
    return (layout_t){w,h,side,l,w-l,31,end,base,kx,w-kx-10,h-base-11,compact};
}
void console_input(char c){
    con.tab=0;
    if(c=='\n'){con.refresh=1;con.entered=1;}
}
static void sample(void) {
    uint64_t tick=timer_ticks/18;
    if(con.samples && tick==con.tick)return;
    uint64_t dt=tick>con.tick?tick-con.tick:1;
    con.tick=tick;
    rtc_read(&con.utc);
    desk_info(&con.sys);
    net_info_late(&con.net);
    con.np=sched_desk_procs(con.proc,32);
    unsigned n=con.samples%HIST;
    for(int j=0;j<2;j++){
        int cnt=0;unsigned total=0;
        int used=cmin(con.sys.online,DESK_MAX_CPU);
        for(int i=j*(used+1)/2;i<cmin(used,(j+1)*((used+1)/2));i++) {
            total+=con.sys.load[i];cnt++;
        }
        con.series[j][n]=cnt?total/cnt:0;
    }
    con.series[2][n]=con.samples?(con.net.rx-con.rx)/dt:0;
    con.series[3][n]=con.samples?(con.net.tx-con.tx)/dt:0;
    con.rx=con.net.rx;con.tx=con.net.tx;
    con.samples++;
}
static void history(int channel,int x,int y,int width,int h,int maximum,int sign,uint32_t color){
    unsigned count=con.samples<HIST?con.samples:HIST;
    int px=0,py=0;
    for(unsigned i=0;i<count;i++){
        int cx=x+width*(HIST-count+i)/(HIST-1);
        unsigned v=con.series[channel][(con.samples-count+i)%HIST];
        if(v>(unsigned)maximum)v=maximum;
        int cy=y+sign*(int)(v*(uint64_t)h/maximum);
        if(i)seg(px,py,cx,cy,color);
        px=cx;py=cy;
    }
    if(count)draw_fill_rect(px-1,py-1,3,3,color);
}
static void clock_digits(int x,int y,int w,int h){
    static const uint8_t masks[]={63,6,91,79,102,109,125,7,127,111};
    char text[48];hms(text,con.utc.hour*3600+con.utc.min*60+con.utc.sec);
    int dx=cmin((w-12)/8,h*2/3),a=cmax(2,dx/8),d=dx*2/3;
    int half=cmin(h/2-1,dx*2/3);
    int yy=y+h/2-half;
    int x0=x+(w-(dx*7+d))/2;
    for(int i=0;i<8;i++,x0+=dx) {
        if(text[i]==':'){
            for(int j=0;j<2;j++)draw_fill_rect(x0+(d-a)/2,yy+half/2+j*half,a,a,C_INK);
            continue;
        }
        int m=masks[text[i]-'0'];
        for(int j=0;j<3;j++) if(m&(j==0?1:j==1?64:8)){
            int v=yy+(2*half-a)*j/2;
            draw_fill_rect(x0+(j==1?0:a),v,d-(j==1?0:2*a),a,C_INK);
        }
        for(int j=0;j<4;j++)if(m&(j==0?32:j==1?2:j==2?16:4)){
            int u=x0+(j%2)*(d-a),v=yy+(j/2)*half;
            for(int k=0;k<a;k++){
                int cut=j%2?k+1:a-k;
                if(j<2)draw_fill_rect(u+k,v+cut,1,half-cut,C_INK);
                else draw_fill_rect(u+k,v,1,half-cut,C_INK);
            }
        }
    }
}

static void panel_system(layout_t a) {
    int x=8,w=a.side,r=x+w,h=a.end;
    char b[64];
    const px_desk_info_t *d=&con.sys;
    fb_clip(x,0,w,h);
    ct_bar(x,4,w,"PANEL","SYSTEM");rule(x,31,w);
    int bottom=cmax(75,h*19/100);
    clock_digits(x,34,w,bottom-38);
    rule(x,bottom,w);
    rtc_time_t t=con.utc;
    ct(x+3,bottom+4,C_MUTE,6,"DATE  UTC");
    centered(x+w/2,bottom+4,C_MUTE,6,"UPTIME");
    right_text(r-3,bottom+4,C_MUTE,6,"ARCH");
    add_u(add_s(add_u(b,t.month,2),"/"),t.day,2);
    ct(x+3,bottom+18,C_INK,6,b);
    centered(x+w/2,bottom+18,C_INK,6,hms(b,d->uptime_ms/1000));
    right_text(r-3,bottom+18,C_INK,6,"X86_64");
    int y=bottom+35;
    rule(x,y,w);
    ct(x+3,y+5,C_INK,8,"CPU USAGE");
    right_text(r-4,y+7,C_MUTE,6,value(b,d->online," CORES"));
    int groups=d->online>1?2:1;
    int height=(h*55/100-y-24)/groups;
    int cores=cmin(d->online,DESK_MAX_CPU);
    for(int k=0;k<groups;k++){
        int yy=y+23+k*height;
        int mid=(cores+1)/2;
        char *p=add_u(add_s(b,"# "),1+k*mid,1);
        if(k*mid+1<cmin(cores,(k+1)*mid))add_u(add_s(p," - "),cmin(cores,(k+1)*mid),1);
        ct(x+3,yy+height/2-14,C_INK,6,b);
        ct(x+3,yy+height/2+1,C_MUTE,6,value(b,con.series[k][(con.samples-1)%HIST],"%"));
        int gh=height-10;
        for(int i=x+54;i<r-5;i+=4)for(int j=0;j<3;j++)draw_pixel(i,yy+3+j*gh/2,C_LINE);
        history(k,x+54,yy+3+gh,r-x-59,gh,100,-1,C_INK);
    }
    y=h*55/100;
    rule(x,y,w);
    ct(x+3,y+5,C_INK,8,"MEMORY");
    uint64_t mem=d->mem_total-d->mem_free;
    right_text(r-3,y+7,C_MUTE,6,pair_u(b,mem>>20,d->mem_total>>20," MiB"));
    int grid_w=(w-7)/6,grid_h=cmax(3,(h*73/100-y-26)/5);
    unsigned cells=grid_w*grid_h,used=d->mem_total?(cells*mem+d->mem_total-1)/d->mem_total:0;
    for(unsigned i=0;i<cells;i++)draw_fill_rect(x+5+i%grid_w*6,y+26+i/grid_w*5,2,3,i<used?C_INK:C_LINE);
    y=h*74/100;
    rule(x,y,w);
    ct(x+3,y+5,C_INK,8,"PROCESSES");
    right_text(r-3,y+7,C_MUTE,6,"PID   CPU");
    int row=y+27;
    if(!con.np||users_locked())ct(x+4,row,C_MUTE,6,users_locked()?"SESSION LOCKED":"NO USER PROCESSES");
    else for(int k=0;k<con.np && row+14<h;k++,row+=16){
        px_desk_proc_t *p=&con.proc[k];
        ct(x+4,row,C_INK,6,p->name);
        right_text(r-37,row,C_INK,6,value(b,p->pid,""));
        right_text(r-3,row,C_INK,6,value(b,p->usage,"%"));
    }
    fb_clip_none();
}
static void panel_net(layout_t a) {
    int w=a.side,x=a.w-8-w,r=x+w,h=a.end;
    char b[64];
    fb_clip(x,0,w,h);
    ct_bar(x,4,w,"PANEL","NETWORK");rule(x,31,w);
    ct(x+3,36,C_INK,8,"NETWORK STATUS");
    right_text(r-3,38,C_MUTE,6,"ETHERNET");
    ct(x+3,56,C_MUTE,6,"STATE");
    right_text(r-3,56,C_MUTE,6,"IPv4");
    ct(x+3,69,C_INK,8,con.net.dhcp_done?"ONLINE":"WAITING");
    right_text(r-3,69,C_INK,8,ipv4(b,con.net.ip));
    rule(x,91,w);
    ct(x+3,95,C_INK,8,"WORLD VIEW");
    right_text(r-3,97,C_MUTE,6,"PROJECTION");
    ct(x+3,115,C_MUTE,6,"GATEWAY");
    right_text(r-3,115,C_MUTE,6,ipv4(b,con.net.gw));
    int top=h*67/100;
    int radius=cmin(w*41/100,(top-136)/2-6);
    cg_draw(x+w/2,(top+132)/2,radius,(unsigned)(con.tick%360));
    rule(x,top,w);
    ct(x+3,top+4,C_INK,8,"TRAFFIC");
    right_text(r-3,top+6,C_MUTE,6,"RX / TX   PKT/S");
    ct(x+3,top+24,C_MUTE,6,"TOTAL");
    right_text(r-3,top+24,C_INK,6,pair_u(b,con.net.rx,con.net.tx," PKT"));
    int max=1;
    for(int i=0;i<HIST;i++)for(int k=2;k<4;k++)if(con.series[k][i]>(unsigned)max)max=con.series[k][i];
    int y=top+42,hh=(h-y-10)/2;
    for(int i=0;i<=6;i++)draw_fill_rect(x+3+(w-7)*i/6,y,1,2*hh,0x263338);
    for(int i=0;i<=4;i++)draw_fill_rect(x+3,y+hh*i/2,w-6,1,i==2?C_LINE:0x263338);
    history(2,x+3,y+hh,w-7,hh,max,-1,C_HI);
    history(3,x+3,y+hh,w-7,hh,max,1,C_MUTE);
    ct(x+6,y+1,C_INK,6,"RX");ct(x+6,y+2*hh-14,C_MUTE,6,"TX");
    right_text(r-6,y+1,C_MUTE,6,value(b,max,""));
    fb_clip_none();
}

__attribute__((noinline)) static void cfield(int x,int y,const char *label,const char *val){
    ct(x,y,C_INK,8,label);ct(x+116,y,C_HI,8,val);
}
static int report(int x,int y,int w,int lh,int extended){
    char b[64];
    px_desk_info_t *d=&con.sys;
    if(!extended && w>550){
        static const char *mark[]={
            "        .:========-.",
            "      :#############*.",
            "     /#####/    +#####\\",
            "    /#####/     /#####/",
            "   /#####/    .######/",
            "  /################+'",
            " /#####/::::::::-.",
            "/#####/    PROXIMA",
            "====='     x86_64"
        };
        for(int i=0;i<9;i++)ct(x+9,y+i*lh,i>=7?C_MUTE:C_INK,8,mark[i]);
        x+=w*37/100;
    }
    const char *who=d->session[0]?d->session:"root";
    ct(x,y,C_HI,8,who);ct(x+ct_width(8,who),y,C_INK,8,"@proxima");
    ct(x,y+lh,C_MUTE,8,"-------------------------");
    cfield(x,y+lh*2,"OS","Proxima OS v2");
    cfield(x,y+lh*3,"Kernel","x86_64  /  UEFI");
    cfield(x,y+lh*4,"Uptime",hms(b,d->uptime_ms/1000));
    cfield(x,y+lh*5,"Processors",value(b,d->online," online"));
    add_u(add_s(add_u(b,fb_w,1)," x "),fb_h,1);
    cfield(x,y+lh*6,"Resolution",b);
    cfield(x,y+lh*7,"Memory",pair_u(b,(d->mem_total-d->mem_free)>>20,d->mem_total>>20," MiB"));
    cfield(x,y+lh*8,"IPv4",ipv4(b,con.net.ip));
    if(extended){
        cfield(x,y+lh*9,"Disk",pair_u(b,(d->disk_total-d->disk_free)>>20,d->disk_total>>20," MiB"));
        cfield(x,y+lh*10,"Processes",value(b,con.np," active"));
    }else{
        for(int k=0;k<8;k++)draw_fill_rect(x+k*22,y+lh*10,22,lh-2,cover(C_BG,C_INK,2+k*2));
    }
    return y+12*lh;
}
static const char *tabs[]={"MAIN SHELL","SYSTEM","PROCESSES","NETWORK","HELP"};
static void panel_shell(layout_t a){
    int l=a.l,w=a.r-a.l,t=a.top,th=26;
    int masked=users_locked()||users_prompting();
    if(masked || consent_asking)con.tab=0;
    fb_clip(l,0,w,a.end);
    draw_fill_rect(l,0,w,a.end,C_BG);
    ct_bar(l,4,w,"TERMINAL","F12  DESKTOP");
    draw_rect(l,t,w,a.end-t,C_MUTE);
    draw_fill_rect(l+1,t+th,w-2,1,C_MUTE);
    for(int i=0;i<5;i++){
        int x=l+w*i/5,r=l+w*(i+1)/5;
        if(i==con.tab)for(int k=1;k<th;k++){
            int off=k/2;
            int left=x+(i?off-6:1),right=r+(i<4?off-6:-1);
            draw_fill_rect(left,t+k,right-left,1,C_INK);
        }
        if(i)seg(x-6,t+1,x+6,t+th-1,C_MUTE);
        int f=w/5<96?6:8;
        centered((x+r)/2,t+th/2-f,i==con.tab?C_BG:C_INK,f,tabs[i]);
    }
    int x=l+13,y=t+th+11,lh=18,bottom=a.end-12;
    int font=w<460?6:8;if(font==6)lh=14;
    char b[64];
    fb_clip(l+1,t+th+1,w-2,a.end-t-th-2);
    if(!con.tab) {
        int last=terminal_screen_last();
        if(!masked&&!con.entered&&last<5&&bottom-y>(last+15)*lh&&w>460){
            ct(x,y,C_INK,8,"Proxima OS   /   Native kernel console");
            y=report(x,y+lh*2,w,lh,0);
        }
        int rows=cmax(1,(bottom-y)/lh);
        int first=cmax(0,last-rows+1);
        for(int i=first;i<=last;i++,y+=lh){
            const char *s=terminal_screen_row(i);
            ct(x,y,i==last?C_HI:C_INK,font,s);
            if(i==last)draw_fill_rect(x+ct_width(font,s)+1,y+1,font,2*font-2,C_INK);
        }
    }else if(con.tab==1)report(x,y,w,lh,1);
    else if(con.tab==2){
        ct(x,y,C_INK,8,"PID      PROCESS            CORE     CPU      STATE");y+=lh*2;
        if(!con.np)ct(x,y,C_MUTE,8,"No user processes running.");
        for(int k=0;k<con.np&&y+lh<=bottom;k++,y+=lh){
            px_desk_proc_t *p=con.proc+k;
            ct(x,y,C_INK,8,value(b,p->pid,""));ct(x+72,y,C_HI,8,p->name);
            ct(x+216,y,C_INK,8,p->cpu<0?"-":value(b,p->cpu,""));
            ct(x+288,y,C_INK,8,value(b,p->usage,"%"));
            ct(x+360,y,C_INK,8,p->state==1?"RUNNING":p->state==2?"WAITING":"READY");
        }
    }else if(con.tab==3){
        net_info_t *n=&con.net;
        ct(x,y,C_HI,8,"ETHERNET    /    IPv4");
        cfield(x,y+lh*2,"DHCP",n->dhcp_done?"Bound":"No lease");
        cfield(x,y+lh*3,"Address",ipv4(b,n->ip));
        cfield(x,y+lh*4,"Gateway",ipv4(b,n->gw));
        cfield(x,y+lh*5,"Mask",ipv4(b,n->mask));
        cfield(x,y+lh*6,"DNS",ipv4(b,n->dns));
        cfield(x,y+lh*8,"Received",value(b,n->rx," packets"));
        cfield(x,y+lh*9,"Sent",value(b,n->tx," packets"));
    }else{
        static const char *help[]={"KERNEL CONSOLE","",
          "F12           Start the desktop or return to this console",
          "Tab           Complete a command",
          "?             List shell commands",
          "? NAME        Read the command help",
          "ls            List the current directory",
          "cd DIR        Change directory",
          "pwd           Show the current path",
          "ps            List programs and processors",
          "net           Show network configuration","",
          "Click a folder to open it. Files insert a name only.",
          "Typing returns to the main shell."};
        for(unsigned i=0;i<sizeof(help)/sizeof(*help);i++,y+=lh)ct(x,y,i?C_INK:C_HI,font,help[i]);
    }
    fb_clip_none();
}

enum { FILE_MAX=96 };
static struct {
    char cwd[FS_PATH_MAX];
    struct file_item { char name[80]; int folder,safe; } items[FILE_MAX];
    int n,page,ok,loaded;
} files;

static int collect_dir(const char *name,int len,const fat32_dirent_t *d,uint32_t slot,void *ctx){
    (void)slot;(void)ctx;
    if(!name){files.n=0;return 0;}
    if(files.n>=FILE_MAX)return 1;
    struct file_item *it=files.items+files.n++;
    it->folder=!!(d->attr&0x10);
    it->safe=len>0 && len<80 && name[0]!='-';
    int n=cmin(len,79);
    for(int i=0;i<n;i++){
        char c=name[i];
        if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||
            c=='_'||c=='-'||c=='.'||c==' '))it->safe=0;
        it->name[i]=c;
    }
    it->name[n]=0;
    return 0;
}
static void get_directory(void){
    if(users_locked() || users_prompting() || !fat32_up_late()){
        if(files.loaded)memset(&files,0,sizeof(files));
        return;
    }
    const char *path=terminal_directory();
    int changed=mystrcmp(path,files.cwd);
    if(!changed && !con.refresh && files.loaded)return;
    if(changed)files.page=0;
    con.refresh=0;files.n=0;files.ok=0;
    add_s(files.cwd,path);
    fat32_info_t dir;
    if(fat32_lookup(path,&dir,0)==FSE_OK && (dir.attr&0x10))
        files.ok=fat32_list_dir(dir.cluster,0,collect_dir,NULL,NULL)==FSE_OK;
    if(!files.ok)files.n=0;
    files.loaded=files.ok;
}
static void file_symbol(int x,int y,int f,uint32_t color){
    if(f) {
        draw_fill_rect(x-14,y-9,12,5,color);
        draw_fill_rect(x-14,y-6,28,16,color);
        draw_fill_rect(x-13,y+10,26,1,color);
        draw_fill_rect(x-13,y-10,9,1,color);
    }else {
        draw_fill_rect(x-9,y-11,18,23,color);
        for(int i=0;i<7;i++)draw_fill_rect(x+2+i,y-11,7-i,i+1,C_BG);
        draw_fill_rect(x+2,y-5,6,1,C_BG);
        draw_fill_rect(x+2,y-11,1,7,C_BG);
    }
}
static void file_action(int index){
    if(!files.loaded||users_locked()||users_prompting()||consent_asking||px_dev_focus)return;
    int parent=index<0;
    if(parent&&terminal_at_home())return;
    if(!parent&&(index>=files.n||!files.items[index].safe))return;
    int folder=parent||files.items[index].folder;
    const char *name=parent?"..":files.items[index].name;
    int len=clen(terminal_line());
    if(folder&&len)return;
    if(len+clen(name)+2>120)return;
    // Insert only quoted, allow-listed names. Files never run on a click.
    char text[96],*p=text;
    if(folder)p=add_s(p,"cd ");
    p=add_s(p,"\"");p=add_s(p,name);p=add_s(p,"\"");
    if(folder)add_s(p,"\n");
    for(char *s=text;*s;s++)handle_key_route(*s);
}
static void panel_files(layout_t a,int click){
    int x=8,w=a.kx-22,y=a.base,end=a.h-12;
    int cols=cmin(10,w/68),rows=cmin(4,(end-y-36)/48);
    int up=files.loaded&&!terminal_at_home(),page_size=rows*cols;
    if(page_size<=0)return;
    int pages=cmax(1,(files.n+up+page_size-1)/page_size);
    if(files.page>=pages)files.page=0;
    int cw=w/cols,rh=(end-y-36)/rows;
    int mx=mouse_x-x,my=mouse_y-y-20;
    if(click){
        if(mouse_y>=y && mouse_y<y+17 && mx>=w-115 && mx<w){
            if(mx<w-78)files.page=(files.page+pages-1)%pages;
            else if(mx>=w-36)files.page=(files.page+1)%pages;
            else con.refresh=1;
        }else if(my>=0 && my<rh*rows && mx>=0 && mx<cw*cols)
            file_action(files.page*page_size+my/rh*cols+mx/cw-up);
        return;
    }
    fb_clip(x,y,w,end-y+3);
    char b[80];
    ct_bar(x,y,w,"FILESYSTEM","");
    int room=(w-222)/6;
    const char *dir=files.loaded?files.cwd:"";
    if(clen(dir)>room)dir+=clen(dir)-room;
    ct(x+91,y,C_HI,6,dir);
    right_text(x+w-95,y,C_INK,6,"<");
    centered(x+w-58,y,C_INK,6,pair_u(b,files.page+1,pages,""));
    right_text(x+w-12,y,C_INK,6,">");
    if(!files.ok)ct(x+5,y+38,C_MUTE,6,users_locked()||users_prompting()?"SESSION LOCKED":"WAITING FOR VOLUME");
    for(int i=0;i<page_size;i++){
        int n=files.page*page_size+i-up;
        if(n>=files.n)break;
        int cx=x+(i%cols)*cw+cw/2,cy=y+20+(i/cols)*rh+rh/2-7;
        int hover=mx>=0 && mx<cw*cols && my>=0 && my<rows*rh && (mx/cw)==i%cols && my/rh==i/cols;
        uint32_t color=hover?C_HI:n<0||files.items[n].safe?C_INK:C_MUTE;
        file_symbol(cx,cy,n<0||files.items[n].folder,color);
        const char *name=n<0?"Go up":files.items[n].name;
        int limit=cmin(75,(cw-5)/6);
        if(clen(name)>limit){memcpy(b,name,limit-2);add_s(b+limit-2,"..");name=b;}
        centered(cx,cy+14,color,6,name);
    }
    uint64_t total=con.sys.disk_total,used=total-con.sys.disk_free;
    if(total) {
        int pc=used*100/total;
        ct(x+2,end-11,C_INK,6,"MOUNT  /");
        ct(x+71,end-11,C_INK,6,value(b,pc,"% USED"));
        draw_fill_rect(x+145,end-8,w-150,6,C_LINE);
        draw_fill_rect(x+145,end-8,(w-150)*pc/100,6,C_INK);
    }
    fb_clip_none();
}
