// Proxima's YouTube queue. Only user actions request an official video
// player window. Background sync transfers IDs and display metadata only.
#include "desk.h"
#include <string.h>
#include <stdio.h>
#ifndef DESK_HOST
#include <pthread.h>
#endif

typedef struct { char id[12], title[240]; uint32_t flags; } video_t;
_Static_assert(sizeof(video_t)==256,"YouTube list records");
enum { VIDEOS=100, MAX_INPUT=1000 };
static struct {
    uint32_t magic,len;
    char msg[1025];
} request;
static struct {
    int status;
    uint32_t count;
    video_t list[VIDEOS];
} reply;
static video_t list[VIDEOS];
static unsigned count;
static int initialized, favorites, first, state, selected=-1;
static char input[MAX_INPUT+1], pending[1025], notice[140];
static char confirm[12];
static int queued,edit,mark;
static uint64_t next_sync,notice_until;

#ifndef DESK_HOST
static long connection=-1;
static int receive_all(void* buffer,int size) {
    char* p=buffer;
    while(size) {
        long n=px_tcp_recv(connection,p,size,12000);
        if(n<=0) return 0;
        size-=n; p+=n;
    }
    return 1;
}
static int exchange(void) {
    if(connection<0) connection=px_tcp_connect(0x0a000266,9011,2200);
    if(connection<0) return -1;
    long len=8+request.len;
    uint32_t h[2];
    if(px_tcp_send(connection,&request,len)!=len || !receive_all(h,8) || h[0]!=0x31525950 || h[1]>5) return -1;
    if(h[1]==5) {
        if(!receive_all(&reply.count,4) || reply.count>VIDEOS ||
           !receive_all(reply.list,reply.count*sizeof(video_t))) return -1;
        for(unsigned i=0;i<reply.count;i++) {
            video_t* v=reply.list+i;
            v->id[11]=v->title[239]=0;
            if(strlen(v->id)!=11 || strspn(v->id,"_-0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ")!=11) return -1;
        }
    }
    return h[1];
}
static void* worker(void* arg) {
    (void)arg;
    for(;;) {
        int s=__atomic_load_n(&state,__ATOMIC_ACQUIRE);
        if(s!=1) { px_futex_wait(&state,s,0); continue; }
        reply.status=exchange();
        if(reply.status<0 && connection>=0) {
            px_tcp_close(connection); connection=-1;
        }
        __atomic_store_n(&state,2,__ATOMIC_RELEASE);
    }
    return NULL;
}
#endif
static void message(const char* s) {
    snprintf(notice,sizeof notice,"%s",s);
    notice_until=now_ms()+4700;
}
void video_enter(int stars) {
    first=0; favorites=stars; edit=1; confirm[0]=0;
    next_sync=0; notice[0]=0;
#ifndef DESK_HOST
    if (!initialized) {
        pthread_t tid;
        if (!pthread_create(&tid,NULL,worker,NULL)) {
            pthread_detach(tid);
            initialized=1;
        }
    }
#endif
}
static void send_action(const char* action,const char* text) {
    if(!initialized) { message("Start with Run.cmd to connect to Chrome."); return; }
    if(!*action && *text=='@') { message("Enter a YouTube link or a search term."); return; }
    if(*action && !*text) { message("Enter a video ID or YouTube link to add it."); return; }
    if(queued) { message("Please wait for your last change."); return; }
    snprintf(pending,sizeof pending,"%s%s",action,text);
    queued=1; mark=edit=0;
    message(*action?"Updating your queue…":"Opening Chrome…");
}
int video_pump(rect_t b,int visible) {
#ifndef DESK_HOST
    if(!initialized) return 0;
    uint64_t now=now_ms();
    int update=0;
    if(__atomic_load_n(&state,__ATOMIC_ACQUIRE)==2) {
        int s=reply.status;
        if(s==5) {
            if(count!=reply.count || memcmp(list,reply.list,count*sizeof(video_t))) {
                count=reply.count;
                memcpy(list,reply.list,count*sizeof(video_t));
                selected=-1;
                for(unsigned i=0;i<count;i++) if(list[i].flags&2) selected=i;
                update=1;
            }
            next_sync=now+2300;
        } else {
            if (s==0 || s==1) {
                if(!s && player_playing()) player_toggle();
                message(s?"YouTube search opened in Chrome.":"Player opened in Chrome. Press play there.");
            } else if(s==2) message(count>=VIDEOS?"Queue is full. Remove a video first.":"Enter a YouTube link or video ID.");
            else if(s==3) message(*request.msg=='@'?"Couldn't save your queue.":"Couldn't open Chrome. Check the launcher.");
            else if(s==4) {
                if(!strncmp(request.msg,"@add ",5)) { favorites=0; first=0; message("Saved in your queue."); }
                else if(!strncmp(request.msg,"@remove ",8)) message("Removed from your queue.");
                else if(!strncmp(request.msg,"@star ",6)) message("Favorites updated.");
                else message("Order saved.");
            }
            else message("YouTube is offline. Start Proxima with Run.cmd.");
            if((s==4 && !strncmp(request.msg,"@add ",5) && !strcmp(request.msg+5,input)) ||
               (s==0 && !strcmp(request.msg,input))) input[0]=0;
            update=1; next_sync=s<0?now+10000:0;
        }
        __atomic_store_n(&state,0,__ATOMIC_RELEASE);
    }
    if(!__atomic_load_n(&state,__ATOMIC_ACQUIRE) && (queued || (visible && now>=next_sync))) {
        request.magic=0x31545950;
        snprintf(request.msg,sizeof request.msg,"%s",queued?pending:"@list");
        request.len=strlen(request.msg);
        queued=0;
        __atomic_store_n(&state,1,__ATOMIC_RELEASE);
        px_futex_wake(&state,1);
    }
    if(*notice && now>=notice_until) { notice[0]=0; confirm[0]=0; update=1; }
    if(visible && update) damage(b);
    return queued || __atomic_load_n(&state,__ATOMIC_ACQUIRE)!=0;
#else
    (void)b; (void)visible;
    return 0;
#endif
}

typedef struct {
    rect_t hero,player,input,add,open,tabs,rows;
    int n,ids[VIDEOS],per,rh,actions;
} view_t;
static view_t arrange(rect_t b) {
    view_t v={0};
    int right=b.x+b.w,h=b.h>=408 && b.w>=476?152:b.h>=310?68:42;
    v.hero=R(b.x,b.y,b.w,h);
    v.player=h==152?R(b.x+24,b.y+98,136,34):R(right-128,b.y+(h-32)/2,128,32);
    int y=b.y+h+(h>68?19:8);
    int save=b.w>=500?94:38;
    v.add=R(right-save,y,save,38);
    v.input=R(b.x,y,b.w-save-9,38);
    v.open=R(v.input.x+v.input.w-37,y+4,31,30);
    v.tabs=R(b.x,y+51,191,30);
    v.rows=R(b.x,v.tabs.y+41,b.w,0);
    v.rows.h=b.y+b.h-v.rows.y;
    v.rh=v.rows.h>=220?53:42;
    v.per=v.rows.h/v.rh;
    v.actions=!favorites && count>1 && b.w>=398;
    for(unsigned i=0;i<count;i++) if(!favorites || (list[i].flags&1)) v.ids[v.n++]=i;
    if(v.per>0 && first>=v.n) first=(v.n?v.n-1:0)/v.per*v.per;
    return v;
}
static col_t tint(void) { return P.theme?HEX(0xc11d42):HEX(0xff607d); }

// The printed sleeve and the grooves remain vector artwork at any window size.
static void sleeve(int x,int y) {
    int cx=x+127,cy=y+62;
    grad_rrect(cx-61,cy-61,122,122,61,HEX(0x4a3844),HEX(0x0d0b14),105);
    fill_circle(cx,cy,59,HEX(0x110f18));
    grad_rrect(cx-57,cy-57,114,114,57,HEX(0x625363),HEX(0x111018),144);
    for (int r=24;r<59;r+=3) stroke_circle(cx,cy,r,1,RGBA(0,0,0,97));
    stroke_circle(cx,cy,58,1,RGBA(255,228,228,88));
    fill_circle(cx,cy,22,HEX(0xfd5965));
    fill_circle(cx,cy,3,HEX(0x271421));
    fill_rrect(x+3,y+4,124,124,9,RGBA(33,9,23,71));
    grad_rrect(x,y,124,124,9,HEX(0xffac74),HEX(0xe02d64),165);
    // A setting sun and a river of reflected light.
    fill_circle(x+76,y+50,28,HEX(0xffedcf));
    clip_push(R(x,y+56,124,68));
    grad_rrect(x,y+43,124,81,9,HEX(0xfb665d),HEX(0x4b143e),176);
    for(int i=0;i<15;i++) {
        int half=29-i*2;
        fill_rrect(x+76-half+(i*11%7)-3,y+57+i*3,half*2,1.6f,.8f,RGBA(255,228,187,220-i*12));
    }
    clip_pop();
    for(int i=0;i<11;i++) {
        int h=3+((i*7)%15);
        fill_rrect(x+12+3*i,y+104-h/2,1.6f,h,.8f,RGBA(255,251,237,207));
    }
    hairline_rrect(x,y,124,124,9,RGBA(255,255,255,91));
}
static void video_banner(view_t v) {
    rect_t r=v.hero,p=v.player;
    int large=r.h==152;
    if(large) {
        grad_rrect(r.x,r.y,r.w,r.h,17,HEX(0x341a38),HEX(0xaf374f),109);
        grad_rrect(r.x,r.y,r.w,r.h,17,RGBA(255,139,93,125),RGBA(118,24,95,0),236);
        if(r.w>=555) sleeve(r.x+r.w-228,r.y+14);
        hairline_rrect(r.x,r.y,r.w,r.h,17,RGBA(255,242,223,43));
        text_ls(F_BOLD,31,r.x+23,r.y+19,HEX(0xffffff),"YouTube",-.85f);
        text(F_MED,13,r.x+25,r.y+62,HEX(0xffe3e4),"Paste a link or search in Korean in Chrome.");
    } else {
        text_ls(F_BOLD,23,r.x,r.y+(r.h-30)/2,T.text,"YouTube",-.6f);
    }
    fill_rrect(p.x,p.y,p.w,p.h,17,large?HEX(0xfff8f8):HEX(0xdc234c));
    col_t ink=large?HEX(0x4e1934):HEX(0xffffff);
    text(F_SEMI,13,p.x+17,p.y+8,ink,"Open Player");
    icon("launch",p.x+p.w-32,p.y+9,15,2,ink);
}

void video_draw(rect_t b) {
    view_t v=arrange(b);
    int x=b.x,right=x+b.w;
    col_t pink=tint();
    video_banner(v);
    rect_t q=v.input;
    fill_rrect(q.x,q.y,q.w,q.h,12,T.surface2);
    stroke_rrect(q.x,q.y,q.w,q.h,12,1,edit?with_alpha(pink,.85f):T.hairline);
    icon("search",q.x+12,q.y+10,18,2,T.muted);
    char cut[1056];
    if(!*input) {
        text_fit(F_REG,14,"Search YouTube or enter a link",q.w-82,cut,sizeof cut);
        text(F_REG,14,q.x+38,q.y+10,T.muted,cut);
    } else {
        const char* p=input;
        int n=strlen(p);
        if(n>120) p+=n-120;
        while(*p && text_w(F_REG,14,p)>q.w-111) p++;
        if(mark) fill_rrect(q.x+37,q.y+8,text_w(F_REG,14,p)+2,21,3,T.accent_soft);
        float w=text(F_REG,14,q.x+38,q.y+10,T.text,p);
        if(edit && !mark) line_v(q.x+38+(int)w,q.y+10,17,pink);
        icon("x",v.open.x-24,q.y+10,17,2,T.muted);
    }
    fill_rrect(v.open.x,v.open.y,31,30,9,*input?HEX(0xe92b52):with_alpha(T.text,.065f));
    icon("chevron-r",v.open.x+6,v.open.y+5,19,2.4f,*input?HEX(0xffffff):T.muted);
    rect_t a=v.add;
    fill_rrect(a.x,a.y,a.w,38,12,with_alpha(pink,.12f));
    icon("plus",a.x+(a.w>40?15:10),a.y+10,18,2.1f,pink);
    if(a.w>40) text(F_SEMI,14,a.x+39,a.y+10,pink,"Save");
    rect_t t=v.tabs;
    fill_rrect(x,t.y,t.w,30,10,T.surface2);
    fill_rrect(x+2+94*favorites,t.y+2,93,26,8,with_alpha(T.text,.12f));
    text_c(F_SEMI,13,x+48,t.y+7,favorites?T.muted:T.text,"Queue");
    text_c(F_SEMI,13,x+142,t.y+7,favorites?T.text:T.muted,"Favorites");
    int pages=v.per>0 && v.n>v.per;
    if(pages) {
        icon("chevron-l",right-65,t.y+5,20,2,first?T.text:T.faint);
        icon("chevron-r",right-26,t.y+5,20,2,first+v.per<v.n?T.text:T.faint);
    }
    int space=b.w-207-(pages?79:0);
    if(space>18) {
        if(*notice) text_fit(F_MED,12,notice,space,cut,sizeof cut);
        else if(pages) snprintf(cut,sizeof cut,"%d / %d",first/v.per+1,(v.n+v.per-1)/v.per);
        else snprintf(cut,sizeof cut,"%d %s",v.n,v.n==1?"video":"videos");
        text_r(F_MED,12,right-(pages?79:2),t.y+8,*notice?pink:T.muted,cut);
    }
    if(!v.n) {
        int cx=x+b.w/2,cy=v.rows.y+v.rows.h/2;
        if(v.rows.h>=120) {
            fill_circle(cx,cy-32,22,with_alpha(pink,.12f));
            icon(favorites?"star":"music",cx-11,cy-43,22,1.8f,pink);
        }
        if(v.rows.h>48) {
            text_c(F_SEMI,17,cx,cy-3,T.text,favorites?"No favorites yet":"Start your queue");
            text_fit(F_REG,13,favorites?"Star a video to find it here.":"Enter a video link, then click Save.",b.w-10,cut,sizeof cut);
            text_c(F_REG,13,cx,cy+23,T.muted,cut);
        }
        return;
    }
    for(int k=0;k<v.per && k+first<v.n;k++) {
        int i=v.ids[k+first],top=v.rows.y+v.rh*k,cy=top+v.rh/2;
        video_t* item=&list[i];
        int on=i==selected,remove=!strcmp(confirm,item->id);
        if(on) fill_rrect(x,top,b.w,v.rh-2,11,with_alpha(pink,.105f));
        else if(k) line_h(x+10,top,b.w-20,T.hairline_soft);
        int art=v.rh>=50?36:30;
        fill_rrect(x+8,cy-art/2,art,art,8,on?HEX(0xe92b52):with_alpha(T.text,.082f));
        icon("play",x+8+(art-20)/2,cy-10,20,2,on?HEX(0xffffff):T.muted);
        int left=x+art+20;
        text_fit(F_MED,14,*item->title?item->title:item->id,right-left-(remove?140:v.actions?159:94),cut,sizeof cut);
        text(F_MED,14,left,cy-9,on?pink:T.text,cut);
        if(remove) {
            fill_rrect(right-126,cy-14,87,28,14,HEX(0xd32749));
            text_c(F_SEMI,12,right-83,cy-8,HEX(0xffffff),"Remove");
            icon("x",right-29,cy-9,18,2,T.text);
            continue;
        }
        if(v.actions) {
            icon("chevron-u",right-143,cy-10,19,2,i?T.muted:T.faint);
            icon("chevron-d",right-112,cy-10,19,2,i+1<(int)count?T.muted:T.faint);
        }
        icon((item->flags&1)?"star-on":"star",right-71,cy-10,19,1.7f,(item->flags&1)?pink:T.muted);
        icon("trash",right-30,cy-9,18,1.7f,T.muted);
    }
}
void video_click(rect_t b,int x,int y) {
    view_t v=arrange(b);
    int right=b.x+b.w;
    char armed[12]; memcpy(armed,confirm,sizeof armed);
    if(*confirm) notice[0]=0;
    confirm[0]=0;
    edit=mark=0;
    if(in_rect(v.player,x,y)) send_action("","");
    else if(in_rect(v.open,x,y)) send_action("",input);
    else if(in_rect(v.input,x,y)) {
        if(x>v.open.x-30) input[0]=0;
        edit=1; mark=1;
    } else if(in_rect(v.add,x,y)) send_action("@add ",input);
    else if(in_rect(v.tabs,x,y)) { favorites=x>=b.x+96; first=0; }
    else if(y>=v.tabs.y && y<v.tabs.y+33 && v.n>v.per) {
        if(x>=right-38 && first+v.per<v.n) first+=v.per;
        else if(x>=right-80 && x<right-38 && first) first=first<v.per?0:first-v.per;
    } else if(in_rect(v.rows,x,y)) {
        int k=(y-v.rows.y)/v.rh;
        if(k>=v.per || k+first>=v.n) return;
        int i=v.ids[k+first];
        video_t* item=&list[i];
        if(!strcmp(armed,item->id)) {
            if(x>=right-126 && x<right-39) send_action("@remove ",item->id);
        } else if(x>right-41) {
            memcpy(confirm,item->id,sizeof confirm);
            message("Remove this video?");
        } else if(x>right-84) send_action("@star ",item->id);
        else if(v.actions && x>right-118) {
            if(i+1<v.n) send_action("@down ",item->id);
        } else if(v.actions && x>right-152) {
            if(i) send_action("@up ",item->id);
        } else send_action("",item->id);
    }
}
int video_key(char c) {
    if(*confirm) { confirm[0]=0; notice[0]=0; if(c=='\n') return 1; }
    if(c=='\n') { send_action("",input); return 1; }
    if(mark) input[0]=0;
    mark=0; edit=1;
    size_t n=strlen(input);
    if(c=='\b' && n) input[n-1]=0;
    else if(c>=32 && n<MAX_INPUT) { input[n]=c; input[n+1]=0; }
    return 1;
}
