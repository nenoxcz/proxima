// Photos shares the same gallery IDs and image pipeline as Wallpaper.
// All mutable UI state is owned by the desktop thread. The worker holds
// one immutable request at a time, including a private copy of the path.
#include "desk.h"
#include <stdio.h>
#include <dirent.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#ifndef DESK_HOST
#include <pthread.h>
#endif

enum { CAMERA_FIRST=14, COUNT=20, EXTERNAL=COUNT, SIBLINGS=11, GRID=-1 };
enum { LIBRARY, CAMERA, BACKGROUNDS, STARS };
static const char* const tabs[]={"Library","Camera","Wallpapers","Favorites"};
static const int order[COUNT]={12,13,14,15,16,17,18,19,0,1,2,3,4,5,6,7,8,9,10,11};
static int initialized, tab, first, current=GRID, cover, failed, playing;
static uint32_t available, attempted;
static unsigned epoch;
static uint64_t due;
static char external[SIBLINGS][640];
static int siblings;
static unsigned folder_epoch;
static float zoom,focus_x,focus_y;
static int dragging,drag_x,drag_y;
static float anchor_x,anchor_y;
static rect_t last_body,cached;
typedef plutovg_surface_t image_t;
static image_t *thumb[COUNT+SIBLINGS], *original, *render;
static struct {
    int state, id, small, tile;
    unsigned epoch,folder;
    char path[sizeof external[0]];
    image_t *image,*preview;
} job;

static void release(image_t** p) {
    if (*p) plutovg_surface_destroy(*p);
    *p=NULL;
}
static void choose(int id) {
    ++epoch;
    release(&original);
    release(&render);
    current=id;
    zoom=0; focus_x=focus_y=.5f; dragging=0;
    failed=0;
    due=0;
    if (id==GRID) playing=0;
    if (id<EXTERNAL && siblings) {
        ++folder_epoch;
        for(int i=0;i<siblings;i++) release(&thumb[EXTERNAL+i]);
        attempted&=(1u<<COUNT)-1;
        siblings=0;
    }
}
void photos_close(void) {
    choose(GRID);
    // Gallery tiles remain cached, ~5 MB maximum for all 20.
}
static const char* path_of(int id) {
    return id>=EXTERNAL?external[id-EXTERNAL]:gallery_path(id);
}
static int path_order(const void* a,const void* b) { return strcasecmp(a,b); }
void photos_open(const char* path) {
    if (!path) return;
    choose(GRID);
    tab=LIBRARY; first=0; playing=0; cover=0;
    for (int i=0;i<COUNT;i++) {
        if (gallery_path(i) && !strcasecmp(path,gallery_path(i))) { choose(i); return; }
    }
    // For a file outside the library keep a bounded set of other pictures
    // in the same folder. Never walk subfolders or retain file handles.
    snprintf(external[0],sizeof external[0],"%s",path);
    siblings=1;
    const char* slash=strrchr(path,'/');
    if(slash && (size_t)(slash-path)<sizeof external[0]-1) {
        char dir[sizeof external[0]];
        size_t n=(size_t)(slash-path)+1;
        memcpy(dir,path,n); dir[n]=0;
        DIR* d=opendir(dir);
        if(d) {
            struct dirent* e;
            for(int seen=0;seen<300 && siblings<SIBLINGS && (e=readdir(d));seen++) {
                const char* ext=strrchr(e->d_name,'.');
                if(!ext || !strcasecmp(slash+1,e->d_name) || e->d_type==DT_DIR ||
                   (strcasecmp(ext,".jpg") && strcasecmp(ext,".jpeg") &&
                    strcasecmp(ext,".png") && strcasecmp(ext,".webp"))) continue;
                if(n+strlen(e->d_name)>=sizeof external[0]) continue;
                strcpy(external[siblings],dir); strcat(external[siblings++],e->d_name);
            }
            closedir(d);
        }
    }
    qsort(external,(size_t)siblings,sizeof external[0],path_order);
    int selected=0;
    for(int i=0;i<siblings;i++) if(!strcasecmp(path,external[i])) selected=i;
    choose(EXTERNAL+selected);
}
static void decode(void) {
    image_t* raw=wall_image_decode(job.path,job.small);
    if (raw && job.tile) {
        int w=plutovg_surface_get_width(raw),h=plutovg_surface_get_height(raw);
        float k=fminf(320.f/w,200.f/h);
        w=(int)fmaxf(1,w*k+.5f); h=(int)fmaxf(1,h*k+.5f);
        job.preview=plutovg_surface_create(w,h);
        if (job.preview) wall_resample(job.preview,R(0,0,w,h),raw,.5f);
    }
    if(job.small) release(&raw);
    job.image=raw;
    __atomic_store_n(&job.state,2,__ATOMIC_RELEASE);
}
#ifndef DESK_HOST
static void* loader(void* arg) {
    (void)arg;
    for (;;) {
        int s=__atomic_load_n(&job.state,__ATOMIC_ACQUIRE);
        if (s!=1) px_futex_wait(&job.state,s,0);
        else decode();
    }
    return NULL;
}
#endif
static void request(int id,int small) {
    job.id=id; job.small=small; job.epoch=epoch;
    job.folder=folder_epoch; job.tile=!thumb[id];
    snprintf(job.path,sizeof job.path,"%s",path_of(id));
#ifndef DESK_HOST
    static int started;
    if (!started) {
        pthread_t th;
        if (pthread_create(&th,NULL,loader,NULL)) { decode(); return; }
        pthread_detach(th);
        started=1;
    }
    __atomic_store_n(&job.state,1,__ATOMIC_RELEASE);
    px_futex_wake(&job.state,1);
#else
    decode();
#endif
}

typedef struct { int ids[COUNT], n, cols, rows, cap, dx, dy; } album_t;
static album_t album(rect_t b) {
    if (!initialized) {
        struct stat st;
        for (int i=0;i<COUNT;i++)
            if (gallery_path(i) && stat(gallery_path(i),&st)==0) available|=1u<<i;
        initialized=1;
    }
    album_t a={0};
    if(current>=EXTERNAL) {
        for(int i=0;i<siblings;i++) a.ids[a.n++]=EXTERNAL+i;
    } else for (int i=0;i<COUNT;i++) {
        int id=order[i];
        if (!(available&(1u<<id)) || (tab==CAMERA && id<CAMERA_FIRST) ||
            (tab==BACKGROUNDS && id>=CAMERA_FIRST) || (tab==STARS && !(P.photo_stars&(1u<<id)))) continue;
        a.ids[a.n++]=id;
    }
    a.cols=b.w>=770 && a.n>6?4:3;
    a.rows=b.h>=515 && a.n>6?3:2;
    a.cap=a.rows*a.cols;
    a.dx=(b.w-26)/a.cols; a.dy=(b.h-103)/a.rows;
    first=first/a.cap*a.cap;
    if (first>=a.n) first=a.n?(a.n-1)/a.cap*a.cap:0;
    return a;
}
static rect_t tile(rect_t b,album_t a,int i) {
    return R(b.x+19+i%a.cols*a.dx,b.y+65+i/a.cols*a.dy,a.dx-12,a.dy-12);
}
static int locate(album_t a) {
    for (int i=0;i<a.n;i++) if (a.ids[i]==current) return i;
    return -1;
}
static void move_by(album_t a,int step) {
    if (a.n<2) return;
    int pos=locate(a);
    int i=pos<0 ? first : (pos+step+a.n)%a.n;
    first=i/a.cap*a.cap;
    choose(a.ids[i]);
}
typedef struct { int start,n,pitch,y; rect_t area; } strip_t;
static strip_t strip(rect_t b,album_t a) {
    strip_t s={0};
    s.pitch=b.h>=475?66:55;
    s.n=(b.w-24)/s.pitch;
    if(s.n>11) s.n=11;
    if(s.n>a.n) s.n=a.n;
    if(s.n<2) { s.n=0; return s; }
    s.start=locate(a)-s.n/2;
    if(s.start<0) s.start=0;
    if(s.start+s.n>a.n) s.start=a.n-s.n;
    int h=b.h>=475?61:49;
    s.y=b.y+b.h-54-h;
    s.area=R(b.x+(b.w-s.n*s.pitch)/2,s.y,s.n*s.pitch,h);
    return s;
}
static rect_t cell(strip_t s,int i) {
    return R(s.area.x+i*s.pitch+4,s.y+9,s.pitch-8,s.area.h-18);
}
static rect_t stage(rect_t b,album_t a) {
    return R(b.x,b.y+49,b.w,b.h-103-strip(b,a).area.h);
}
static void page(album_t a,int delta) {
    int next=first+delta*a.cap;
    if (next>=0 && next<a.n) first=next;
}

int photos_pump(rect_t b,int visible) {
    int s=__atomic_load_n(&job.state,__ATOMIC_ACQUIRE);
    if (s==2) {
        if (job.tile && (job.id<EXTERNAL || job.folder==folder_epoch)) {
            thumb[job.id]=job.preview;
            attempted|=1u<<job.id;
        } else release(&job.preview);
        if (!job.small && job.epoch==epoch) {
            original=job.image;
            failed=!original;
            due=now_ms()+4000;
        } else release(&job.image);
        job.image=job.preview=NULL;
        __atomic_store_n(&job.state,0,__ATOMIC_RELEASE);
        if (visible) damage(b);
    }
    if (!visible) { due=0; dragging=0; return 0; }
    if (s==1) return 1;
    album_t a=album(b);
    if (playing && current!=GRID && (original || failed)) {
        if (!due) due=now_ms()+4000;
        if (now_ms()>=due) { move_by(a,1); damage(b); }
    }
    if (current!=GRID) {
        if (!original && !failed) { request(current,0); return 1; }
        // Populate the filmstrip even when Finder opened the photo directly.
        // Decode just one nearby thumbnail at a time, nearest neighbors first.
        strip_t s=strip(b,a);
        int pos=locate(a);
        if(pos>=0 && current<EXTERNAL) first=pos/a.cap*a.cap;
        for(int i=1;i<2*s.n;i++) {
            int k=pos+((i&1)?(i+1)/2:-i/2);
            if(k<s.start || k>=s.start+s.n) continue;
            if (!(attempted&(1u<<a.ids[k]))) { request(a.ids[k],1); return 1; }
        }
    } else {
        for (int i=first;i<a.n && i<first+a.cap;i++) {
            if (!(attempted&(1u<<a.ids[i]))) { request(a.ids[i],1); return 1; }
        }
    }
    return 0;
}
static void set_wallpaper(void) {
    if (!original) return;
    playing=0;
    if (current>=EXTERNAL) {
        if (!wall_select(path_of(current),original)) {
            notify(A_PHOTOS,"Wallpaper","Could not save this image.");
            return;
        }
    } else {
        P.wall=0; P.wall_fit=0; P.gallery=current+1;
        wall_apply(original);
    }
    prefs_save(); damage_all();
    notify(A_PHOTOS,"Wallpaper updated","Applied to the desktop and lock screen.");
}
static void favorite(int id) {
    if ((unsigned)id>=COUNT) return;
    P.photo_stars^=1u<<id;
    prefs_save();
    if (tab==STARS && current==id) choose(GRID);
}
static void title(int id,char* out,int n) {
    if (id<10) snprintf(out,n,"Proxima %02d",id+1);
    else if (id<14) {
        const char* scenes[]={"Aurora","Dunes","Alpenglow","Peaks"};
        snprintf(out,n,"%s",scenes[id-10]);
    } else {
        const char* file=path_of(id);
        const char* slash=strrchr(file,'/');
        snprintf(out,n,"%s",slash?slash+1:file);
    }
}

static rect_t segment(rect_t b,int i) {
    static const int offset[]={0,67,140,235,318};
    return R(b.x+b.w-338+offset[i],b.y+15,offset[i+1]-offset[i],30);
}
static rect_t nav(rect_t b,int delta) {
    return R(b.x+b.w-49+(delta<0?-36:0),b.y+b.h-43,30,30);
}
static void centered_icon(rect_t r,const char* name,col_t c) {
    icon(name,r.x+(r.w-19)/2,r.y+(r.h-19)/2,19,1.9f,c);
}
static void draw_tile(rect_t r,int id) {
    if (thumb[id]) {
        int w=plutovg_surface_get_width(thumb[id]),h=plutovg_surface_get_height(thumb[id]);
        float k=fmaxf((float)r.w/w,(float)r.h/h);
        plutovg_matrix_t matrix;
        plutovg_matrix_init_translate(&matrix,r.x+(r.w-w*k)/2,r.y+(r.h-h*k)/2);
        plutovg_matrix_scale(&matrix,k,k);
        plutovg_canvas_set_texture(cv,thumb[id],PLUTOVG_TEXTURE_TYPE_PLAIN,1,&matrix);
        plutovg_canvas_new_path(cv);
        plutovg_canvas_round_rect(cv,r.x,r.y,r.w,r.h,11,11);
        plutovg_canvas_fill(cv);
    } else {
        fill_rrect(r.x,r.y,r.w,r.h,11,T.surface2);
        if (attempted&(1u<<id)) text_c(F_MED,12,r.x+r.w/2,r.y+r.h/2-8,T.muted,"Unavailable");
        else centered_icon(r,"pictures",T.faint);
    }
    hairline_rrect(r.x,r.y,r.w,r.h,11,T.hairline_soft);
    if (P.photo_stars&(1u<<id)) {
        fill_circle(r.x+r.w-19,r.y+19,12,RGBA(0,0,0,95));
        icon("star-on",r.x+r.w-28,r.y+10,18,1,HEX(0xffd669));
    }
}

static void grid(rect_t b,album_t a) {
    text_ls(F_BOLD,24,b.x+20,b.y+13,T.text,tabs[tab],-.7f);
    fill_rrect(b.x+b.w-341,b.y+12,324,36,12,T.surface2);
    for (int i=0;i<4;i++) {
        rect_t r=segment(b,i);
        if (i==tab) {
            fill_rrect(r.x,r.y,r.w,r.h,9,T.surface);
            hairline_rrect(r.x,r.y,r.w,r.h,9,T.hairline);
        }
        text_c(i==tab?F_SEMI:F_MED,13,r.x+r.w/2,r.y+6,i==tab?T.text:T.muted,tabs[i]);
    }
    int end=first+a.cap<a.n?first+a.cap:a.n;
    for (int i=first;i<end;i++) draw_tile(tile(b,a,i-first),a.ids[i]);
    if (!a.n) {
        int x=b.x+b.w/2,y=b.y+b.h/2;
        icon(tab==STARS?"star":"pictures",x-19,y-43,38,1.5f,T.faint);
        text_c(F_SEMI,17,x,y+5,T.text,tab==STARS?"No favorites yet":"No photos here");
        text_c(F_REG,13,x,y+32,T.muted,tab==STARS?"Open a photo and select the star to keep it here.":"Open a picture in Finder to view it.");
    }
    char label[64];
    snprintf(label,sizeof label,"%d photo%s",a.n,a.n==1?"":"s");
    text(F_SEMI,13,b.x+20,b.y+b.h-36,T.muted,label);
    if (a.n>a.cap) {
        snprintf(label,sizeof label,"%d of %d",first/a.cap+1,(a.n+a.cap-1)/a.cap);
        text_r(F_MED,13,b.x+b.w-98,b.y+b.h-36,T.muted,label);
        for (int i=-1;i<=1;i+=2) {
            rect_t r=nav(b,i);
            fill_rrect(r.x,r.y,r.w,r.h,9,T.surface2);
            centered_icon(r,i<0?"chevron-l":"chevron-r",(i<0?first>0:end<a.n)?T.text:T.faint);
        }
    }
}
enum { BACK, PREV, SLIDE, NEXT, STAR, MINUS, RESET, PLUS, FIT, FILL, ACTUAL, WALL };
static rect_t controls(rect_t b,int i) {
    int bottom=b.y+b.h-44;
    if (i==BACK) return R(b.x+14,b.y+9,84,32);
    if (i<=STAR) {
        int dx=b.w<640?33:40;
        return R(b.x+10+(i-PREV)*dx,bottom,dx-1,34);
    }
    if (i<=ACTUAL) {
        static const int edge[]={0,32,94,136,175,216,258};
        int k=i-MINUS;
        return R(b.x+(b.w-258)/2+edge[k],bottom,k==2?32:edge[k+1]-edge[k],34);
    }
    return R(b.x+b.w-139,bottom,126,34);
}
typedef struct {
    int width,height;
    float fit,scale;
    rect_t src,dst;
} view_t;
static int clamp_int(int v,int lo,int hi) { return v<lo?lo:v>hi?hi:v; }
static view_t view(rect_t r) {
    int w=plutovg_surface_get_width(original),h=plutovg_surface_get_height(original);
    float x=(float)r.w/w,y=(float)r.h/h,fit=fminf(x,y);
    float k=zoom?zoom:cover?fmaxf(x,y):fit;
    int dw=clamp_int((int)(w*k+.5f),1,r.w);
    int dh=clamp_int((int)(h*k+.5f),1,r.h);
    int sw=w*k<=r.w+.5f?w:clamp_int((int)(dw/k+.5f),1,w);
    int sh=h*k<=r.h+.5f?h:clamp_int((int)(dh/k+.5f),1,h);
    int sx=clamp_int((int)lroundf(focus_x*w-sw*.5f),0,w-sw);
    int sy=clamp_int((int)lroundf(focus_y*h-sh*.5f),0,h-sh);
    return (view_t){w,h,fit,k,R(sx,sy,sw,sh),R(r.x+(r.w-dw)/2,r.y+(r.h-dh)/2,dw,dh)};
}
static void magnify(rect_t b,album_t a,int what) {
    if (!original) return;
    view_t v=view(stage(b,a));
    dragging=playing=0;
    if(what==FIT || what==FILL || what==RESET) {
        zoom=0; cover=what==FILL; focus_x=focus_y=.5f;
    } else {
        // Carry the point at the center of the viewport through a zoom.
        focus_x=(v.src.x+.5f*v.src.w)/v.width;
        focus_y=(v.src.y+.5f*v.src.h)/v.height;
        float next=what==ACTUAL?1.f:v.scale*(what==PLUS?1.41421356f:.70710678f);
        if((v.scale<1 && next>=1) || (v.scale>1 && next<=1)) next=1;
        zoom=fmaxf(fminf(1,v.fit),fminf(next,fmaxf(4,v.fit*2)));
        if(what==MINUS && zoom==v.fit) { zoom=0; cover=0; }
    }
}
int photos_dragging(void) { return dragging; }
void photos_drag(rect_t b,int x,int y,int release_button) {
    if(!dragging || !original) { dragging=0; return; }
    rect_t r=stage(b,album(b));
    view_t v=view(r);
    float hx=.5f*v.src.w/v.width,hy=.5f*v.src.h/v.height;
    focus_x=fmaxf(hx,fminf(1-hx,anchor_x-(x-drag_x)/(v.scale*v.width)));
    focus_y=fmaxf(hy,fminf(1-hy,anchor_y-(y-drag_y)/(v.scale*v.height)));
    if(release_button) dragging=0;
    damage(r);
}
static void picture(view_t v) {
    rect_t s=v.src,d=v.dst;
    if (rect_empty(rect_and(clip,d))) return;
    // An exact pixel view is a clipped copy. In particular it doesn't need
    // a second full-resolution allocation, even for a 12 MP decoded photo.
    if (d.w==s.w && d.h==s.h) {
        clip_push(d);
        blit_surface(original,d.x-s.x,d.y-s.y);
        clip_pop();
        return;
    }
    int valid=render && cached.x==s.x && cached.y==s.y && cached.w==s.w && cached.h==s.h &&
              plutovg_surface_get_width(render)==d.w && plutovg_surface_get_height(render)==d.h;
    if(!valid && !dragging) {
        release(&render);
        // Non-owning view into the existing pixels. Preserve the original
        // stride. Render at most the visible viewport, never a virtual zoomed image.
        int stride=plutovg_surface_get_stride(original);
        unsigned char* base=plutovg_surface_get_data(original)+(size_t)s.y*stride+4*s.x;
        image_t* region=plutovg_surface_create_for_data(base,s.w,s.h,stride);
        if(region) {
            render=plutovg_surface_create(d.w,d.h);
            if(render) {
                wall_resample(render,R(0,0,d.w,d.h),region,.5f);
                cached=s; valid=1;
            }
            release(&region);
        }
    }
    if(valid) { blit_surface(render,d.x,d.y); return; }
    // Keep the interactive path allocation-free. On release the region above
    // is filtered once at full quality then reused until the viewport changes.
    float sx=(float)d.w/s.w,sy=(float)d.h/s.h;
    plutovg_matrix_t m;
    plutovg_matrix_init_translate(&m,d.x-s.x*sx,d.y-s.y*sy);
    plutovg_matrix_scale(&m,sx,sy);
    plutovg_canvas_save(cv);
    plutovg_canvas_set_texture(cv,original,PLUTOVG_TEXTURE_TYPE_PLAIN,1,&m);
    plutovg_canvas_fill_rect(cv,d.x,d.y,d.w,d.h);
    plutovg_canvas_restore(cv);
}
static void fit_preview(rect_t r,image_t* img,int radius) {
    int iw=plutovg_surface_get_width(img),ih=plutovg_surface_get_height(img);
    float k=fminf((float)r.w/iw,(float)r.h/ih);
    int w=(int)fmaxf(1,iw*k+.5f),h=(int)fmaxf(1,ih*k+.5f);
    draw_scaled(img,r.x+(r.w-w)/2,r.y+(r.h-h)/2,w,h,radius);
}
static void filmstrip(rect_t b,album_t a) {
    strip_t s=strip(b,a);
    if(!s.n) return;
    fill_rect(R(b.x,s.y,b.w,s.area.h),T.surface2);
    for(int i=0;i<s.n;i++) {
        int id=a.ids[s.start+i];
        rect_t r=cell(s,i);
        fill_rrect(r.x,r.y,r.w,r.h,6,HEX(0x19191c));
        if(thumb[id]) fit_preview(r,thumb[id],5);
        else centered_icon(r,"pictures",HEX(0x91919a));
        if(id==current) stroke_rrect(r.x-2,r.y-2,r.w+4,r.h+4,8,2.5f,T.accent);
        else hairline_rrect(r.x,r.y,r.w,r.h,6,T.hairline_soft);
    }
}
static void detail(rect_t b,album_t a) {
    char name[256],shortname[256],amount[24]="—";
    title(current,name,sizeof name);
    text_fit(F_SEMI,15,name,b.w-212,shortname,sizeof shortname);
    text_c(F_SEMI,15,b.x+b.w/2,b.y+15,T.text,shortname);
    rect_t r=stage(b,a);
    fill_rect(r,HEX(0x111214));
    view_t v={0};
    if (original) {
        v=view(r); picture(v);
        snprintf(amount,sizeof amount,"%d%%",(int)lroundf(100*v.scale));
    } else if(!failed && thumb[current]) fit_preview(r,thumb[current],0);
    else text_c(F_MED,15,b.x+b.w/2,r.y+r.h/2-10,HEX(0xd1d2d7),
                failed?"This image could not be opened.":"Opening photo…");
    if (a.n>1 && locate(a)>=0) {
        char count[32];
        snprintf(count,sizeof count,"%d of %d",locate(a)+1,a.n);
        text_r(F_MED,13,b.x+b.w-20,b.y+17,T.muted,count);
    }
    filmstrip(b,a);
    r=controls(b,MINUS);
    fill_rrect(r.x,r.y,126,34,11,T.surface2);
    r=controls(b,FIT);
    fill_rrect(r.x,r.y,122,34,11,T.surface2);
    for (int i=BACK;i<=WALL;i++) {
        r=controls(b,i);
        if (i==BACK) {
            icon("chevron-l",r.x,r.y+6,20,2,T.accent);
            text(F_SEMI,14,r.x+22,r.y+7,T.accent,"Back");
        } else if (i==WALL) {
            fill_rrect(r.x,r.y,r.w,r.h,10,original?T.accent:T.surface2);
            text_c(F_SEMI,13,r.x+r.w/2,r.y+8,original?HEX(0xffffff):T.faint,"Set Wallpaper");
        } else if(i>=MINUS) {
            const char* labels[]={"−",amount,"+","Fit","Fill","1:1"};
            int selected=(i==FIT && !zoom && !cover) || (i==FILL && !zoom && cover) ||
                         (i==ACTUAL && zoom==1);
            if(selected) fill_rrect(r.x+2,r.y+3,r.w-4,r.h-6,8,T.surface);
            int symbol=i==MINUS || i==PLUS;
            text_c(F_SEMI,symbol?17:12,r.x+r.w/2,r.y+(symbol?6:10),
                   !original?T.faint:selected?T.accent:T.text,labels[i-MINUS]);
        } else if (i==STAR) {
            if(current<EXTERNAL) {
                int on=(P.photo_stars&(1u<<current))!=0;
                centered_icon(r,on?"star-on":"star",on?HEX(0xf7b32a):T.text);
            }
        } else if (a.n>1) {
            if(i==SLIDE) fill_circle(r.x+r.w/2,r.y+17,16,T.surface2);
            centered_icon(r,i==PREV?"chevron-l":i==NEXT?"chevron-r":playing?"pause":"play",T.text);
        }
    }
}
void photos_draw(rect_t b) {
    last_body=b;
    fill_rect(b,T.surface);
    album_t a=album(b);
    if (current==GRID) grid(b,a);
    else detail(b,a);
}
static void action(rect_t b,album_t a,int what) {
    if (what==BACK) choose(GRID);
    else if (what==STAR) favorite(current);
    else if (what>=MINUS && what<=ACTUAL) magnify(b,a,what);
    else if (what==WALL) set_wallpaper();
    else if (a.n>1) {
        if (what==SLIDE) { playing=!playing; due=0; }
        else move_by(a,what==PREV?-1:1);
    }
}
int photos_click(rect_t b,int x,int y) {
    album_t a=album(b);
    if (current==GRID) {
        for (int i=0;i<4;i++) if (in_rect(segment(b,i),x,y)) { tab=i; first=0; return 1; }
        for (int i=first;i<a.n && i<first+a.cap;i++)
            if (in_rect(tile(b,a,i-first),x,y)) { choose(a.ids[i]); return 1; }
        for (int i=-1;i<=1;i+=2) if (in_rect(nav(b,i),x,y)) { page(a,i); return 1; }
    } else {
        for (int i=BACK;i<=WALL;i++) if (in_rect(controls(b,i),x,y)) { action(b,a,i); return 1; }
        strip_t s=strip(b,a);
        if(s.n && in_rect(s.area,x,y)) {
            int i=s.start+(x-s.area.x)/s.pitch;
            playing=0;
            if(a.ids[i]!=current) { first=i/a.cap*a.cap; choose(a.ids[i]); }
            return 1;
        }
        if(original) {
            view_t v=view(stage(b,a));
            if(in_rect(v.dst,x,y) && (v.src.w<v.width || v.src.h<v.height)) {
                dragging=1; playing=0; drag_x=x; drag_y=y;
                anchor_x=(v.src.x+v.src.w*.5f)/v.width;
                anchor_y=(v.src.y+v.src.h*.5f)/v.height;
                return 1;
            }
        }
    }
    return 0;
}
int photos_key(char c) {
    album_t a=album(last_body);
    unsigned key=(unsigned char)c;
    if (current==GRID) {
        if(key=='[' || key==PXK_LEFT || key==PXK_UP) page(a,-1);
        else if(key==']' || key==PXK_RIGHT || key==PXK_DOWN) page(a,1);
        else if(key==PXK_HOME) first=0;
        else if(key==PXK_END && a.n) first=(a.n-1)/a.cap*a.cap;
        else if ((c=='\n' || c=='\r') && a.n) choose(a.ids[first]);
        else return 0;
    } else {
        switch (key) {
            case '[': case PXK_LEFT: action(last_body,a,PREV); break;
            case ']': case PXK_RIGHT: action(last_body,a,NEXT); break;
            case PXK_HOME: case PXK_END:
                if(a.n) choose(a.ids[key==PXK_HOME?0:a.n-1]);
                break;
            case ' ': action(last_body,a,SLIDE); break;
            case 'b': case '\b': case 27: action(last_body,a,BACK); break;
            case 'f': action(last_body,a,STAR); break;
            case 'z': action(last_body,a,zoom||cover?FIT:FILL); break;
            case '0': action(last_body,a,FIT); break;
            case '1': action(last_body,a,ACTUAL); break;
            case '=': case '+': case PXK_UP: action(last_body,a,PLUS); break;
            case '-': case '_': case PXK_DOWN: action(last_body,a,MINUS); break;
            default: return 0;
        }
    }
    return 1;
}
