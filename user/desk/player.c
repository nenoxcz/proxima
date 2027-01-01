// Music. The decoder and the PCM queue belong to one worker so the window
// manager never waits for media I/O and a redraw can't starve the DAC.
#include "desk.h"
#include "music_decode.h"
#include "music_mix.h"
#include "music_cover.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <math.h>
#include <dirent.h>
#include <sys/stat.h>
#include <pthread.h>

extern void pcm_gain_s16(int16_t* samples, unsigned frames, unsigned gain_q15);
enum { HOST_MAX=256, MAX_TRACKS=384, RATE=48000, CHECK_FRAMES=RATE*3, CHUNK=1024 };
enum { IDLE, SCANNING, LOADING, PLAYING, PAUSED, ENDED, ERROR };
enum { SCAN=1, PLAY, TOGGLE, SEEK, CLOSE, CHECK, FILE_OPEN, PREV_SONG, NEXT_SONG, SLEEP_PAUSE };
enum { REPEAT_OFF, REPEAT_ALL, REPEAT_ONE };
typedef struct { uint32_t bytes; char name[252]; } listing_t;
_Static_assert(sizeof(listing_t)==256, "MXR1 listing record");
typedef struct { listing_t file; unsigned host; } track_t;
typedef struct {
    int state,index,rate,channels,peak,shared;
    uint64_t position,total;
    char title[256],format[8],error[96];
    char transition[280];
} playback_t;
typedef struct { int op; uint64_t value; char path[512]; } command_t;
typedef struct { track_t track[MAX_TRACKS]; int count; } library_t;
static library_t inbox,library;
static playback_t published,display;
static command_t commands[16];
static unsigned put,get;
static int dirty_list,started,volume,loop,shuffle,first;
static uint64_t sleep_deadline;
static int sleep_minutes,sleep_left;
static int automix=1,fade_setting;
static const unsigned fade_seconds[]={0,3,6,10};
static int fade_mode(void) { return __atomic_load_n(&fade_setting,__ATOMIC_RELAXED); }
static void cycle_fade(void) {
    __atomic_store_n(&fade_setting,(fade_mode()+1)%4,__ATOMIC_RELAXED);
    __atomic_store_n(&automix,1,__ATOMIC_RELAXED);
}
static plutovg_surface_t *incoming_art,*album;
static int new_art;
static int filter,searching,scrub,checked_empty;
static rect_t scrub_rect,scrub_strip;
static uint64_t preview;
static unsigned char included[MAX_TRACKS];
static char query[96];
static volatile int ready;
static unsigned char guard;
static uint64_t last_paint;

static int repeat_mode(void) { return __atomic_load_n(&loop,__ATOMIC_RELAXED); }
static int shuffle_on(void) { return __atomic_load_n(&shuffle,__ATOMIC_RELAXED); }
static void cycle_repeat(void) { __atomic_store_n(&loop,(repeat_mode()+1)%3,__ATOMIC_RELAXED); }
static void toggle_shuffle(void) { __atomic_xor_fetch(&shuffle,1,__ATOMIC_RELAXED); }
static int mix_on(void) { return __atomic_load_n(&automix,__ATOMIC_RELAXED); }
static void toggle_mix(void) { __atomic_store_n(&automix,!mix_on(),__ATOMIC_RELAXED); }
static void cycle_sleep(void) {
    sleep_minutes=sleep_minutes==60?0:sleep_minutes?sleep_minutes*2:15;
    sleep_left=sleep_minutes;
    sleep_deadline=sleep_minutes?now_ms()+sleep_minutes*60000u:0;
}

#ifndef DESK_HOST
// Only copies into/out of the mailbox are guarded. No system calls, decoder
// operations or drawing may run in this section.
static void enter(void) {
    while (__atomic_test_and_set(&guard,__ATOMIC_ACQUIRE)) px_yield();
}
static void leave(void) { __atomic_clear(&guard,__ATOMIC_RELEASE); }
static void post(int op,uint64_t value,const char* path) {
    command_t q={.op=op,.value=value};
    if (path) snprintf(q.path,sizeof q.path,"%s",path);
    enter();
    if (op==CLOSE || put-get==16) get=put;
    commands[put++%16]=q;
    __atomic_store_n(&ready,1,__ATOMIC_RELEASE);
    leave();
    px_futex_wake(&ready,1);
}
static int take(command_t* q) {
    int ok=0;
    enter();
    if (get!=put) { *q=commands[get++%16]; ok=1; }
    if (get==put) __atomic_store_n(&ready,0,__ATOMIC_RELEASE);
    leave();
    return ok;
}
static playback_t model;
static library_t songs;
static music_decoder_t* decoder;
// Background analysis and playback may have independent decoders on the
// same immutable file. A seek or skip must not invalidate the other reader.
typedef struct { int refs; unsigned size; unsigned char data[]; } audio_blob_t;
static audio_blob_t* bytes;
static void drop_blob(audio_blob_t* b) {
    if (b && !__atomic_sub_fetch(&b->refs,1,__ATOMIC_ACQ_REL)) free(b);
}
static long link_fd=-1;
static uint64_t cursor;
static int test;
// Only the worker mutates the queue. A single permutation is shared by
// automatic advancement and both skip buttons, so Previous retraces Next.
static int order[MAX_TRACKS],order_count,order_shuffle=-1;
static unsigned char order_members[MAX_TRACKS];
static uint32_t random_state;
static unsigned pick(unsigned range) {
    if(!random_state) random_state=(uint32_t)now_ms()|1u;
    random_state^=random_state<<13;
    random_state^=random_state>>17;
    random_state^=random_state<<5;
    return (unsigned)(((uint64_t)random_state*range)>>32);
}
static void prepare_order(int anchor) {
    int shuffled=shuffle_on();
    enter();
    int same=order_shuffle==shuffled && !memcmp(order_members,included,sizeof included);
    if(!same) memcpy(order_members,included,sizeof included);
    leave();
    if(same) return;
    order_shuffle=shuffled;
    order_count=0;
    if(shuffled && anchor>=0 && anchor<songs.count && order_members[anchor])
        order[order_count++]=anchor;
    int fixed=order_count;
    for(int i=0;i<songs.count;i++)
        if(order_members[i] && (!fixed || i!=anchor)) order[order_count++]=i;
    if(shuffled) for(int i=order_count-1;i>fixed;i--) {
        int j=fixed+pick(i-fixed+1),tmp=order[i];
        order[i]=order[j]; order[j]=tmp;
    }
}
static int queue_step(int current,int step,int wrap) {
    prepare_order(current);
    if(!order_count) return -1;
    int i=0;
    while(i<order_count && order[i]!=current) i++;
    if(i==order_count) return order[step>0?0:order_count-1];
    i+=step;
    if(!wrap && (i<0 || i>=order_count)) return -1;
    return order[(i+order_count)%order_count];
}
static void publish(int new_list) {
    enter();
    published=model;
    if (new_list) { inbox=songs; dirty_list=1; }
    leave();
}
// Exchange ownership only. The renderer and decoder never share a surface
// while drawing or resizing it.
static void set_art(plutovg_surface_t* art) {
    enter();
    plutovg_surface_t* old=incoming_art;
    incoming_art=art; new_art=1;
    leave();
    if (old) plutovg_surface_destroy(old);
}
static plutovg_surface_t* read_art(const char* path,const audio_blob_t* blob) {
    plutovg_surface_t* art=NULL;
    unsigned len=blob?blob->size:0;
    void* local=NULL;
    if (!blob) {
        unsigned char h[10];
        FILE* f=fopen(path,"rb");
        if (!f) return NULL;
        if (fread(h,1,10,f)==10 && !memcmp(h,"ID3",3)) {
            len=10u+((h[6]&127)<<21)+((h[7]&127)<<14)+((h[8]&127)<<7)+(h[9]&127);
            if (len<=16*1024*1024 && (local=malloc(len))) {
                memcpy(local,h,10);
                if (fread((char*)local+10,1,len-10,f)!=len-10) { free(local); local=NULL; }
            }
        }
        fclose(f);
        if (!local) return NULL;
    }
    const void* img; size_t size;
    if (music_cover(local?local:blob->data,len,&img,&size)) {
        plutovg_surface_t* src=plutovg_surface_load_from_image_data(img,(int)size);
        if (src) {
            art=plutovg_surface_create(320,320);
            if (art) wall_resample(art,R(0,0,320,320),src,.5f);
            plutovg_surface_destroy(src);
        }
    }
    free(local);
    return art;
}
static int receive(void* dst,unsigned bytes_left) {
    char* p=dst;
    while (bytes_left) {
        long n=px_tcp_recv(link_fd,p,bytes_left>65536?65536:bytes_left,8000);
        if (n<=0) return 0;
        bytes_left-=n; p+=n;
    }
    return 1;
}
static int share_exchange(unsigned id,void* buffer,unsigned cap) {
    uint32_t req[2]={0x314d5850,id}, h[2]={0};
    if (link_fd<0) link_fd=px_tcp_connect(0x0a000265,9010,1500);
    if (link_fd<0) return -1;
    if (px_tcp_send(link_fd,req,sizeof req)==sizeof req && receive(h,8) && h[0]==0x3152584d) {
        if (h[1]==0xffffffff) return -1;
        if (h[1]<=cap && receive(buffer,h[1])) return (int)h[1];
    }
    px_tcp_close(link_fd); link_fd=-1;
    return -1;
}
// The TCP handle is owned by its creating Proxima task. Dispatch all
// socket operations to that task, including foreground library scans.
static int busy,worker_started;
enum { PREPARE=1, REQUEST_FILE=2 };
static struct { unsigned id,cap; void* buffer; int result; } transfer;
static void wait_for_io(void) {
    int op;
    while((op=__atomic_load_n(&busy,__ATOMIC_ACQUIRE))!=0) px_futex_wait(&busy,op,0);
}
static int share_read(unsigned id,void* buffer,unsigned cap) {
    if(!worker_started) return share_exchange(id,buffer,cap);
    wait_for_io();
    transfer.id=id; transfer.cap=cap; transfer.buffer=buffer;
    __atomic_store_n(&busy,REQUEST_FILE,__ATOMIC_RELEASE);
    px_futex_wake(&busy,1);
    wait_for_io();
    return transfer.result;
}
static audio_blob_t* fetch_audio(const track_t* t,int on_io_task) {
    unsigned len=t->file.bytes;
    audio_blob_t* b=malloc(sizeof(*b)+len);
    if(!b) return NULL;
    b->refs=1; b->size=len;
    int n=on_io_task?share_exchange(t->host,b->data,len):share_read(t->host,b->data,len);
    if(n!=(int)len) { free(b); return NULL; }
    return b;
}
static int supported(const char* name) {
    const char* ext=strrchr(name,'.');
    return ext && (!strcasecmp(ext,".wav") || !strcasecmp(ext,".mp3"));
}
static void cancel_mix(void);
static void stop(void) {
    cancel_mix();
    sys_desk(DESK_PCM_STOP,NULL);
    set_art(NULL);
    if (decoder) music_close(decoder);
    decoder=NULL; drop_blob(bytes); bytes=NULL; cursor=0; test=0;
    model.peak=0;
}
static void failed(const char* why) {
    stop(); model.state=ERROR;
    snprintf(model.error,sizeof model.error,"%s",why);
}
static void reset_model(int idx) {
    int shared=model.shared;
    memset(&model,0,sizeof model);
    model.index=idx; model.shared=shared;
}
static void scan(void) {
    cancel_mix();
    static listing_t remote[HOST_MAX];
    int keep=model.index>=0 && model.index<songs.count;
    track_t old={0};
    if(keep) old=songs.track[model.index];
    songs.count=0;
    int n=share_read(0,remote,sizeof remote);
    model.shared=n>=0 && n%256==0;
    for (int i=0;model.shared && i<n/256;i++) {
        remote[i].name[251]=0;
        if (!supported(remote[i].name) || !remote[i].bytes || remote[i].bytes>96u*1024*1024) continue;
        songs.track[songs.count++]=(track_t){remote[i],(unsigned)i+1};
    }
    DIR* d=opendir("/MUSIC");
    if (d) {
        struct dirent* e;
        while (songs.count<MAX_TRACKS && (e=readdir(d))) {
            if (!supported(e->d_name) || strlen(e->d_name)>=252) continue;
            char path[280]; struct stat st;
            snprintf(path,sizeof path,"/MUSIC/%s",e->d_name);
            if (stat(path,&st) || !S_ISREG(st.st_mode) || st.st_size<=0) continue;
            track_t* t=&songs.track[songs.count++];
            t->host=0; t->file.bytes=st.st_size;
            snprintf(t->file.name,sizeof t->file.name,"%s",e->d_name);
        }
        closedir(d);
    }
    if(keep) {
        model.index=-1;
        for(int i=0;i<songs.count;i++) {
            track_t* t=&songs.track[i];
            if((!!old.host)==(!!t->host) && !strcmp(t->file.name,old.file.name)) { model.index=i; break; }
        }
    }
    if(model.state==SCANNING) model.state=IDLE;
    order_shuffle=-1;
    enter(); memset(included,1,sizeof included); leave();
    publish(1);
}
static void load_track(int idx,const char* path) {
    stop(); reset_model(idx);
    if (idx>=songs.count || (idx<0 && !path)) return;
    if (sys_desk(DESK_PCM_QUEUED,NULL)<0) { failed("Audio output unavailable"); return; }
    if (idx==-2) {
        test=1; model.total=CHECK_FRAMES; model.rate=RATE; model.channels=2;
        strcpy(model.title,"Stereo check"); strcpy(model.format,"PCM");
    } else {
        track_t* t=idx>=0?&songs.track[idx]:NULL;
        char local[280];
        if (t) { snprintf(local,sizeof local,"/MUSIC/%s",t->file.name); path=local; }
        const char* name=strrchr(path,'/');
        snprintf(model.title,sizeof model.title,"%s",name?name+1:path);
        char* ext=strrchr(model.title,'.');
        if (ext) { strcpy(model.format,!strcasecmp(ext,".mp3")?"MP3":"WAV"); *ext=0; }
        model.state=LOADING; publish(0);
        if (t && t->host) {
            bytes=fetch_audio(t,0);
            if (!bytes) { failed("Read failed. Refresh the library."); return; }
            decoder=music_open_memory(bytes->data,bytes->size);
        } else decoder=music_open(path);
        if (!decoder || !music_length(decoder)) { failed("Cannot decode this file"); return; }
        if (!strcmp(model.format,"MP3")) set_art(read_art(path,bytes));
        model.total=music_length(decoder);
        model.rate=music_rate(decoder); model.channels=music_channels(decoder);
    }
    model.state=PLAYING;
}
static void seek_to(uint64_t frame) {
    if (!model.total || (!decoder && !test)) return;
    sys_desk(DESK_PCM_STOP,NULL);
    if (frame>=model.total) frame=model.total-1;
    if (!test && !music_seek(decoder,frame)) { failed("Seek failed"); return; }
    cursor=model.position=frame; model.peak=0;
    if (model.state==ENDED) model.state=PAUSED;
}
static void execute(const command_t* c) {
    switch(c->op) {
    case SCAN:
        if(!decoder && !test) { reset_model(-1); model.state=SCANNING; publish(0); }
        scan(); break;
    case PLAY:
        order_shuffle=-1; prepare_order((int)c->value);
        load_track((int)c->value,NULL); break;
    case PREV_SONG: case NEXT_SONG: {
        int i=queue_step(model.index,c->op==PREV_SONG?-1:1,1);
        if(i>=0) load_track(i,NULL);
        break;
    }
    case FILE_OPEN: load_track(-1,c->path); break;
    case CHECK: load_track(-2,""); break;
    case SLEEP_PAUSE: case TOGGLE:
        if (model.state==PLAYING) {
            long q=sys_desk(DESK_PCM_QUEUED,NULL);
            model.state=PAUSED;
            seek_to(q>0 && (uint64_t)q<=cursor ? cursor-q : cursor);
        } else if(c->op==SLEEP_PAUSE) break;
        else if (model.state==PAUSED) model.state=PLAYING;
        else if (model.state==ENDED) { seek_to(0); if (model.state!=ERROR) model.state=PLAYING; }
        else if (songs.count) {
            int i=queue_step(-1,1,0);
            if(i>=0) load_track(i,NULL);
        }
        break;
    case SEEK: cancel_mix(); seek_to(c->value); break;
    case CLOSE: stop(); reset_model(-1); break;
    }
}
// Two brief, low-amplitude 500 Hz calibration pulses, left then right.
// No track is supplied and nothing plays without an explicit action.
static int channel_test(int16_t* s) {
    int i=0;
    for (;i<CHUNK && cursor+i<CHECK_FRAMES;i++) {
        int frame=(int)cursor+i, t=frame%(CHECK_FRAMES/2);
        float env=fminf(1,fmaxf(0,fminf((t-7200)/1200.f,(57600-t)/1200.f)));
        int16_t v=(int16_t)(4500*env*sinf((t%96)*.06544984695f));
        s[i*2]=frame<CHECK_FRAMES/2?v:0;
        s[i*2+1]=frame<CHECK_FRAMES/2?0:v;
    }
    return i;
}
// One bounded look-ahead task. The render thread never touches its decoder.
// The output worker owns one reference and the preparation thread the other.
// An obsolete seek, queue edit or skip can drop its reference immediately.
typedef struct {
    int refs,index;
    track_t from,to;
    audio_blob_t *outgoing,*file;
    music_decoder_t* stream;
    plutovg_surface_t* art;
    int16_t* head;
    uint64_t total,begin;
    mix_plan_t plan;
    int armed;
    int fade_mode;
} segue_t;
static segue_t *segue,*mail;
static void release_segue(segue_t* s) {
    if(!s || __atomic_sub_fetch(&s->refs,1,__ATOMIC_ACQ_REL)) return;
    if(s->art) plutovg_surface_destroy(s->art);
    music_close(s->stream);
    drop_blob(s->file); drop_blob(s->outgoing);
    free(s->head); free(s);
}
static void cancel_mix(void) {
    release_segue(segue);
    segue=NULL; model.transition[0]=0;
}
static unsigned window_size(uint64_t length) {
    // Head and tail must never overlap, even on short tracks.
    return length>20u*RATE?10u*RATE:(unsigned)(length/2);
}
static void analyze_segue(segue_t* s) {
    unsigned n=window_size(s->total);
    char path[280];
    snprintf(path,sizeof path,"/MUSIC/%s",s->from.file.name);
    music_decoder_t* src=s->outgoing?music_open_memory(s->outgoing->data,s->outgoing->size):music_open(path);
    int16_t* tail=malloc(4*n);
    int ok=tail && src && music_length(src)==s->total && music_seek(src,s->total-n)
        && music_read(src,tail,n)==(int)n;
    music_close(src);
    drop_blob(s->outgoing); s->outgoing=NULL;
    if(!ok || __atomic_load_n(&s->refs,__ATOMIC_ACQUIRE)<2) goto done;
    snprintf(path,sizeof path,"/MUSIC/%s",s->to.file.name);
    if(s->to.host) {
        s->file=fetch_audio(&s->to,1);
        if(!s->file) goto done;
        s->stream=music_open_memory(s->file->data,s->file->size);
    } else s->stream=music_open(path);
    if(!s->stream || __atomic_load_n(&s->refs,__ATOMIC_ACQUIRE)<2) goto done;
    unsigned m=window_size(music_length(s->stream));
    if(m<RATE/4) goto done;
    s->head=malloc(4*m);
    if(!s->head || music_read(s->stream,s->head,m)!=(int)m) goto done;
    mix_plan_t p=music_mix_plan(tail,n,s->head,m);
    if(!p.frames || p.frames>n || p.frames>m || p.start>n-p.frames || p.skip>m-p.frames) goto done;
    if(s->fade_mode) {
        // Fixed transitions still trim boundary silence. The two windows
        // cap the duration so the next song always has room to play.
        unsigned end=p.start+p.frames,wanted=fade_seconds[s->fade_mode]*RATE;
        if(wanted>end) wanted=end;
        if(wanted>m-p.skip) wanted=m-p.skip;
        p.start=end-wanted; p.frames=wanted;
    }
    if(!music_seek(s->stream,p.skip+p.frames)) goto done;
    const char* ext=strrchr(path,'.');
    if(ext && !strcasecmp(ext,".mp3")) s->art=read_art(path,s->file);
    s->begin=s->total-n+p.start;
    s->plan=p;
done:
    free(tail);
}
static void* prep_worker(void* arg) {
    (void)arg;
    for(;;) {
        int op=__atomic_load_n(&busy,__ATOMIC_ACQUIRE);
        if(!op) { px_futex_wait(&busy,0,0); continue; }
        if(op==REQUEST_FILE) transfer.result=share_exchange(transfer.id,transfer.buffer,transfer.cap);
        else {
            segue_t* s=mail;
            analyze_segue(s);
            release_segue(s);
        }
        __atomic_store_n(&busy,0,__ATOMIC_RELEASE);
        px_futex_wake(&busy,1);
    }
    return NULL;
}
static void queue_mix(int next) {
    if(!worker_started || __atomic_load_n(&busy,__ATOMIC_ACQUIRE)) return;
    segue_t* s=calloc(1,sizeof(*s));
    if(!s) return;
    s->refs=2; s->index=next; s->total=model.total; s->fade_mode=fade_mode();
    s->from=songs.track[model.index]; s->to=songs.track[next];
    if(bytes) {
        __atomic_add_fetch(&bytes->refs,1,__ATOMIC_RELAXED);
        s->outgoing=bytes;
    }
    mail=segue=s;
    __atomic_store_n(&busy,PREPARE,__ATOMIC_RELEASE);
    px_futex_wake(&busy,1);
}
static segue_t* check_mix(void) {
    // Once audible, finish the blend before applying order changes.
    if(segue && segue->armed && cursor>segue->begin) return segue;
    int next=-1,mode=repeat_mode();
    if(mix_on() && decoder && model.index>=0 && model.total>=RATE && mode!=REPEAT_ONE
            && model.total-cursor<=30u*RATE)
        next=queue_step(model.index,1,mode==REPEAT_ALL);
    if(next==model.index) next=-1;
    if(segue && (segue->index!=next || segue->total!=model.total || segue->fade_mode!=fade_mode())) cancel_mix();
    if(next<0) return NULL;
    if(!segue) queue_mix(next);
    if(!segue || __atomic_load_n(&segue->refs,__ATOMIC_ACQUIRE)>1 || !segue->plan.frames) return NULL;
    if(!segue->armed) {
        // Slow sources or a seek late in a song must not restart its intro.
        if(cursor>segue->begin) {
            uint64_t missed=cursor-segue->begin;
            if(missed+RATE/8>=segue->plan.frames) { segue->plan.frames=0; return NULL; }
            segue->begin=cursor;
            segue->plan.skip+=missed;
            segue->plan.frames-=missed;
        }
        segue->armed=1;
        model.transition[0]=0;
    }
    return segue;
}
static void handoff(segue_t* s) {
    // Keep the AC'97 DMA queue intact. The initial part of the new track
    // has already been consumed by the overlapping frames.
    music_close(decoder); drop_blob(bytes);
    decoder=s->stream; s->stream=NULL;
    bytes=s->file; s->file=NULL;
    set_art(s->art); s->art=NULL;
    reset_model(s->index);
    snprintf(model.title,sizeof model.title,"%s",s->to.file.name);
    char* ext=strrchr(model.title,'.');
    if(ext) { strcpy(model.format,!strcasecmp(ext,".mp3")?"MP3":"WAV"); *ext=0; }
    cursor=music_position(decoder);
    model.total=music_length(decoder); model.rate=music_rate(decoder);
    model.channels=music_channels(decoder); model.state=PLAYING;
    cancel_mix();
}
static void blend_frames(segue_t* s,int16_t* pcm,int n) {
    if(s && cursor+n>s->begin) {
        unsigned pre=cursor<s->begin?(unsigned)(s->begin-cursor):0;
        unsigned k=(unsigned)(cursor+pre-s->begin);
        music_mix_block(pcm+2*pre,s->head+2*(s->plan.skip+k),n-pre,k,s->plan.frames);
        if(!*model.transition) snprintf(model.transition,sizeof model.transition,
            "AutoMix  %.1fs   /   %s",s->plan.frames/(double)RATE,s->to.file.name);
    } else if(!s && decoder && mix_on() && repeat_mode()!=REPEAT_ONE) {
        // No ready partner, or end of the playlist. Short tracks retain
        // most of their duration. Use the same envelope down to silence.
        unsigned fade=fade_seconds[fade_mode()]*RATE;
        if(!fade) fade=model.total>=RATE*5?RATE*4/5:(unsigned)(model.total/7);
        else if(fade>model.total/3) fade=(unsigned)(model.total/3);
        uint64_t start=model.total-fade;
        if(fade && cursor+n>start) {
            unsigned pre=cursor<start?(unsigned)(start-cursor):0;
            music_mix_block(pcm+2*pre,NULL,n-pre,(unsigned)(cursor+pre-start),fade);
            strcpy(model.transition,"Fading out");
        }
    }
}
static void feed(void) {
    static int16_t pcm[2*CHUNK];
    long q=sys_desk(DESK_PCM_QUEUED,NULL);
    if (q<0) { failed("Audio device disconnected"); return; }
    model.position=cursor>(uint64_t)q?cursor-q:0;
    if (cursor>=model.total && !q) {
        cancel_mix();
        int mode=repeat_mode();
        if (!test && (mode==REPEAT_ONE || (mode==REPEAT_ALL && model.index<0))) {
            seek_to(0); return;
        }
        int next=model.index>=0?queue_step(model.index,1,mode==REPEAT_ALL):-1;
        if(next>=0 && next==model.index) seek_to(0);
        else if(next>=0) load_track(next,NULL);
        else { sys_desk(DESK_PCM_STOP,NULL); model.state=ENDED; model.peak=0; }
        return;
    }
    model.peak=model.peak*95/100;
    segue_t* s=check_mix();
    while (q<8*CHUNK && cursor<model.total && !__atomic_load_n(&ready,__ATOMIC_ACQUIRE)) {
        uint64_t end=s?s->begin+s->plan.frames:model.total;
        int limit=end-cursor<CHUNK?(int)(end-cursor):CHUNK;
        int n=test?channel_test(pcm):music_read(decoder,pcm,limit);
        if (n<0) { failed("Audio data is incomplete"); return; }
        if (!n) { model.total=cursor; return; }
        unsigned v=__atomic_load_n(&volume,__ATOMIC_RELAXED);
        if(!test) blend_frames(s,pcm,n);
        pcm_gain_s16(pcm,n,(v*32768+50)/100);
        for (int i=0;i<2*n;i++) { int a=abs((int)pcm[i]); if (a>model.peak) model.peak=a; }
        px_desk_pcm_t wr={(uint64_t)(uintptr_t)pcm,(uint32_t)n,0};
        long result=sys_desk(DESK_PCM_WRITE,&wr);
        if (result<0) { failed("Audio output failed"); return; }
        if (!result) { if (!test && !music_seek(decoder,cursor)) failed("Stream interrupted"); return; }
        cursor+=n; q+=n;
        if(s && cursor==end) {
            handoff(s);
            model.position=cursor>(uint64_t)q?cursor-q:0;
            return;
        }
    }
}
static void* audio_worker(void* unused) {
    (void)unused;
    for (;;) {
        command_t q;
        while (take(&q)) { execute(&q); publish(0); }
        if (model.state==PLAYING) { feed(); publish(0); px_sleep(10); }
        else px_futex_wait(&ready,0,0);
    }
    return NULL;
}
#else
static void post(int op,uint64_t value,const char* path) { (void)op;(void)value;(void)path; }
#endif

void player_volume(int v) {
    P.volume=v<0?0:v>100?100:v;
    __atomic_store_n(&volume,P.volume,__ATOMIC_RELAXED);
}
int player_available(void) {
#ifdef DESK_HOST
    return 0;
#else
    return sys_desk(DESK_PCM_QUEUED,NULL)>=0;
#endif
}
void player_init(void) {
    filter=searching=checked_empty=0; query[0]=0;
#ifndef DESK_HOST
    if (!started) {
        pthread_t tid;
        if(!worker_started && !pthread_create(&tid,NULL,prep_worker,NULL)) {
            pthread_detach(tid); worker_started=1;
        }
        if (pthread_create(&tid,NULL,audio_worker,NULL)) {
            display.state=ERROR; strcpy(display.error,"Could not start audio worker"); return;
        }
        pthread_detach(tid); started=1;
    }
    first=0; display.index=-1; display.state=SCANNING;
    post(SCAN,0,NULL);
#endif
}
void player_file(const char* path) { post(FILE_OPEN,0,path); }
void player_close(void) {
    scrub=0;
    sleep_deadline=0; sleep_minutes=sleep_left=0;
    if (started) post(CLOSE,0,NULL);
    if (album) { plutovg_surface_destroy(album); album=NULL; }
    memset(&display,0,sizeof display); display.index=-1;
}
void player_toggle(void) { post(TOGGLE,0,NULL); }
int player_playing(void) { return display.state==PLAYING; }
const char* player_title(void) { return display.title; }
int player_pump(rect_t b,int visible) {
#ifndef DESK_HOST
    if (!started) return 0;
    playback_t old=display;
    enter();
    int refresh=dirty_list, pending=get!=put, artwork=new_art;
    plutovg_surface_t* old_art=NULL;
    if (artwork) { old_art=album; album=incoming_art; incoming_art=NULL; new_art=0; }
    if (refresh) {
        library=inbox; dirty_list=0; first=0;
        if(checked_empty) checked_empty=library.count?0:2;
    }
    display=published;
    leave();
    if (old_art) plutovg_surface_destroy(old_art);
    uint64_t now=now_ms();
    if(sleep_deadline) {
        int remaining=now<sleep_deadline?(int)((sleep_deadline-now+59999)/60000):0;
        if(!remaining) {
            sleep_deadline=0; sleep_minutes=0;
            // A queued Pause never starts a song that was paused manually.
            post(SLEEP_PAUSE,0,NULL);
        }
        if(remaining!=sleep_left && visible) damage(b);
        sleep_left=remaining;
    }
    if (old.state!=display.state || old.index!=display.index || refresh || artwork ||
        (!player_playing() && display.position!=old.position)) {
        if (display.index>=0 && old.index!=display.index) first=-1;
        if (visible) damage(b);
        damage(R(SW-370,30,370,370));
    }
    if (player_playing() && visible && now-last_paint>=85) {
        damage(R(b.x,b.y+b.h-92,b.w,92)); last_paint=now;
    }
    int video_busy=video_pump(b,visible && filter==5);
    return pending || player_playing() || display.state==SCANNING || display.state==LOADING || old.state!=display.state || video_busy;
#else
    return 0;
#endif
}

// Music window. The controls and hit-testing share the same geometry.
typedef struct {
    rect_t side,search,hero,list,strip,seek,volume,refresh,play,check,tabs,action;
    rect_t shuffle,sleep,automix;
    int x,right,cy,rows,rh,wide;
} layout_t;
static const char* views[]={"Songs","MP3","WAV","Shared Folder","On This Disk","YouTube"};
static const char* symbols[]={"music","layers","pulse","folder-sm","disk","videobox"};
static int selected[MAX_TRACKS],nsel,page_size=6;
static col_t accent(void) { return P.theme?HEX(0xe3254b):HEX(0xff5469); }
static int fits(const track_t* t) {
    const char* ext=strrchr(t->file.name,'.');
    if (filter==1 && (!ext||strcasecmp(ext,".mp3"))) return 0;
    if (filter==2 && (!ext||strcasecmp(ext,".wav"))) return 0;
    if (filter==3 && !t->host) return 0;
    if (filter==4 && t->host) return 0;
    if (!*query) return 1;
    for (const char* p=t->file.name;*p;p++)
        if (!strncasecmp(p,query,strlen(query))) return 1;
    return 0;
}
static layout_t layout(rect_t b) {
    layout_t u={0};
    u.wide=b.w>=746 && b.h>=468;
    int sw=u.wide?202:0;
    u.side=R(b.x+7,b.y+7,sw-6,b.h-14);
    u.search=R(b.x+19,b.y+54,sw-30,32);
    u.x=b.x+sw+(u.wide?30:20); u.right=b.x+b.w-(u.wide?30:20);
    int w=u.right-u.x;
    u.strip=R(u.x-6,b.y+b.h-80,w+12,64);
    u.cy=u.strip.y+32;
    u.hero=R(u.x,b.y+(u.wide?32:44),w,u.wide?(b.h>=550?174:120):0);
    u.tabs=R(u.x,b.y+44,190,32);
    u.list=R(u.x,u.hero.y+u.hero.h+(u.wide?45:66),w,0);
    u.list.h=u.strip.y-u.list.y-12;
    u.rh=u.list.h>=214?43:34;
    u.rows=u.list.h/u.rh;
    if (u.rows<1) u.rows=1;
    if(u.rows>12) u.rows=12;
    page_size=u.rows;
    u.refresh=R(u.right-32,u.hero.y+(u.wide?12:0),32,32);
    if(!u.wide) u.search=R(u.right-222,b.y+44,180,32);
    int px=u.hero.x+u.hero.h+27,py=u.hero.y+u.hero.h-36;
    int tight=u.right-px<338;
    u.play=R(px,py,tight?78:96,34);
    u.check=R(px+u.play.w+8,py,tight?110:122,34);
    u.shuffle=R(u.check.x+u.check.w+8,py,tight?79:96,34);
    u.sleep=R(u.side.x+10,u.side.y+u.side.h-83,u.side.w-20,32);
    if(u.side.h>=502) u.automix=R(u.sleep.x,u.sleep.y-35,u.sleep.w,32);
    if(!u.wide) {
        u.check=R(u.x,b.y+81,100,25);
        u.shuffle=R(u.x+106,b.y+81,72,25);
        u.sleep=R(u.x+184,b.y+81,54,25);
    }
    u.volume=R(u.right-96,u.cy-2,76,4);
    int seekx=u.x+(w>=565?212:127);
    u.seek=R(seekx,u.cy+9,u.right-seekx-(w>=500?155:17),4);
    nsel=0;
    int current=0;
    for(int i=0;i<library.count;i++) if(fits(&library.track[i])) {
        if(i==display.index) current=nsel;
        selected[nsel++]=i;
    }
    if(first<0) first=current/u.rows*u.rows;
    if(first>=nsel) first=0;
    // With no loaded item and no visible tracks, use the whole right page.
    int mid=b.y+b.h/2+(u.wide?16:31);
    u.action=R(u.x+(w-170)/2,mid+(b.h>=440?108:b.h>=330?78:35),170,36);
#ifndef DESK_HOST
    if(filter!=5) {
        enter();
        memset(included,0,sizeof included);
        for (int i=0;i<nsel;i++) included[selected[i]]=1;
        leave();
    }
#endif
    return u;
}
static void stamp(char* dst,int n,uint64_t pos) {
    unsigned sec=pos/RATE;
    snprintf(dst,n,"%u:%02u",sec/60,sec%60);
}
static void bar(rect_t r,float k,col_t c,int thumb) {
    if(k<0) k=0;
    if(k>1) k=1;
    fill_rrect(r.x,r.y,r.w,r.h,2,T.track);
    if(k>0) fill_rrect(r.x,r.y,r.w*k,r.h,2,c);
    if(thumb) fill_circle(r.x+r.w*k,r.y+2,4,c);
}
static const char* status_text(void) {
    switch(display.state) {
    case SCANNING: return "Reading library…";
    case LOADING: return "Opening file…";
    case PLAYING: return "Now Playing";
    case PAUSED: return "Paused";
    case ENDED: return "Finished";
    case ERROR: return display.error;
    default: return player_available()?"Choose a song":"No audio output";
    }
}
static int row_y(rect_t s,int i) {
    int slots[]={0,2,3,4,5,1};
    return s.y+119+35*slots[i]+(i==3 || i==4?43:0);
}
static void search_field(rect_t q) {
    fill_rrect(q.x,q.y,q.w,q.h,10,RGBA(0,0,0,P.theme?16:44));
    stroke_rrect(q.x,q.y,q.w,q.h,10,searching?1.6f:.7f,searching?accent():T.hairline);
    icon("search",q.x+9,q.y+8,16,1.9f,T.muted);
    char label[160];
    snprintf(label,sizeof label,"%s%s",*query?query:searching?"":"Search Songs",searching?"|":"");
    char cut[156]; text_fit(F_REG,13,label,q.w-61,cut,sizeof cut);
    text(F_REG,13,q.x+31,q.y+8,searching||*query?T.text:T.muted,cut);
    if(*query) icon("x",q.x+q.w-23,q.y+8,16,2,T.muted);
}
static void compact_tabs(layout_t u) {
    rect_t t=u.tabs;
    fill_rrect(t.x,t.y,t.w,t.h,11,with_alpha(T.text,.055f));
    for(int j=0;j<2;j++) {
        int active=j==(filter==5);
        int x=t.x+j*95;
        if(active) {
            fill_rrect(x+2,t.y+2,91,t.h-4,9,P.theme?HEX(0xffffff):with_alpha(T.text,.14f));
            hairline_rrect(x+2,t.y+2,91,t.h-4,9,T.hairline_soft);
        }
        icon(j?"videobox":"music",x+(j?9:15),t.y+8,16,1.8f,active?accent():T.muted);
        text(F_SEMI,13,x+(j?30:36),t.y+8,active?T.text:T.muted,j?"YouTube":"Songs");
    }
    if(filter!=5 && u.list.w>=425) search_field(u.search);
}
static void sleep_control(rect_t r,int compact) {
    col_t ink=sleep_left?accent():T.muted;
    char remaining[20];
    snprintf(remaining,sizeof remaining,"%d min",sleep_left);
    if(compact) {
        fill_rrect(r.x,r.y,r.w,r.h,12,with_alpha(ink,.1f));
        text_c(F_SEMI,12,r.x+r.w/2,r.y+5,ink,sleep_left?remaining:"Sleep");
    } else {
        icon("moon",r.x+9,r.y+7,18,1.75f,ink);
        text(F_MED,12,r.x+37,r.y+9,ink,"Sleep Timer");
        text_r(F_MED,12,r.x+r.w-10,r.y+9,ink,sleep_left?remaining:"Off");
    }
}
static void sidebar(layout_t u) {
    rect_t s=u.side;
    col_t tint=P.theme?RGBA(247,248,252,195):RGBA(32,33,38,183);
    glass_rrect(s.x,s.y,s.w,s.h,14,P.tone==2?T.surface2:tint);
    hairline_rrect(s.x,s.y,s.w,s.h,14,T.glass_border);
    search_field(u.search);
    for(int i=0;i<6;i++) {
        int y=row_y(s,i);
        if(i==0 || i==3) text(F_SEMI,12,s.x+20,y-21,T.muted,i?"Locations":"Library");
        if(filter==i) {
            fill_rrect(s.x+10,y,s.w-20,32,10,with_alpha(T.text,P.theme?.085f:.11f));
            hairline_rrect(s.x+10,y,s.w-20,32,10,RGBA(255,255,255,27));
        }
        icon(symbols[i],s.x+20,y+7,18,1.75f,accent());
        text(filter==i?F_SEMI:F_MED,14,s.x+47,y+7,T.text,views[i]);
        if(i==0 && library.count) {
            char count[12]; snprintf(count,sizeof count,"%d",library.count);
            text_r(F_MED,12,s.x+s.w-22,y+9,T.muted,count);
        }
        if(i==3 && display.state!=SCANNING)
            fill_circle(s.x+s.w-26,y+16,3,display.shared?(P.theme?HEX(0x16914a):HEX(0x53d784)):T.faint);
    }
    int y=s.y+s.h-47;
    int top=u.automix.w?u.automix.y:u.sleep.y;
    if(top>s.y+380) line_h(s.x+18,top-6,s.w-36,T.hairline_soft);
    if(u.automix.w) {
        rect_t a=u.automix;
        int on=mix_on();
        icon("pulse",a.x+9,a.y+7,18,1.8f,on?accent():T.muted);
        text(F_MED,12,a.x+34,a.y+9,T.text,"AutoMix");
        int x=a.x+a.w-40;
        const char* modes[]={"Auto","3 s","6 s","10 s"};
        fill_rrect(x-47,a.y+6,40,20,7,with_alpha(T.text,.09f));
        text_c(F_SEMI,11,x-27,a.y+9,on?T.text:T.muted,modes[fade_mode()]);
        fill_rrect(x,a.y+7,31,18,9,on?accent():T.track);
        fill_circle(x+(on?22:9),a.y+16,7,HEX(0xffffff));
    }
    sleep_control(u.sleep,0);
    col_t test=display.index==-2 && player_playing()?accent():T.muted;
    icon("volume",s.x+19,y+8,18,1.7f,test);
    text(F_MED,12,s.x+47,y+10,test,player_available()?"Stereo Check":"No audio device");
}
// A printed sleeve for records without embedded artwork. Use the same
// motif in the empty library and the compact now-playing thumbnail.
static void sleeve(int x,int y,int size,float r) {
    grad_rrect(x,y,size,size,r,HEX(0xff9274),HEX(0xcd124f),155);
    grad_rrect(x,y,size,size,r,RGBA(255,25,86,150),RGBA(255,45,104,0),48);
    if(size>60) {
        for(int i=0;i<6;i++)
            stroke_circle(x+size*.5f,y+size*.5f,size*(.31f+.031f*i),1,RGBA(255,238,232,26));
    }
    app_glyph("music",x,y,size);
    hairline_rrect(x,y,size,size,r,RGBA(255,255,255,106));
}
static void art_at(int x,int y,int size,float r) {
    if(!album) { sleeve(x,y,size,r); return; }
    draw_scaled(album,x,y,size,size,r);
    hairline_rrect(x,y,size,size,r,RGBA(255,255,255,50));
}
static void pill(rect_t r,const char* ic,const char* name,int primary) {
    col_t fg=primary?HEX(0xffffff):accent();
    fill_rrect(r.x,r.y,r.w,r.h,18,primary?HEX(0xe9284e):with_alpha(T.text,.08f));
    float dx=(r.w-20-text_w(F_SEMI,13,name))*.5f;
    icon(ic,r.x+dx,r.y+8,18,1.9f,fg);
    text(F_SEMI,13,r.x+dx+22,r.y+9,fg,name);
}
static void mode_controls(layout_t u) {
    int mode=repeat_mode(),random=shuffle_on();
    const char* label=mode==REPEAT_ONE?"Repeat One":mode==REPEAT_ALL?"Repeat All":"Repeat Off";
    for(int j=0;j<2;j++) {
        rect_t r=j?u.shuffle:u.check;
        int active=j?random:mode!=REPEAT_OFF;
        col_t ink=active?accent():T.muted;
        fill_rrect(r.x,r.y,r.w,r.h,r.h*.5f,active?with_alpha(ink,.165f):with_alpha(T.text,.075f));
        int cy=r.y+r.h/2,sz=u.wide?13:12;
        const char* name=j?"Shuffle":label;
        int add=!j || random?18:0;
        if(add) {
            int x=r.x+(r.w-(int)text_w(F_SEMI,sz,name)-add)/2;
            icon(j?"check":"repeat",x,cy-8,16,2,ink);
        }
        text_c(F_SEMI,sz,r.x+(r.w+add)/2,cy-(u.wide?8:7),ink,name);
    }
    if(!u.wide) sleep_control(u.sleep,1);
}
static int blank_page(void) {
    return filter!=5 && !nsel && !display.total && display.state!=LOADING;
}
static void record_art(int cx,int y,int size) {
    float x=cx+size*.29f,cy=y+size*.5f,r=size*.48f;
    int left=cx-size*77/100;
    shadow(x-r,cy-r,2*r,2*r,r,6,14,-3,RGBA(10,4,18,86));
    grad_rrect(x-r,cy-r,2*r,2*r,r,HEX(0x48404d),HEX(0x100f18),138);
    stroke_circle(x,cy,r-1,1,RGBA(255,255,255,60));
    for(int j=0;j<12;j++)
        stroke_circle(x,cy,r*(.42f+j*.046f),.8f,RGBA(220,194,231,j%3?36:65));
    fill_circle(x,cy,r*.35f,HEX(0xfb596f));
    fill_circle(x,cy,r*.25f,HEX(0xfaa77f));
    fill_circle(x,cy,3,HEX(0x211726));
    shadow(left,y,size,size,size*.11f,8,21,-3,RGBA(21,0,14,110));
    sleeve(left,y,size,size*.11f);
}
static void empty_page(layout_t u,rect_t b) {
    rect_t action=u.action;
    int cx=u.x+u.list.w/2;
    int failed=display.state==ERROR;
    int scanning=display.state==SCANNING || (checked_empty==1 && !failed);
    int search=!!*query,other=library.count && !search;
    if(u.wide) {
        text_ls(F_BOLD,30,u.x,b.y+38,T.text,search?"Search Results":views[filter],-.8f);
        if(!scanning && filter!=4)
            text_r(F_MED,12,u.right,b.y+54,T.muted,display.shared?"Shared Folder connected":"Shared Folder offline");
        line_h(u.x,b.y+84,u.list.w,T.hairline_soft);
    }
    int title_y=action.y-91;
    int size=b.h>=540?144:b.h>=440?110:b.h>=330?72:0;
    if(size>0) {
        if(search) {
            int y=title_y-26-size/2;
            fill_circle(cx,y,size*.39f,with_alpha(accent(),.1f));
            icon("search",cx-size*.19f,y-size*.19f,size*.38f,1.6f,accent());
        } else record_art(cx,title_y-size-28,size);
    }
    const char* title="Add your first song";
    const char* tip="Put MP3 or WAV files in the Music folder next to Run.cmd.";
    if(scanning) {
        title="Looking for songs…"; tip="Checking the shared folder and this disk.";
    } else if(failed) {
        title="Playback unavailable"; tip=display.error;
    } else if(search) {
        title="No matching songs"; tip="Try another song title or clear your search.";
    } else if(filter==4) {
        title="No songs on this disk"; tip="Copy MP3 or WAV files to /MUSIC in Proxima.";
    } else if(!display.shared) {
        title="Shared Folder offline"; tip="Start Proxima with Run.cmd or add songs to /MUSIC.";
    } else if(filter==1 || filter==2) {
        title=filter==1?"No MP3 files":"No WAV files";
        tip=filter==1?"Add MP3 files to the Music folder next to Run.cmd.":"Add WAV files to the Music folder next to Run.cmd.";
    } else if(filter==3) title="Shared Folder is empty";
    else if(checked_empty==2) title="No songs found";
    text_c(F_BOLD,u.list.w>=440?24:20,cx,title_y,T.text,title);
    char lines[2][128];
    int n=text_wrap(F_REG,14,tip,u.list.w-8,lines,2);
    for(int i=0;i<n;i++) text_c(F_REG,14,cx,title_y+38+i*18,T.muted,lines[i]);
    if(!scanning) pill(action,search?"x":other?"music":"reload",
                       search?"Clear Search":other?"Show All Songs":"Refresh Library",1);
}
static void heading(layout_t u) {
    rect_t h=u.hero;
    char sub[100],cut[320];
    if(u.wide) {
        int x=u.play.x;
        shadow(h.x,h.y,h.h,h.h,11,7,21,-3,RGBA(0,0,0,85));
        art_at(h.x,h.y,h.h,11);
        int y=h.y+(h.h>160?15:2);
        const char* title=*display.title?display.title:*query?"Search Results":views[filter];
        float font=h.h>160?31:24;
        text_fit(F_BOLD,font,title,u.right-x-42,cut,sizeof cut);
        text_ls(F_BOLD,font,x,y,T.text,cut,-.9f);
        const char* state=display.state==IDLE?"Proxima Music":status_text();
        text_fit(F_MED,16,state,u.right-x-12,cut,sizeof cut);
        text(F_MED,16,x,y+(int)font+7,accent(),cut);
        if(h.h>=160) {
            if(display.rate) snprintf(sub,sizeof sub,"%s   ·   %u Hz   ·   %s",display.format,display.rate,display.channels==1?"Mono":"Stereo");
            else if(nsel) snprintf(sub,sizeof sub,"%d %s   ·   Local library",nsel,nsel==1?"song":"songs");
            else snprintf(sub,sizeof sub,"MP3 and WAV files");
            text(F_MED,13,x,y+67,T.muted,sub);
        }
        pill(u.play,player_playing()?"pause":"play",player_playing()?"Pause":"Play",1);
    } else if(nsel>u.rows) {
        icon("chevron-l",u.right-68,u.list.y-26,20,2,first?T.text:T.faint);
        icon("chevron-r",u.right-28,u.list.y-26,20,2,first+u.rows<nsel?T.text:T.faint);
    }
    mode_controls(u);
    rect_t r=u.refresh;
    fill_circle(r.x+16,r.y+16,15,with_alpha(T.text,.07f));
    icon("reload",r.x+8,r.y+8,16,2,accent());
}
static void songs_draw(layout_t u) {
    rect_t l=u.list; int x=l.x,right=u.right;
    char cut[290],buf[80];
    if(!nsel) {
        if (l.h<65) return;
        int y=l.y+l.h/2-21;
        line_h(x,l.y-1,l.w,T.hairline_soft);
        const char* a=library.count?"No matching songs":"Add music to your library";
        text_c(F_SEMI,18,x+l.w/2,y,T.text,a);
        const char* z=library.count?"Choose Songs or change your search.":"Put MP3 or WAV files in the Music folder next to Run.cmd.";
        text_fit(F_REG,13,z,l.w-4,cut,sizeof cut);
        text_c(F_REG,13,x+l.w/2,y+28,T.muted,cut);
        return;
    }
    if(u.wide) {
        text(F_SEMI,12,x+12,l.y-22,T.muted,"#");
        text(F_SEMI,12,x+48,l.y-22,T.muted,"Title");
        text(F_SEMI,12,right-284,l.y-22,T.muted,"Location");
        text(F_SEMI,12,right-144,l.y-22,T.muted,"Format");
        if(nsel<=u.rows) text_r(F_SEMI,12,right-10,l.y-22,T.muted,"Size");
        else {
            icon("chevron-l",right-68,l.y-27,20,2,first?T.text:T.faint);
            icon("chevron-r",right-28,l.y-27,20,2,first+u.rows<nsel?T.text:T.faint);
        }
        line_h(x,l.y-1,l.w,T.hairline);
    }
    for(int row=0;row<u.rows && first+row<nsel;row++) {
        int i=selected[first+row], cy=l.y+row*u.rh+u.rh/2;
        track_t* t=&library.track[i];
        int on=display.index==i;
        if(on || !(row%2)) fill_rrect(x,cy-u.rh/2+1,l.w,u.rh-2,7,
            on?with_alpha(accent(),.12f):with_alpha(T.text,.038f));
        col_t ink=on?accent():T.text;
        if(on) icon(player_playing()?"volume":"play",x+9,cy-9,18,1.8f,ink);
        else { snprintf(buf,sizeof buf,"%d",first+row+1); text_c(F_REG,12,x+18,cy-7,T.muted,buf); }
        char title[256]; snprintf(title,sizeof title,"%s",t->file.name);
        char* ext=strrchr(title,'.'); int wav=ext&&!strcasecmp(ext,".wav");
        if(ext) *ext=0;
        text_fit(F_MED,14,title,l.w-(u.wide?348:135),cut,sizeof cut);
        text(F_MED,14,x+48,cy-9,ink,cut);
        if(u.wide) {
            text(F_REG,13,right-284,cy-8,T.muted,t->host?"Shared Folder":"On This Disk");
            text(F_REG,12,right-144,cy-7,T.muted,wav?"WAV":"MP3");
        }
        snprintf(buf,sizeof buf,"%.1f MB",t->file.bytes/1048576.);
        text_r(F_REG,12,right-10,cy-7,T.muted,buf);
    }
}
static void transport(layout_t u) {
    rect_t r=u.strip;
    int y=u.cy,large=u.list.w>=565,x=r.x+31;
    shadow(r.x,r.y,r.w,r.h,26,5,16,-3,RGBA(0,0,0,P.theme?35:90));
    grad_rrect(r.x,r.y,r.w,r.h,26,P.theme?HEX(0xfafafa):HEX(0x39393e),P.theme?HEX(0xeaeaf0):HEX(0x2c2c31),155);
    hairline_rrect(r.x,r.y,r.w,r.h,26,P.theme?RGBA(0,0,0,36):RGBA(255,255,255,66));
    icon("prev",x-11,y-11,22,2,nsel?T.text:T.faint);
    icon(player_playing()?"pause":"play",x+23,y-15,30,2,T.text);
    icon("next",x+65,y-11,22,2,nsel?T.text:T.faint);
    if(large) {
        line_v(x+105,y-16,32,T.hairline);
        art_at(x+125,y-21,42,7);
    }
    if(u.list.w>=500) {
        icon(P.volume?"volume":"volume-x",u.volume.x-29,y-9,18,1.9f,T.muted);
        bar(u.volume,P.volume*.01f,T.text,1);
    }
    char cut[300],s[42],t[42],time[100];
    uint64_t pos=scrub==1?preview:display.position;
    stamp(s,sizeof s,pos); stamp(t,sizeof t,display.total);
    snprintf(time,sizeof time,"%s / %s",s,t);
    int tw=display.total && u.seek.w>=198?text_w(F_REG,11,time)+12:0;
    if(tw) text_r(F_REG,11,u.seek.x+u.seek.w,y-12,T.muted,time);
    const char* title=display.state==ERROR?status_text():*display.title?display.title:"Not Playing";
    int blending=*display.transition && display.state==PLAYING;
    if(blending) title=display.transition;
    text_fit(F_SEMI,13,title,u.seek.w-tw,cut,sizeof cut);
    text(F_SEMI,13,u.seek.x,y-16,blending?accent():T.text,cut);
    bar(u.seek,display.total?(float)pos/display.total:0,T.text,display.total>0);
}
static rect_t video_rect(layout_t u,rect_t b) {
    int top=u.wide?32:86;
    return R(u.x,b.y+top,u.right-u.x,b.h-top-((display.total && *display.title)?92:20));
}
void player_draw(rect_t b) {
    layout_t u=layout(b);
    fill_rect(b,T.surface);
    col_t shade=P.theme?HEX(0xe5e7ee):HEX(0x33323b);
    if(filter!=5) shade=mix(T.surface,accent(),P.theme?.085f:.105f);
    grad_rrect(b.x,b.y,b.w,b.h*.56f,0,shade,T.surface,180);
    if(u.wide) sidebar(u); else compact_tabs(u);
    if(blank_page()) { empty_page(u,b); return; }
    if(filter==5) {
        video_draw(video_rect(u,b));
        if(!display.total || !*display.title) return;
    } else if (clip.y<u.strip.y-3) { heading(u); songs_draw(u); }
    transport(u);
}
static void adjacent(int step) {
    if(!nsel) return;
    first=-1;
    post(step>0?NEXT_SONG:PREV_SONG,0,NULL);
}
static void set_volume(int v) { player_volume(v); prefs_save(); }
static void toggle_current(void) {
    if(display.total || nsel) player_toggle();
}
int player_drag(int x,int release) {
    if (!scrub) return 0;
    int dx=x-scrub_rect.x;
    if(dx<0) dx=0;
    if(dx>scrub_rect.w) dx=scrub_rect.w;
    if(scrub==1) {
        preview=(uint64_t)dx*display.total/scrub_rect.w;
        if(release) post(SEEK,preview,NULL);
    } else {
        player_volume(dx*100/scrub_rect.w);
        if(release) prefs_save();
    }
    if(release) scrub=0;
    damage(scrub_strip);
    return 1;
}
int player_click(rect_t b,int x,int y) {
    layout_t u=layout(b); rect_t l=u.list;
    searching=0;
    if(!u.wide && in_rect(u.tabs,x,y)) {
        filter=x<u.tabs.x+u.tabs.w/2?0:5;
        query[0]=0; first=0;
        if(filter==5) video_enter(0);
    } else if((u.wide || (filter!=5 && l.w>=425)) && in_rect(u.search,x,y)) {
        if(x>u.search.x+u.search.w-30) { query[0]=0; first=0; }
        if(filter==5) { filter=0; first=0; }
        searching=1;
    } else if(u.wide && in_rect(u.side,x,y)) {
        if(u.automix.w && in_rect(u.automix,x,y)) {
            int dx=u.automix.x+u.automix.w-x;
            if(dx>=44 && dx<=88) cycle_fade();
            else toggle_mix();
        }
        else if(in_rect(u.sleep,x,y)) cycle_sleep();
        else if(y>u.side.y+u.side.h-49 && player_available()) { filter=0; post(CHECK,0,NULL); }
        else for(int i=0;i<6;i++) if(in_rect(R(u.side.x+10,row_y(u.side,i),u.side.w-20,34),x,y)) {
            filter=i; first=0; query[0]=0;
            if(i==5) video_enter(0);
            break;
        }
    } else if(blank_page()) {
        if(display.state!=SCANNING && checked_empty!=1 && in_rect(u.action,x,y)) {
            if(*query) query[0]=0;
            else if(library.count) filter=0;
            else { checked_empty=1; post(SCAN,0,NULL); }
            first=0;
        }
    } else if(filter==5 && (!in_rect(u.strip,x,y) || !display.total || !*display.title)) {
        video_click(video_rect(u,b),x,y);
    } else if(in_rect(u.strip,x,y)) {
        int delta=x-u.strip.x-31;
        if(delta<19) adjacent(-1);
        else if(delta<57) toggle_current();
        else if(delta<96) adjacent(1);
        else if(l.w>=500 && x>=u.volume.x-8) {
            scrub=2; scrub_rect=u.volume; scrub_strip=u.strip; player_drag(x,0);
        }
        else if(l.w>=500 && x>=u.volume.x-33) set_volume(P.volume?0:60);
        else if(x>=u.seek.x-5 && x<=u.seek.x+u.seek.w+5 && y>=u.seek.y-9 && display.total) {
            scrub=1; scrub_rect=u.seek; scrub_strip=u.strip; player_drag(x,0);
        }
    } else if(in_rect(u.refresh,x,y)) post(SCAN,0,NULL);
    else if(u.wide && in_rect(u.play,x,y)) toggle_current();
    else if(in_rect(u.check,x,y)) cycle_repeat();
    else if(in_rect(u.shuffle,x,y)) toggle_shuffle();
    else if(!u.wide && in_rect(u.sleep,x,y)) cycle_sleep();
    else if(in_rect(l,x,y)) {
        int j=(y-l.y)/u.rh;
        if(j<u.rows && first+j<nsel) {
            int i=selected[first+j];
            if(i==display.index && display.state!=ERROR) player_toggle(); else post(PLAY,i,NULL);
        }
    } else if(nsel>u.rows && y>=l.y-31 && y<l.y) {
        if(x>=u.right-42 && first+u.rows<nsel) first+=u.rows;
        else if(x>=u.right-83 && x<u.right-42 && first>0) first=first>=u.rows?first-u.rows:0;
    }
    return 1;
}
int player_key(char key) {
    if(filter==5) return video_key(key);
    if(searching) {
        size_t n=strlen(query);
        if(key=='\n') { searching=0; if(nsel) post(PLAY,selected[0],NULL); }
        else if(key=='\b') { if(n) query[n-1]=0; else searching=0; }
        else if(key>=32 && n+1<sizeof query) { query[n]=key; query[n+1]=0; }
        first=0; return 1;
    }
    switch(key) {
    case 'y': filter=5; video_enter(0); break;
    case ' ': case '\n': toggle_current(); break;
    case 'n': adjacent(1); break;
    case 'p': adjacent(-1); break;
    case 's': case 'S': toggle_shuffle(); break;
    case 'o': case 'O': cycle_repeat(); break;
    case 'm': case 'M': cycle_sleep(); break;
    case 'a': case 'A': toggle_mix(); break;
    case 'c': case 'C': cycle_fade(); break;
    case 'r': post(SCAN,0,NULL); break;
    case '[': if(first>0) first=first>=page_size?first-page_size:0; break;
    case ']': if(first+page_size<nsel) first+=page_size; break;
    case 't': post(CHECK,0,NULL); break;
    case '/': searching=1; break;
    case 'j': post(SEEK,display.position>5*RATE?display.position-5*RATE:0,NULL); break;
    case 'l': post(SEEK,display.position+5*RATE,NULL); break;
    case '+': case '=': set_volume(P.volume+5); break;
    case '-': set_volume(P.volume-5); break;
    default: return 0;
    }
    return 1;
}

// --- For the island and the lock screen (stage 76) ------------------------------------------
// What is playing, read from the same published state the window draws from.
int player_active(void) { return (display.state==PLAYING || display.state==PAUSED) && *display.title; }
unsigned player_seconds(void) { return (unsigned)(display.position/RATE); }
unsigned player_length(void) { return (unsigned)(display.total/RATE); }
// the loudest sample just played, 0..1 (it falls away between chunks)
float player_level(void) { return display.state==PLAYING ? display.peak/32768.f : 0; }
void player_step(int step) { adjacent(step); }
// the cover as the window shows it (the sleeve when the song has none)
void player_art(int x,int y,int size,float r) { art_at(x,y,size,r); }
