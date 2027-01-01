// A single-tab browser. The guest owns the chrome, event queue and TCP
// connection. tools/proxima-web.cjs runs the web engine in a fresh context.
#include "desk.h"
#include <stdio.h>
#include <string.h>
#ifndef DESK_HOST
#include <pthread.h>
#endif

enum { FRAME, GO, BACK, NEXT, RELOAD, CLICK, SCROLL, KEYS, CLOSE };
enum { TOP=48, FOOT=30, MAX_URL=2048, QUEUE=16 };
typedef struct {
    uint32_t magic, op, width, height;
    int32_t x, y;
    uint32_t len;
    char input[MAX_URL];
} request_t;
_Static_assert(offsetof(request_t, input)==28, "PXW1 header");
typedef struct {
    unsigned epoch;
    int error;
    char url[MAX_URL];
    plutovg_surface_t* image;
} response_t;

static request_t job, queue[QUEUE];
static response_t result;
static int started, head, count, editing=1, selected, active, failure, refresh;
static volatile int state; // 0 idle, 1 worker owns job and result, 2 UI owns result
static unsigned generation;
static uint64_t due;
static char address[MAX_URL], current[MAX_URL];
static plutovg_surface_t* picture;

#ifndef DESK_HOST
static long connection = -1;
static int receive(void* dst, size_t size) {
    size_t done=0;
    while (done<size) {
        long n=px_tcp_recv(connection,(char*)dst+done,size-done,18000);
        if (n<=0) return 0;
        done+=n;
    }
    return 1;
}
static int exchange(void) {
    static unsigned char jpg[2*1024*1024];
    uint32_t h[4];
    if (connection<0) connection=px_tcp_connect(0x0a000264,9009,3500);
    if (connection<0) return 6;
    long size=28+job.len;
    if (px_tcp_send(connection,&job,size)!=size || !receive(h,sizeof h)) return 6;
    if (h[0]!=0x31525850 || h[2]>=MAX_URL || h[3]>sizeof jpg) return 6;
    if (!receive(result.url,h[2]) || !receive(jpg,h[3])) return 6;
    result.url[h[2]]=0;
    if (h[1]) return h[1]<=5 ? (int)h[1] : 3;
    if (job.op==CLOSE) return 0;
    if (!h[3]) return 3;
    result.image=plutovg_surface_load_from_image_data(jpg,h[3]);
    if (!result.image || plutovg_surface_get_width(result.image)!=(int)job.width ||
        plutovg_surface_get_height(result.image)!=(int)job.height) return 3;
    return 0;
}
static void* worker(void* unused) {
    (void)unused;
    for (;;) {
        int s=__atomic_load_n(&state,__ATOMIC_ACQUIRE);
        if (s!=1) { px_futex_wait(&state,s,0); continue; }
        result.error=exchange();
        if (result.error==6 && connection>=0) {
            px_tcp_close(connection);
            connection=-1;
        }
        __atomic_store_n(&state,2,__ATOMIC_RELEASE);
    }
    return NULL;
}
#endif

static void clear_picture(void) {
    if (picture) plutovg_surface_destroy(picture);
    picture=NULL;
}
static void consume(void) {
    if (result.epoch==generation && job.op!=CLOSE) {
        if (result.error==4) { refresh=1; due=now_ms()+180; }
        else if (result.error) {
            failure=result.error;
            refresh=count=0;
            editing=selected=1;
            clear_picture();
        } else {
            clear_picture();
            picture=result.image;
            result.image=NULL;
            failure=0;
            strcpy(current,result.url);
            if (!editing) strcpy(address,current);
            if (job.op!=FRAME) refresh=(job.op==SCROLL ? 0 : 2);
            due=now_ms()+(refresh==2 ? 380 : 1150);
        }
    }
    if (result.image) plutovg_surface_destroy(result.image);
    result.image=NULL;
    __atomic_store_n(&state,0,__ATOMIC_RELEASE);
}
static void dispatch(int w,int h) {
    if (!count || __atomic_load_n(&state,__ATOMIC_ACQUIRE)!=0) return;
    job=queue[head];
    job.width=w; job.height=h;
    head=(head+1)%QUEUE; count--;
    result.epoch=generation;
#ifndef DESK_HOST
    if (!started) {
        pthread_t thread;
        if (pthread_create(&thread,NULL,worker,NULL)) { failure=7; return; }
        started=1;
    }
    __atomic_store_n(&state,1,__ATOMIC_RELEASE);
    px_futex_wake(&state,1);
#else
    failure=6;
#endif
}
static void enqueue(unsigned op,int x,int y,const char* arg) {
    if (count==QUEUE) return;
    request_t* q=&queue[(head+count++)%QUEUE];
    q->magic=0x31575850;
    q->op=op; q->x=x; q->y=y;
    q->len=arg ? (uint32_t)strlen(arg) : 0;
    if (q->len) memcpy(q->input,arg,q->len);
}
static void visit(const char* target) {
    if (!*target) return;
    generation++;
    if (target!=address) snprintf(address,sizeof address,"%s",target);
    editing=selected=refresh=failure=count=0;
    active=1;
    clear_picture();
    enqueue(GO,0,0,address);
}
void browser_close(void) {
    generation++;
    clear_picture();
    head=count=active=selected=failure=refresh=0;
    editing=1;
    memset(address,0,sizeof address);
    memset(current,0,sizeof current);
    memset(queue,0,sizeof queue);
    if (started) enqueue(CLOSE,0,0,NULL);
}
int browser_pump(rect_t b,int visible) {
    int changed=0;
    if (__atomic_load_n(&state,__ATOMIC_ACQUIRE)==2) { consume(); changed=1; }
    int w=b.w,h=b.h-TOP-FOOT;
    if (visible && active && picture && !failure && !count && !__atomic_load_n(&state,__ATOMIC_ACQUIRE)) {
        int resized=plutovg_surface_get_width(picture)!=w || plutovg_surface_get_height(picture)!=h;
        if (resized || (refresh && now_ms()>=due)) {
            if (refresh) refresh--;
            enqueue(FRAME,0,0,NULL);
        }
    }
    if (count && !__atomic_load_n(&state,__ATOMIC_ACQUIRE)) { dispatch(w,h); changed=1; }
    if (changed && visible) damage(b);
    return count || __atomic_load_n(&state,__ATOMIC_ACQUIRE) || (visible && refresh);
}

static const char* sites[][2]={{"Wikipedia","https://www.wikipedia.org/"},{"GitHub","https://github.com/"},{"Example","https://example.org/"}};
static rect_t shortcut(rect_t b,int i) {
    int w=b.w>540 ? 144 : (b.w-46)/3;
    return R(b.x+b.w/2-(w*3+20)/2+(w+10)*i,b.y+TOP+(b.h-TOP-FOOT)/2+25,w,38);
}
static const char* errors[]={"","Page unavailable. Check the address or connection.",
    "Only public HTTP and HTTPS pages are supported.","The page could not be displayed.",
    "The page changed. Try reloading.","Could not start Google Chrome.",
    "Start Proxima with the browser launcher.","Could not start the network thread."};

void browser_draw(rect_t b) {
    int x=b.x,y=b.y,r=x+b.w;
    rect_t view=R(x,y+TOP,b.w,b.h-TOP-FOOT);
    fill_rect(b,T.surface);
    fill_rect(R(x,y,b.w,TOP),T.titlebar);
    line_h(x,y+TOP-1,b.w,T.hairline_soft);
    const char* icons[]={"chevron-l","chevron-r","reload","globe"};
    for (int i=0;i<4;i++)
        icon(icons[i],x+12+31*i,y+15,18,2,active || i==3 ? T.text : T.faint);
    int ax=x+132, aw=b.w-184;
    fill_rrect(ax,y+8,aw,32,16,T.surface2);
    if (editing) hairline_rrect(ax,y+8,aw,32,16,T.accent);
    icon("search",ax+10,y+16,15,2,T.muted);
    char label[MAX_URL+4];
    const char* show=address;
    int limit=aw-47;
    if (editing && !selected) {
        size_t n=strlen(show);
        if (n>120) show+=n-120;
        while (*show && text_w(F_REG,13,show)>limit) show++;
        snprintf(label,sizeof label,"%s|",show);
    } else text_fit(F_REG,13,show,limit,label,sizeof label);
    if (selected && *address) fill_rrect(ax+29,y+13,text_w(F_REG,13,label)+5,22,4,T.accent_soft);
    text(F_REG,13,ax+32,y+16,*address ? T.text : T.muted, *address ? label : (aw>230 ? "Search or enter a web address" : "Search"));
    fill_rrect(r-46,y+9,38,30,15,T.accent);
    text_c(F_SEMI,13,r-27,y+16,HEX(0xffffff),"Go");
    clip_push(view);
    if (picture) {
        blit_surface(picture,view.x,view.y);
    } else {
        int cx=x+b.w/2, cy=view.y+view.h/2;
        if (view.h>=200) app_icon(A_BROWSER,cx-29,cy-98,58,-1);
        text_c(F_SEMI,21,cx,cy-32,T.text, failure ? "Can't open page" : active ? "Loading..." : "Chrome Browser");
        const char* hint=failure ? errors[failure] : active ? "Connecting through the host" : "Type an address or search with Google";
        text_fit(F_REG,13,hint,b.w-24,label,sizeof label);
        text_c(F_REG,13,cx,cy-2,T.muted,label);
        if ((!active || failure) && view.h>=136) for (int i=0;i<3;i++) {
            rect_t a=shortcut(b,i);
            fill_rrect(a.x,a.y,a.w,a.h,11,T.surface2);
            hairline_rrect(a.x,a.y,a.w,a.h,11,T.hairline_soft);
            text_c(F_MED,13,a.x+a.w/2,a.y+11,T.text,sites[i][0]);
        }
    }
    clip_pop();
    int foot=y+b.h-FOOT;
    fill_rect(R(x,foot,b.w,FOOT),T.titlebar);
    line_h(x,foot,b.w,T.hairline_soft);
    icon("network",x+12,foot+7,16,2,si.net_up ? T.accent : T.faint);
    const char* status=!si.net_up ? "Waiting for DHCP" : active && !failure && !picture ? "Connecting..." :
        b.w>=500 ? "Shared network    /    Google Chrome on host" : "Host Chrome";
    text(F_MED,12,x+35,foot+8,T.muted,status);
    const char* buttons[]={"Update","Up","Down"};
    for (int i=0;i<3;i++) text_c(F_MED,12,r-156+i*60,foot+8,picture?T.accent:T.faint,buttons[i]);
}

int browser_click(rect_t b,int x,int y) {
    int dx=x-b.x,dy=y-b.y;
    if (dy<TOP) {
        if (dx>=b.w-50) visit(address);
        else if (dx>=130) { editing=1; selected=address[0]!=0; }
        else if (dx>=101) browser_close();
        else if (active) {
            if (failure && dx>=69) visit(address);
            else {
                editing=selected=0;
                enqueue(dx<38 ? BACK : dx<69 ? NEXT : RELOAD,0,0,NULL);
            }
        }
    } else if (dy>=b.h-FOOT) {
        if (picture && dx>=b.w-186) {
            int area=dx-(b.w-186);
            enqueue(area<60 ? FRAME : SCROLL,0,(area<120 ? -1 : 1)*(b.h-TOP-FOOT)*3/4,NULL);
        }
    } else if (!active || failure) {
        for (int i=0;i<3;i++) if (in_rect(shortcut(b,i),x,y)) visit(sites[i][1]);
    } else if (picture) {
        editing=selected=0;
        strcpy(address,current);
        enqueue(CLICK,dx,dy-TOP,NULL);
    }
    return 1;
}

int browser_key(char c) {
    unsigned k=(unsigned char)c;
    if(k==PXK_CTRL_L || k==PXK_CTRL_A) {editing=selected=1;return 1;}
    if(k==PXK_CTRL_C) {desk_copy(address,(int)strlen(address));return 1;}
    if(k==PXK_CTRL_V) {
        const char* s=desk_paste();
        if(!*s || strlen(s)>=sizeof address) return 1;
        for(const unsigned char* p=(const unsigned char*)s;*p;p++) if(*p<32 || *p>=127) return 1;
        strcpy(address,s); editing=1; selected=0;
        return 1;
    }
    if(k==27) {editing=selected=0; strcpy(address,current); return 1;}
    if(k==PXK_PAGE_UP || k==PXK_PAGE_DOWN || k==PXK_UP || k==PXK_DOWN) {
        if(picture) enqueue(SCROLL,0,(k==PXK_PAGE_UP || k==PXK_UP?-1:1)*(k==PXK_UP||k==PXK_DOWN?85:380),NULL);
        return 1;
    }
    if(k>=127) return 0;
    if (editing || failure || !active) {
        if (c=='\n') { visit(address); return 1; }
        if (c=='\t') return 1;
        if (selected) { selected=0; address[0]=0; }
        size_t n=strlen(address);
        if (c=='\b') { if(n) address[n-1]=0; }
        else if (c>=32 && n+1<sizeof address) { address[n]=c; address[n+1]=0; }
    } else if (picture) {
        if (count) {
            request_t* last=&queue[(head+count-1)%QUEUE];
            if (last->op==KEYS && last->len<MAX_URL-1) { last->input[last->len++]=c; return 1; }
        }
        char key[2]={c,0};
        enqueue(KEYS,0,0,key);
    }
    return 1;
}
