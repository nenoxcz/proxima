// Notes. The list and the editor share a first-line title. All offsets
// refer to UTF-8 bytes, including cursor placement across soft line breaks.
#include "desk.h"
#include "korean.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

enum { LIMIT=48, CAP=4096, EDIT=0, SEARCH=1 };
typedef struct { char body[CAP],date[24]; int pinned; } note_t;
typedef struct { uint32_t magic,gen,count,index; } header_t;
typedef struct { int start,end,y,heading; } line_t;
typedef struct {
    rect_t body,side,add,search,editor,lang,pin,trash,save,prev,next,up,down,ok,cancel;
    int page,rows,rh,last_top;
} notes_layout_t;
static note_t notes[LIMIT];
static int count,current,pos,top,offset,follow,loaded,dirty,failed,blocked;
static int focus,confirm,shortcuts,korean,full;
static unsigned generation;
static uint64_t last_edit,first_edit;
static char query[128],directory[96],composing[8];
static line_t lines[CAP+1];
static int nlines,ids[LIMIT],matches,caret_row;
// A wrap boundary has two visual positions for the same byte offset.
static int mark,qpos,qmark,trailing;
static float goal=-1;
// Each undo step swaps its contents with the live editor. Only the current
// note needs history, which is never serialized into either snapshot.
enum { HISTORY=32 };
typedef struct { char text[CAP]; int pos,mark,trailing; } edit_t;
static edit_t history[HISTORY];
static int hist_first,undo_count,redo_count,group;
static rect_t last_body;
static col_t gold(void) { return P.theme?HEX(0x996000):HEX(0xffcd58); }
static int min_i(int a,int b) { return a<b?a:b; }
static int max_i(int a,int b) { return a>b?a:b; }

// Search, title and body share one set of metrics across drawing and input.
// Leading includes room for the composition underline below a syllable.
typedef struct { int body,title,body_step,title_step,side; } type_scale_t;
static const type_scale_t scales[]={
    {16,24,25,32,15}, {18,27,29,36,16}, {14,21,22,28,14}
};
static const type_scale_t* scale(void) {
    return &scales[P.read_size==1?1:P.read_size==2?2:0];
}
static int type_size(int heading) {
    return heading<0?13:heading?scale()->title:scale()->body;
}
static int text_box(int heading) {
    return type_size(heading)+(heading<0?4:heading?6:5);
}

// The previous complete generation stays readable if a write is interrupted.
// A trailer commits the exact record count and catches a truncated snapshot.
static void filename(char* out,int slot) { snprintf(out,120,"%sNOTES%d.DAT",directory,slot); }
static int read_slot(int slot,header_t* h,int apply) {
    char path[120]; filename(path,slot);
    FILE* f=fopen(path,"rb");
    if(!f) return 0;
    int ok=fread(h,1,sizeof *h,f)==sizeof *h && h->magic==0x31584e50 &&
           h->gen && h->count>0 && h->count<=LIMIT && h->index<h->count;
    for(unsigned i=0;ok && i<h->count;i++) {
        note_t temp={0}; uint32_t len=0;
        ok=fread(&len,1,4,f)==4 && len<CAP &&
           fread(&temp.pinned,1,4,f)==4 && fread(temp.date,1,sizeof temp.date,f)==sizeof temp.date &&
           !temp.date[sizeof temp.date-1] && fread(temp.body,1,len,f)==len && strlen(temp.body)==len;
        if(ok && apply) notes[i]=temp;
    }
    header_t tail;
    ok=ok && fread(&tail,1,sizeof tail,f)==sizeof tail && !memcmp(&tail,h,sizeof tail);
    fclose(f);
    return ok?1:-1;
}
static void save(void) {
    if(!dirty || blocked) return;
    header_t h={0x31584e50,generation+1,(unsigned)count,(unsigned)current};
    char path[120]; filename(path,h.gen&1);
    FILE* f=fopen(path,"wb");
    int ok=f && fwrite(&h,1,sizeof h,f)==sizeof h;
    for(int i=0;ok && i<count;i++) {
        note_t* n=&notes[i];
        uint32_t len=strlen(n->body);
        ok=fwrite(&len,1,4,f)==4 && fwrite(&n->pinned,1,4,f)==4 &&
           fwrite(n->date,1,sizeof n->date,f)==sizeof n->date && fwrite(n->body,1,len,f)==len;
    }
    if(f) {
        ok=ok && fwrite(&h,1,sizeof h,f)==sizeof h && !fflush(f) && !fsync(fileno(f));
        if(fclose(f)) ok=0;
    }
    if(ok) { generation=h.gen; dirty=0; }
    failed=!ok;
}
static void select_note(int index) {
    current=index; pos=strlen(notes[current].body); top=0; follow=1;
    focus=EDIT; composing[0]=0; confirm=shortcuts=full=0;
    mark=pos; qmark=qpos=strlen(query); trailing=group=0; goal=-1;
    hist_first=undo_count=redo_count=0;
}
static void load(void) {
    char dir[96];
#ifdef DESK_HOST
    strcpy(dir,"./");
#else
    if(si.users && !si.session[0]) { blocked=1; return; }
    if(si.users) snprintf(dir,sizeof dir,"/HOME/%s/",si.session);
    else if(loaded && strncmp(directory,"/HOME/",6)) { blocked=0; return; }
    else {
        struct stat st;
        strcpy(dir,!stat("/APPS/PROXIMA.DESKTOP",&st) && S_ISDIR(st.st_mode)?"/APPS/PROXIMA.DESKTOP/":"/");
    }
#endif
    if(loaded && !strcmp(dir,directory)) { blocked=0; return; }
    if(loaded && dirty) { save(); if(dirty) { blocked=1; return; } }
    strcpy(directory,dir);
    memset(notes,0,sizeof notes);
    count=1; generation=dirty=failed=offset=0; query[0]=0;
    header_t a,b;
    int x=read_slot(0,&a,0),y=read_slot(1,&b,0);
    int slot=y>0 && (x<=0 || b.gen>a.gen);
    if(x>0 || y>0) {
        header_t h;
        if(read_slot(slot,&h,1)!=1) { blocked=1; loaded=0; return; }
        count=h.count; generation=h.gen; select_note(h.index);
    } else {
        if(x<0 || y<0) { blocked=1; loaded=0; return; }
        select_note(0);
    }
    loaded=1; blocked=0;
}
int notes_recent(char* title,int size) {
    load();
    if(title && size>0) {
        const char* s=blocked?"":notes[current].body;
        int len=min_i(size-1,(int)strcspn(s,"\n"));
        while(len && (s[len]&0xc0)==0x80) len--;
        memcpy(title,s,len); title[len]=0;
    }
    int total=0;
    if(!blocked) for(int i=0;i<count;i++) total+=notes[i].body[0]!=0;
    return total;
}
static void changed(void) {
    int year,mo,d,wd,h,m;
    local_time(&year,&mo,&d,&wd,&h,&m);
    snprintf(notes[current].date,sizeof notes[current].date,"%04d-%02d-%02d  %02d:%02d",year,mo+1,d,h,m);
    last_edit=now_ms();
    if(!dirty || failed) first_edit=last_edit;
    dirty=follow=1; failed=full=0;
}
void notes_tick(void) {
    uint64_t t=now_ms();
    if(loaded && dirty && !failed && (t-last_edit>=400 || t-first_edit>=3000)) {
        save(); damage(last_body);
    }
}
void notes_close(void) {
    save();
    if(!dirty) { loaded=0; memset(notes,0,sizeof notes); memset(history,0,sizeof history); }
    else notify(A_NOTES,"Notes","Changes are still in memory. Reopen Notes to retry saving.");
}

static void capture(edit_t* e) {
    strcpy(e->text,notes[current].body);
    e->pos=pos; e->mark=mark; e->trailing=trailing;
}
static void remember(int kind) {
    if(kind && kind==group && now_ms()-last_edit<750) return;
    if(undo_count==HISTORY) {
        hist_first=(hist_first+1)%HISTORY;
        undo_count--;
    }
    capture(&history[(hist_first+undo_count)%HISTORY]);
    undo_count++; redo_count=0; group=kind;
}
static void undo(int redo) {
    if(focus!=EDIT || !(redo?redo_count:undo_count)) return;
    int i=(hist_first+undo_count-(redo?0:1))%HISTORY;
    edit_t swap={0};
    capture(&swap);
    strcpy(notes[current].body,history[i].text);
    pos=history[i].pos; mark=history[i].mark; trailing=history[i].trailing;
    history[i]=swap;
    undo_count+=redo?1:-1; redo_count+=redo?-1:1;
    composing[0]=0; goal=-1; group=0; changed();
}
static void type_key(unsigned key) {
    int find=focus==SEARCH,at=find?qpos:pos,anchor=find?qmark:mark;
    int cap=find?(int)sizeof query:CAP;
    char* s=find?query:notes[current].body;
    int lo=min_i(anchor,at),hi=max_i(anchor,at),len=strlen(s);
    if(key==PXK_CTRL_C || key==PXK_CTRL_X) {
        if(lo==hi) return;
        desk_copy(s+lo,hi-lo);
        if(key==PXK_CTRL_C) return;
    }
    // Stage the complete edit before committing. Oversized pastes and input
    // that would exceed the limit must leave the old selection intact.
    char tmp[CAP];
    int selected=lo!=hi,kind=0;
    if(!selected && key==PXK_DELETE) {
        if(!s[hi]) return;
        hi=kr_following(s,hi);
        kind=3;
    }
    memcpy(tmp,s,lo);
    memcpy(tmp+lo,s+hi,len-hi+1);
    at=lo;
    if(key==PXK_CTRL_V) {
        const char* cliptext=desk_paste();
        if(!cliptext || !*cliptext) return;
        int n=strlen(cliptext);
        if(len-hi+lo+n>=cap) { full=1; return; }
        memmove(tmp+lo+n,tmp+lo,len-hi+1);
        for(int i=0;i<n;i++) {
            char c=cliptext[i];
            if(c=='\r' && cliptext[i+1]=='\n') continue;
            if(c=='\r') c='\n';
            tmp[at++]=(unsigned char)c<32 && (find || c!='\n')?' ':c;
        }
        if(at<lo+n) memmove(tmp+at,tmp+lo+n,len-hi+1);
        composing[0]=0;
    } else if(key==PXK_CTRL_X || key==PXK_DELETE || (selected && key=='\b')) {
        composing[0]=0;
    } else {
        if(selected) composing[0]=0;
        int ok=korean_edit(tmp,cap,&at,composing,korean,(char)key);
        if(ok<0) { full=1; return; }
        if(!ok) return;
        if(key!='\n') kind=key=='\b'?2:1;
    }
    if(!find) remember(kind);
    strcpy(s,tmp);
    full=0; goal=-1;
    if(find) { qmark=qpos=at; offset=0; }
    else { pos=mark=at; trailing=0; changed(); }
}
static int match(const char* s) {
    if(!*query) return 1;
    for(;*s;s++) if(!strncasecmp(s,query,strlen(query))) return 1;
    return 0;
}
static void create_note(void) {
    if(count==LIMIT) { full=2; return; }
    query[0]=0; qpos=qmark=offset=0;
    if(notes[current].body[0]) {
        memmove(notes+1,notes,count*sizeof *notes);
        memset(notes,0,sizeof *notes); count++;
        select_note(0); changed();
    } else select_note(current);
}
static void remove_note(void) {
    memmove(notes+current,notes+current+1,(count-current-1)*sizeof *notes);
    memset(&notes[--count],0,sizeof *notes);
    if(!count) count=1;
    query[0]=0; offset=0; select_note(min_i(current,count-1));
    dirty=1; failed=0; save();
}
static void pin_note(void) { notes[current].pinned^=1; offset=0; changed(); }
static float width(const char* s,int start,int end,int heading) {
    char copy[CAP];
    memcpy(copy,s+start,end-start); copy[end-start]=0;
    return text_w(heading>0?F_BOLD:F_REG,type_size(heading),copy);
}
// Shared by mouse placement and vertical moves. Always return a UTF-8 boundary.
static int nearest(const char* s,line_t l,float x) {
    float before=0;
    int at=l.start;
    while(at<l.end) {
        int next=kr_following(s,at);
        float after=width(s,l.start,next,l.heading);
        if(x<(before+after)/2) break;
        at=next; before=after;
    }
    return at;
}
static int wrap(int w) {
    static int cached_width,cached_face,cached_contrast;
    static const type_scale_t* cached_scale;
    static char cached_body[CAP];
    const char* s=notes[current].body;
    const type_scale_t* t=scale();
    int at=0,cursor=0,y=0,heading=1;
    if(cached_scale!=t || cached_width!=w || cached_face!=P.ui_face || cached_contrast!=P.high_contrast) {
        goal=-1; follow=1; nlines=0;
        cached_face=P.ui_face; cached_contrast=P.high_contrast;
    }
    if(nlines && cached_width==w && !strcmp(cached_body,s)) {
        while(cursor+1<nlines && pos>=lines[cursor+1].start) cursor++;
        return cursor;
    }
    strcpy(cached_body,s); cached_width=w; cached_scale=t;
    nlines=0;
    for(;;) {
        int start=at,space=-1,prev=at;
        float pen=0;
        while(s[at] && s[at]!='\n') {
            int next=kr_following(s,at);
            // A glyph pair preserves kerning without remeasuring the entire prefix.
            pen+=width(s,prev,next,heading);
            if(prev!=at) pen-=width(s,prev,at,heading);
            if(at>start && pen>w-3) {
                if(space>start) at=space;
                break;
            }
            if(s[at]==' ') space=next;
            prev=at; at=next;
        }
        if(start<=pos) cursor=nlines;
        lines[nlines++]=(line_t){start,at,y,heading};
        if(!s[at]) break;
        y+=heading?t->title_step:t->body_step;
        if(s[at]=='\n') {
            if(heading) y+=7;
            heading=0; at++;
        }
    }
    return cursor;
}
static int line_bottom(int row) {
    return lines[row].y+text_box(lines[row].heading)+1;
}
static int first_visible(int last,int available) {
    int first=last;
    while(first>0 && line_bottom(last)-lines[first-1].y<=available) first--;
    return first;
}
static notes_layout_t layout(rect_t b) {
    int sw=b.w>=680?222:b.w>=530?180:149;
    int x=b.x+sw,right=b.x+b.w,y=b.y,bottom=y+b.h,pad=b.w>=620?23:13;
    notes_layout_t u={.body=b,.side=R(b.x,y,sw,b.h)};
    u.add=R(x-43,y+11,30,30);
    u.search=R(b.x+11,y+54,sw-22,31);
    u.rh=(b.h>=355?62:51)+2*(scale()->side-15);
    u.page=max_i(1,(b.h-137)/u.rh);
    u.prev=R(x-78,bottom-37,30,28); u.next=R(x-44,bottom-37,30,28);
    u.save=R(x+pad,y+11,99,30);
    u.lang=R(right-pad-121,y+11,44,30);
    u.pin=R(right-pad-69,y+11,30,30); u.trash=R(right-pad-30,y+11,30,30);
    u.editor=R(x+pad,y+67,right-x-2*pad,b.h-109);
    u.up=R(right-pad-66,bottom-36,30,28); u.down=R(right-pad-30,bottom-36,30,28);
    u.ok=R(right-pad-74,y+10,74,32); u.cancel=R(right-pad-143,y+10,65,32);
    matches=0;
    for(int p=1;p>=0;p--) for(int i=0;i<count;i++)
        if(!!notes[i].pinned==p && match(notes[i].body)) ids[matches++]=i;
    if(offset>=matches) offset=max_i(0,matches-u.page);
    int caret=wrap(u.editor.w);
    if(trailing && caret && lines[caret-1].end==pos) caret--;
    else trailing=0;
    caret_row=caret;
    u.last_top=first_visible(nlines-1,u.editor.h);
    if(follow) {
        top=max_i(first_visible(caret,u.editor.h),min_i(top,caret));
        follow=0;
    }
    top=max_i(0,min_i(top,u.last_top));
    u.rows=1;
    while(top+u.rows<nlines && line_bottom(top+u.rows)-lines[top].y<=u.editor.h) u.rows++;
    return u;
}
static void move_cursor(unsigned key) {
    int find=focus==SEARCH;
    int at=find?qpos:pos,anchor=find?qmark:mark;
    const char* s=find?query:notes[current].body;
    int shift=key==PXK_SHIFT_LEFT || key==PXK_SHIFT_RIGHT || key==PXK_SHIFT_UP || key==PXK_SHIFT_DOWN;
    int vertical=key==PXK_UP || key==PXK_SHIFT_UP || key==PXK_DOWN || key==PXK_SHIFT_DOWN ||
                 key==PXK_PAGE_UP || key==PXK_PAGE_DOWN;
    composing[0]=0; group=0; full=0;
    if(!vertical) goal=-1;
    int end=0;
    if(key==PXK_LEFT || key==PXK_SHIFT_LEFT)
        at=(!shift && anchor!=at)?min_i(at,anchor):kr_previous(s,at);
    else if(key==PXK_RIGHT || key==PXK_SHIFT_RIGHT)
        at=(!shift && anchor!=at)?max_i(at,anchor):kr_following(s,at);
    else if(find) {
        at=(key==PXK_HOME || key==PXK_UP || key==PXK_SHIFT_UP || key==PXK_PAGE_UP)?0:(int)strlen(s);
    } else {
        notes_layout_t u=layout(last_body);
        int row=caret_row;
        if(key==PXK_HOME) at=lines[row].start;
        else if(key==PXK_END) { at=lines[row].end; end=1; }
        else {
            if(goal<0) goal=width(s,lines[row].start,at,lines[row].heading);
            int up=key==PXK_UP || key==PXK_SHIFT_UP || key==PXK_PAGE_UP;
            int step=(key==PXK_PAGE_UP || key==PXK_PAGE_DOWN)?u.rows:1;
            int dest=max_i(0,min_i(nlines-1,row+(up?-step:step)));
            if(dest==row) at=up?0:(int)strlen(s);
            else at=nearest(s,lines[dest],goal);
            end=at==lines[dest].end;
        }
    }
    if(find) { qpos=at; if(!shift) qmark=qpos; }
    else { pos=at; if(!shift) mark=pos; follow=1; trailing=end; }
}
static float query_left(rect_t q) {
    float left=q.x+28;
    if(focus==SEARCH) {
        float dx=width(query,0,qpos,-1)+3-(q.w-51);
        if(dx>0) left-=dx;
    }
    return left;
}
static void highlight(const char* s,line_t l,float x,int y,int a,int b) {
    int heading=l.heading;
    int lo=max_i(l.start,min_i(a,b)),hi=min_i(l.end,max_i(a,b));
    int newline=heading>=0 && s[l.end]=='\n' && max_i(a,b)>l.end;
    if(lo>hi || (lo==hi && !newline)) return;
    float left=x+width(s,l.start,lo,heading);
    float right=x+width(s,l.start,hi,heading)+(newline?7:0);
    if(right>left) fill_rrect(left,y,right-left,text_box(heading),2,with_alpha(gold(),P.theme?.25f:.35f));
}
static rect_t item(notes_layout_t u,int i) {
    return R(u.side.x+7,u.side.y+96+i*u.rh,u.side.w-14,u.rh-3);
}
static void symbol(rect_t r,const char* name,col_t color) {
    icon(name,r.x+r.w/2-9,r.y+r.h/2-9,18,1.85f,color);
}
static line_t search_line(void) { return (line_t){0,(int)strlen(query),0,-1}; }
static void preview(char* out,const char* s) {
    int n=min_i((int)strcspn(s,"\n"),112);
    while(n && (s[n]&0xc0)==0x80) n--;
    memcpy(out,s,n); out[n]=0;
}
static void sidebar(notes_layout_t u) {
    rect_t s=u.side,q=u.search;
    glass_rrect(s.x,s.y,s.w,s.h,0,P.tone==2?T.surface2:P.theme?RGBA(244,242,237,203):RGBA(37,36,34,203));
    line_v(s.x+s.w-1,s.y,s.h,T.hairline);
    text_ls(F_BOLD,21,s.x+16,s.y+13,T.text,"Notes",-.6f);
    fill_circle(u.add.x+15,u.add.y+15,14,HEX(0xffcf58));
    symbol(u.add,"plus",HEX(0x442d00));
    fill_rrect(q.x,q.y,q.w,q.h,9,with_alpha(T.text,.074f));
    if(focus==SEARCH) stroke_rrect(q.x,q.y,q.w,q.h,9,1.5f,gold());
    icon("search",q.x+8,q.y+7,16,2,T.muted);
    char str[270],cut[260];
    if(focus==SEARCH) {
        float left=query_left(q);
        clip_push(R(q.x+28,q.y,q.w-51,q.h));
        highlight(query,search_line(),left,q.y+7,qpos,qmark);
        text(F_REG,13,left,q.y+8,T.text,query);
        fill_rrect(left+width(query,0,qpos,-1),q.y+7,1.5f,17,1,gold());
        clip_pop();
    } else {
        text_fit(F_REG,13,*query?query:"Search",q.w-51,cut,sizeof cut);
        text(F_REG,13,q.x+28,q.y+8,*query?T.text:T.muted,cut);
    }
    if(*query) icon("x",q.x+q.w-21,q.y+8,15,2,T.muted);
    for(int i=0;i<u.page && offset+i<matches;i++) {
        int index=ids[offset+i],on=index==current;
        note_t* n=&notes[index]; rect_t r=item(u,i);
        if(on) fill_rrect(r.x,r.y,r.w,r.h,10,P.theme?HEX(0xffe4a1):RGBA(231,170,46,53));
        else if(i && ids[offset+i-1]!=current) line_h(r.x+10,r.y-2,r.w-20,T.hairline_soft);
        int sz=scale()->side,second=sz+7;
        int x=r.x+12,y=r.y+(r.h-second-sz-1)/2;
        if(n->pinned) icon("star-on",r.x+r.w-27,y+1,15,1.5f,gold());
        size_t len=strcspn(n->body,"\n");
        preview(str,len?n->body:"New Note");
        text_fit(F_SEMI,sz,str,r.w-(n->pinned?43:24),cut,sizeof cut);
        text(F_SEMI,sz,x,y,T.text,cut);
        const char* rest=n->body+len;
        while(*rest=='\n') rest++;
        preview(str,*rest?rest:*n->date?n->date:"Empty");
        text_fit(F_REG,sz-2,str,r.w-23,cut,sizeof cut);
        text(F_REG,sz-2,x,y+second,on?mix(T.muted,T.text,.28f):T.muted,cut);
    }
    if(!matches) text_c(F_MED,13,s.x+s.w/2,s.y+118,T.muted,"No results");
    snprintf(str,sizeof str,"%d %s",matches,matches==1?"note":"notes");
    text(F_REG,12,s.x+15,u.prev.y+7,T.muted,str);
    symbol(u.prev,"chevron-l",offset?gold():T.faint);
    symbol(u.next,"chevron-r",offset+u.page<matches?gold():T.faint);
}
static void editor(notes_layout_t u) {
    char* s=notes[current].body;
    rect_t e=u.editor;
    clip_push(e);
    if(!*s) {
        text(F_BOLD,scale()->title,e.x,e.y,T.faint,"New Note");
        text(F_REG,scale()->body,e.x,e.y+scale()->title_step+7,T.muted,
             e.w>=375?"Start typing. The first line is your title.":"Press Enter for the body.");
    }
    for(int i=top;i<top+u.rows && i<nlines;i++) {
        line_t l=lines[i];
        int y=e.y+l.y-lines[top].y,box=text_box(l.heading);
        char tmp[CAP]; memcpy(tmp,s+l.start,l.end-l.start); tmp[l.end-l.start]=0;
        if(focus==EDIT && mark!=pos) highlight(s,l,e.x,y,pos,mark);
        text(l.heading?F_BOLD:F_REG,type_size(l.heading),e.x,y,T.text,tmp);
        if(focus==EDIT && !confirm && i==caret_row) {
            float x=e.x+width(s,l.start,pos,l.heading);
            fill_rrect(x,y+1,1.7f,box-2,1,gold());
            if(*composing && pos>l.start) {
                float left=e.x+width(s,l.start,kr_previous(s,pos),l.heading);
                line_h((int)left,y+box-1,max_i(1,(int)x-(int)left),gold());
            }
        }
    }
    clip_pop();
}
void notes_draw(rect_t b) {
    last_body=b; load(); fill_rect(b,T.surface);
    if(blocked) { text_c(F_MED,14,b.x+b.w/2,b.y+b.h/2,T.muted,"Notes unavailable for this session"); return; }
    notes_layout_t u=layout(b); note_t* n=&notes[current];
    sidebar(u);
    int x=u.editor.x,y=b.y;
    line_h(x,y+51,u.editor.w,T.hairline_soft);
    if(confirm) {
        text(F_SEMI,14,x,y+18,T.text,"Delete note?");
        text_c(F_MED,13,u.cancel.x+32,y+18,T.muted,"Cancel");
        fill_rrect(u.ok.x,u.ok.y,u.ok.w,u.ok.h,10,HEX(0xd93442));
        text_c(F_SEMI,13,u.ok.x+37,y+18,HEX(0xffffff),"Delete");
    } else {
        const char* label=failed?"Retry Save":dirty?"Save Now":generation?"Saved":"AutoSave";
        icon(failed?"reload":dirty?"clock":"check",x,y+17,18,1.9f,failed?HEX(0xfb5d60):gold());
        text(F_MED,13,x+23,y+18,failed?HEX(0xfb5d60):T.muted,label);
        if(u.editor.w>=420 && n->date[0]) text_c(F_REG,12,x+u.editor.w/2-18,y+19,T.muted,n->date);
        fill_rrect(u.lang.x,u.lang.y+1,u.lang.w,28,9,with_alpha(gold(),korean?.23f:.10f));
        text_c(F_SEMI,13,u.lang.x+22,y+18,gold(),korean?"한":"EN");
        symbol(u.pin,n->pinned?"star-on":"star",gold()); symbol(u.trash,"trash",T.muted);
    }
    editor(u);
    int chars=0,selected=0;
    for(int i=0;n->body[i];i=kr_following(n->body,i)) {
        chars++;
        if(focus==EDIT && i>=min_i(pos,mark) && i<max_i(pos,mark)) selected++;
    }
    char footer[100];
    if(full) strcpy(footer,full==2?"Note limit reached":focus==SEARCH?"Search is too long":"Text limit reached");
    else if(failed) strcpy(footer,"Not saved · Retry Save");
    else if(selected) {
        snprintf(footer,sizeof footer,"%d selected    ·    Ctrl+C to copy    ·    Ctrl+X to cut",selected);
        if(text_w(F_REG,12,footer)>u.editor.w-72)
            snprintf(footer,sizeof footer,"%d selected  ·  Ctrl+C",selected);
    } else {
        snprintf(footer,sizeof footer,"%d characters    ·    Tab for shortcuts    ·    Ctrl+Space for %s",chars,korean?"English":"한글");
        if(text_w(F_REG,12,footer)>u.editor.w-72)
            snprintf(footer,sizeof footer,"%d characters    ·    Tab for shortcuts",chars);
        if(text_w(F_REG,12,footer)>u.editor.w-72)
            snprintf(footer,sizeof footer,"%d chars   ·   Tab for keys",chars);
    }
    line_h(x,u.down.y-6,u.editor.w,T.hairline_soft);
    text(F_REG,12,x,u.down.y+7,failed?HEX(0xfb5d60):T.muted,footer);
    symbol(u.up,"chevron-u",top?gold():T.faint);
    symbol(u.down,"chevron-d",top+u.rows<nlines?gold():T.faint);
    if(shortcuts) {
        int w=min_i(u.editor.w,354),h=u.editor.h>=220?204:140;
        int px=x+(u.editor.w-w)/2,py=u.editor.y+(u.editor.h-h)/2;
        shadow(px,py,w,h,15,5,24,0,RGBA(0,0,0,90));
        fill_rrect(px,py,w,h,15,T.surface2);
        hairline_rrect(px,py,w,h,15,T.hairline);
        text(F_SEMI,14,px+14,py+12,T.text,"Choose a shortcut");
        const char* keys[]={"N   New","F   Search","S   Save","K   EN / 한","P   Star","D   Delete","H   Left","L   Right"};
        for(int j=0;j<8;j++) text(F_MED,13,px+14+(j%2)*w/2,py+39+23*(j/2),gold(),keys[j]);
        if(h>140) {
            line_h(px+14,py+133,w-28,T.hairline);
            text(F_REG,12,px+14,py+144,T.muted,"Shift + arrows to select");
            text(F_REG,12,px+14,py+162,T.muted,"Ctrl + C / X / V    Copy, cut, paste");
            text(F_REG,12,px+14,py+180,T.muted,"Ctrl + Z / Y         Undo, redo");
        }
    }
}
int notes_click(rect_t b,int x,int y) {
    load();
    if(blocked) return 1;
    last_body=b;
    notes_layout_t u=layout(b);
    composing[0]=0; group=full=0; goal=-1;
    if(shortcuts) { shortcuts=0; return 1; }
    if(confirm) {
        confirm=0;
        if(in_rect(u.ok,x,y)) remove_note();
        return 1;
    }
    if(in_rect(u.add,x,y)) create_note();
    else if(in_rect(u.search,x,y)) {
        float left=query_left(u.search);
        if(x>u.search.x+u.search.w-24) { query[0]=0; offset=0; }
        qpos=qmark=nearest(query,search_line(),x-left);
        focus=SEARCH;
    } else if(in_rect(u.lang,x,y)) korean=!korean;
    else if(in_rect(u.pin,x,y)) pin_note();
    else if(in_rect(u.trash,x,y)) confirm=1;
    else if(in_rect(u.save,x,y)) save();
    else if(in_rect(u.prev,x,y)) offset=max_i(0,offset-u.page);
    else if(in_rect(u.next,x,y)) { if(offset+u.page<matches) offset+=u.page; }
    else if(in_rect(u.up,x,y)) top=top?first_visible(top-1,u.editor.h):0;
    else if(in_rect(u.down,x,y)) top=min_i(u.last_top,top+u.rows);
    else if(in_rect(R(u.editor.x,u.down.y,u.editor.w-72,28),x,y)) shortcuts=1;
    else if(in_rect(u.side,x,y)) {
        for(int i=0;i<u.page && offset+i<matches;i++)
            if(in_rect(item(u,i),x,y)) { select_note(ids[offset+i]); break; }
    } else if(in_rect(u.editor,x,y)) {
        focus=EDIT;
        int row=top,ry=y-u.editor.y+lines[top].y;
        while(row+1<top+u.rows && ry>=lines[row+1].y) row++;
        line_t l=lines[row];
        pos=ry>line_bottom(row)+3?l.end:nearest(notes[current].body,l,x-u.editor.x);
        mark=pos; trailing=pos==l.end;
    }
    return 1;
}
int notes_key(char c) {
    load();
    if(blocked) return 1;
    if(confirm) { confirm=0; if(c=='\n') remove_note(); return 1; }
    if(c==27) {
        group=full=0; composing[0]=0;
        if(shortcuts) shortcuts=0;
        else if(focus==SEARCH || *query) {
            query[0]=0; qmark=qpos=offset=0; focus=EDIT; follow=1;
        } else mark=pos;
        return 1;
    }
    if(c=='\t') { composing[0]=0; group=0; shortcuts=!shortcuts; return 1; }
    if(shortcuts) {
        shortcuts=0;
        if(c>='A' && c<='Z') c+='a'-'A';
        switch(c) {
        case 'n': create_note(); break;
        case 'f': focus=SEARCH; query[0]=0; qpos=qmark=offset=0; break;
        case 'k': korean=!korean; break;
        case 'p': pin_note(); break;
        case 'd': confirm=1; break;
        case 's': save(); break;
        case 'h': case 'l':
            focus=EDIT; move_cursor(c=='h'?PXK_LEFT:PXK_RIGHT); break;
        }
        if((unsigned char)c<128) return 1;
    }
    if(focus==SEARCH && (c=='\n' || (c=='\b' && !*query))) {
        composing[0]=0; layout(last_body);
        if(matches && c=='\n') select_note(ids[0]);
        else focus=EDIT;
        return 1;
    }
    unsigned key=(unsigned char)c;
    switch(key) {
    case PXK_LEFT: case PXK_RIGHT: case PXK_UP: case PXK_DOWN:
    case PXK_HOME: case PXK_END: case PXK_PAGE_UP: case PXK_PAGE_DOWN:
    case PXK_SHIFT_LEFT: case PXK_SHIFT_RIGHT: case PXK_SHIFT_UP: case PXK_SHIFT_DOWN:
        move_cursor(key); break;
    case PXK_CTRL_A:
        composing[0]=0; group=trailing=0; goal=-1;
        if(focus==SEARCH) { qmark=0; qpos=strlen(query); }
        else { mark=0; pos=strlen(notes[current].body); follow=1; }
        break;
    case PXK_CTRL_F:
        composing[0]=0; group=0; focus=SEARCH; qpos=strlen(query); qmark=0;
        break;
    case PXK_CTRL_N: create_note(); break;
    case PXK_CTRL_S: group=0; save(); break;
    case PXK_CTRL_SPACE: composing[0]=0; group=0; korean=!korean; break;
    case PXK_CTRL_Z: case PXK_CTRL_Y: undo(key==PXK_CTRL_Y); break;
    case PXK_CTRL_C: case PXK_CTRL_V: case PXK_CTRL_X: case PXK_DELETE:
        type_key(key); break;
    default:
        if(key<128) type_key(key);
        break;
    }
    return 1;
}
