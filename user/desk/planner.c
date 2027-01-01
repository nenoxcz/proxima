// Native month calendar. The desktop routes input to a single Calendar window.
#include "desk.h"
#include "korean.h"
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

enum { TASK_LIMIT=512, TASK_BYTES=123 };
typedef struct { uint32_t date; uint8_t done; char label[TASK_BYTES]; } task_t;
_Static_assert(sizeof(task_t)==128,"calendar file record");
static task_t tasks[TASK_LIMIT];
static int loaded, readonly, count, selected, offset;
static int upcoming, focus_task=-1, agenda[TASK_LIMIT], agenda_count=-1;
static char composing[8];
static int korean;
static int editing=-1, confirming=-1;
static char draft[TASK_BYTES], path[96];
static const char* status;
static const char* const months[]={"","January","February","March","April","May","June",
                                    "July","August","September","October","November","December"};
static const char* const weekdays[]={"Sunday","Monday","Tuesday","Wednesday","Thursday","Friday","Saturday"};
static col_t red(void) { return P.theme?HEX(0xce2942):HEX(0xff6878); }

// Dates use YYYYMMDD on disk. The clock returns zero-based months.
static int today(void) {
    int y,m,d,w,h,min;
    local_time(&y,&m,&d,&w,&h,&min);
    return y*10000+(m+1)*100+d;
}
static int month_days(int y,int m) {
    const int days[]={0,31,28,31,30,31,30,31,31,30,31,30,31};
    return days[m]+(m==2 && !(y%4) && (y%100 || !(y%400)));
}
static int valid_date(int date) {
    int y=date/10000,m=date/100%100,d=date%100;
    return y>=1 && y<=9999 && m>=1 && m<=12 && d>=1 && d<=month_days(y,m);
}
static int weekday(int date) {
    const int start[]={0,0,3,2,5,0,3,5,1,4,6,2,4};
    int y=date/10000,m=date/100%100;
    if(m<3)y--;
    return (y+y/4-y/100+y/400+start[m]+date%100)%7;
}
static int shift_month(int date,int dir) {
    int y=date/10000,m=date/100%100+dir,d=date%100;
    if(m==0){m=12;y--;}
    if(m==13){m=1;y++;}
    if(y<1||y>9999)return 0;
    int max=month_days(y,m);
    return y*10000+m*100+(d<max?d:max);
}
static int cell_date(int first,int day) {
    int end=month_days(first/10000,first/100%100);
    if(day>=1 && day<=end)return first+day-1;
    int other=shift_month(first,day<1?-1:1);
    if(!other)return 0;
    if(day<=0)return other-1+month_days(other/10000,other/100%100)+day;
    return other-1+day-end;
}

// Sort indices once per change, keeping the file and the order within a day intact.
static void index_tasks(void) {
    if(agenda_count>=0)return;
    agenda_count=0;
    for(int i=0;i<count;i++)if(!tasks[i].done){
        int j=agenda_count++;
        while(j>0 && tasks[agenda[j-1]].date>tasks[i].date){
            agenda[j]=agenda[j-1];
            j--;
        }
        agenda[j]=i;
    }
}

static const char signature[8]="PXTASK1";
static void load_tasks(void) {
#ifndef DESK_HOST
    // A calendar can stay open across the lock screen and a change of user.
    // Keep drafts in the session where they were typed.
    static char owner[sizeof si.session];
    const char* user=si.users?si.session:"";
    if(strcmp(owner,user) || (si.users && !*user)) {
        loaded=0; count=offset=upcoming=0; focus_task=agenda_count=-1;
        composing[0]=draft[0]=0;
        editing=confirming=-1;
        snprintf(owner,sizeof owner,"%s",user);
        if(si.users && !*user) {
            selected=today(); readonly=1; status="Sign in to use Calendar";
            return;
        }
    }
#endif
    if(loaded)return;
    loaded=1; selected=today(); count=offset=upcoming=0;
    focus_task=agenda_count=-1;
    status=NULL;readonly=0;
#ifdef DESK_HOST
    strcpy(path,"planner.dat");
#else
    struct stat app;
    if(si.users)snprintf(path,sizeof path,"/HOME/%s/TASKS.DAT",si.session);
    else strcpy(path,!stat("/APPS/PROXIMA.DESKTOP",&app) && S_ISDIR(app.st_mode)?
                "/APPS/PROXIMA.DESKTOP/TASKS.DAT":"/TASKS.DAT");
#endif
    struct stat st;
    if(stat(path,&st))return;
    long size=(long)st.st_size-(long)sizeof signature;
    if(size<0 || size>(long)sizeof tasks || size%sizeof(task_t))goto bad;
    FILE* f=fopen(path,"rb");
    if(!f)goto bad;
    char header[sizeof signature];
    int ok=fread(header,1,sizeof header,f)==sizeof header && !memcmp(header,signature,sizeof header)
        && (!size || fread(tasks,1,(size_t)size,f)==(size_t)size);
    fclose(f);
    if(!ok)goto bad;
    int n=(int)(size/sizeof(task_t));
    for(int i=0;i<n;i++) {
        const task_t* t=&tasks[i];
        if(!valid_date((int)t->date) || t->done>1 || !t->label[0] || t->label[TASK_BYTES-1])goto bad;
        for(int k=0;t->label[k];k++)if((unsigned char)t->label[k]<32 || t->label[k]==127)goto bad;
    }
    count=n;
    return;
bad:
    readonly=1;
    status="Cannot read tasks";
}

int planner_today(char* first,int size,int* done) {
    load_tasks();
    uint32_t now=(uint32_t)today();
    int n=0,finished=0;
    const char* label="";
    for(int i=0;i<count;i++)if(tasks[i].date==now){
        n++;finished+=tasks[i].done;
        if(!tasks[i].done && !*label)label=tasks[i].label;
    }
    if(done)*done=finished;
    if(first && size>0){
        int len=(int)strlen(label);
        if(len>=size){
            len=size-1;
            while(len && (label[len]&0xc0)==0x80)len--;
        }
        memcpy(first,label,(size_t)len);
        first[len]=0;
    }
    return n;
}
// Stage the entire bounded document so a failed write never truncates the old one.
static int save_tasks(void) {
    char tmp[104];
    snprintf(tmp,sizeof tmp,"%s.tmp",path);
    FILE* f=fopen(tmp,"wb");
    if(!f)return 0;
    size_t size=(size_t)count*sizeof(task_t);
    int ok=fwrite(signature,1,sizeof signature,f)==sizeof signature &&
           (!size || fwrite(tasks,1,size,f)==size);
    if(fclose(f))ok=0;
    if(!ok || rename(tmp,path)){remove(tmp);return 0;}
#ifndef DESK_HOST
    // SYS_FSYNC(-1) drains the FAT directory commit after the rename.
    if(px_syscall1(50,-1)<0)status="Disk sync failed";
#endif
    return 1;
}
static void clear_input(void) {
    draft[0]=composing[0]=0;editing=confirming=-1;
    if(!readonly)status=NULL;
}
static void add_task(int per) {
    if(readonly)return;
    char* label=draft;
    while(*label==' ')label++;
    int n=(int)strlen(label);
    while(n && label[n-1]==' ')n--;
    if(!n){status="Type a task first";return;}
    if(editing<0 && count>=TASK_LIMIT){status="Task limit reached";return;}
    int i=editing<0?count:editing;
    task_t before=tasks[i];
    if(editing<0){
        tasks[i]=(task_t){.date=(uint32_t)selected};
        count++;
    }
    memset(tasks[i].label,0,sizeof tasks[i].label);
    memcpy(tasks[i].label,label,(size_t)n);
    status=NULL;
    if(!save_tasks()){
        if(editing<0)count--;
        tasks[i]=before;status="Could not save";return;
    }
    if(editing<0) {
        int last=0;
        for(int j=0;j<i;j++)last+=tasks[j].date==(uint32_t)selected;
        offset=last/per*per;
        agenda_count=-1;
    }
    focus_task=i;
    draft[0]=composing[0]=0;editing=confirming=-1;
}
static void change_task(int i,int erase) {
    if(readonly || i<0 || i>=count)return;
    task_t before=tasks[i];
    size_t tail=(size_t)(count-i-1)*sizeof(task_t);
    if(erase){memmove(tasks+i,tasks+i+1,tail);count--;}
    else tasks[i].done^=1;
    status=NULL;
    if(!save_tasks()){
        if(erase){memmove(tasks+i+1,tasks+i,tail);count++;}
        tasks[i]=before;status="Could not save";
    } else {
        agenda_count=focus_task=-1;
        if(erase){
            if(editing==i){editing=-1;draft[0]=composing[0]=0;}
            else if(editing>i)editing--;
        }
    }
    confirming=-1;
}

typedef struct {
    rect_t side,grid,back,home,next,input,language,save,clear,rows,prev_page,next_page;
    rect_t day_tab,upcoming_tab;
    int compact,gap,weeks,per,row_h,n,done,now,due,late;
    int dates[42],open[42],total[42],ids[TASK_LIMIT];
} layout_t;
static int page_size=1;
static void arrange(rect_t b,layout_t* v) {
    memset(v,0,sizeof *v);
    index_tasks();
    v->now=today();
    v->compact=b.h<385 || b.w<680;
    int gap=v->gap=v->compact?12:20;
    int sw=b.w*35/100;
    if(sw<216)sw=216;
    if(sw>384)sw=384;
    int right=b.x+b.w,split=right-sw;
    v->side=R(split,b.y,sw,b.h);
    int nav=b.y+(v->compact?12:20);
    v->next=R(split-gap-28,nav,28,29);
    v->home=R(v->next.x-64,nav,62,29);
    v->back=R(v->home.x-30,nav,28,29);
    int first=selected-selected%100+1,skip=weekday(first);
    v->weeks=(skip+month_days(first/10000,first/100%100)+6)/7;
    if(v->weeks<5)v->weeks=5;
    int top=v->compact?76:93;
    v->grid=R(b.x+gap,b.y+top,split-b.x-2*gap,b.h-top-(v->compact?34:46));
    for(int i=0;i<v->weeks*7;i++)v->dates[i]=cell_date(first,i-skip+1);
    for(int i=0;i<count;i++) {
        if(!tasks[i].done){
            v->due+=tasks[i].date==(uint32_t)v->now;
            v->late+=tasks[i].date<(uint32_t)v->now;
        }
        if(!upcoming && tasks[i].date==(uint32_t)selected){
            v->ids[v->n++]=i;v->done+=tasks[i].done;
        }
        for(int k=0;k<v->weeks*7;k++)if((uint32_t)v->dates[k]==tasks[i].date){
            v->total[k]++;v->open[k]+=!tasks[i].done;break;
        }
    }
    int y=b.y+(v->compact?104:127);
    v->input=R(split+gap,y,sw-2*gap,36);
    int left=v->input.w*40/100;
    v->day_tab=R(split+gap,nav,left,30);
    v->upcoming_tab=R(split+gap+left,nav,v->input.w-left,30);
    v->language=R(v->input.x+6,y+3,30,30);
    v->save=R(right-gap-33,y+3,30,30);
    v->clear=R(v->save.x-25,y+3,24,30);
    v->row_h=v->compact?36:44;
    int list_y=y+48;
    page_size=(b.y+b.h-list_y-40)/v->row_h;
    if(page_size<1)page_size=1;
    if(upcoming){
        v->n=agenda_count;
        list_y=y;
        v->row_h=v->compact?49:55;
    }
    v->rows=R(split+gap,list_y,sw-2*gap,b.y+b.h-list_y-40);
    v->per=v->rows.h/v->row_h;
    if(v->per<1)v->per=1;
    offset=(offset<v->n?offset:v->n?v->n-1:0)/v->per*v->per;
    v->prev_page=R(right-gap-58,b.y+b.h-35,28,26);
    v->next_page=R(right-gap-28,b.y+b.h-35,28,26);
}
static rect_t cell(const layout_t* v,int k) {
    rect_t r=v->grid;
    int a=k%7,c=k/7;
    return R(r.x+r.w*a/7,r.y+r.h*c/v->weeks,r.w*(a+1)/7-r.w*a/7,
             r.h*(c+1)/v->weeks-r.h*c/v->weeks);
}
static void nav_button(rect_t r,const char* glyph,int enabled) {
    fill_rrect(r.x,r.y,r.w,r.h,7,with_alpha(T.text,enabled?.07f:.03f));
    if(glyph)icon(glyph,r.x+(r.w-17)/2,r.y+(r.h-17)/2,17,2.2f,enabled?T.text:T.faint);
    else text_c(F_SEMI,13,r.x+r.w/2,r.y+6,red(),"Today");
}

static void calendar_draw(rect_t b,const layout_t* v) {
    rect_t g=v->grid;
    int y=selected/10000,m=selected/100%100,n=0,done=0;
    char date[40];
    int small=g.w<375;
    snprintf(date,sizeof date,small?"%.3s %d":"%s %d",months[m],y);
    text_ls(F_BOLD,small?19:24,g.x,v->back.y+(small?2:-1),T.text,date,-.7f);
    nav_button(v->back,"chevron-l",shift_month(selected,-1)!=0);
    nav_button(v->home,NULL,1);
    nav_button(v->next,"chevron-r",shift_month(selected,1)!=0);
    for(int j=0;j<7;j++){
        rect_t r=cell(v,j);
        snprintf(date,sizeof date,"%.3s",weekdays[j]);
        text_c(F_SEMI,v->compact?11:12,r.x+r.w/2,g.y-23,j==0?red():T.muted,date);
    }
    line_h(g.x,g.y,g.w,T.hairline);
    for(int k=0;k<7*v->weeks;k++){
        rect_t r=cell(v,k);
        int d=v->dates[k],active=d==selected,current=d==v->now,own=d/100==selected/100;
        int cx=r.x+r.w/2,cy=r.y+r.h/2-3;
        int radius=r.h<38?10:r.h<46?12:15;
        if(k%7==0)line_h(g.x,r.y+r.h-1,g.w,T.hairline_soft);
        if(!d)continue;
        if(own){n+=v->total[k];done+=v->total[k]-v->open[k];}
        col_t ink=own?(k%7==0?red():k%7==6?T.muted:T.text):T.faint;
        if(active){
            fill_rrect(r.x+3,r.y+3,r.w-6,r.h-7,9,with_alpha(red(),.07f));
            fill_circle(cx,cy,radius,HEX(0xea3b51));ink=HEX(0xffffff);
        }else if(current){
            stroke_circle(cx,cy,radius-.7f,1.5f,red());ink=red();
        }
        snprintf(date,sizeof date,"%d",d%100);
        int size=v->compact?13:15;
        text_c(active||current?F_BOLD:F_MED,size,cx,cy-(size+3)/2,ink,date);
        int dots=v->total[k]<3?v->total[k]:3;
        for(int q=0;q<dots;q++)
            fill_circle(cx+(2*q-dots+1)*3,cy+radius+4,1.9f,
                        q<v->open[k]?red():T.faint);
    }
    int foot=b.y+b.h-(v->compact?25:31);
    fill_circle(g.x+4,foot+7,3,red());
    snprintf(date,sizeof date,"%d open",n-done);
    text(F_MED,12,g.x+14,foot,T.muted,date);
    fill_circle(g.x+86,foot+7,3,T.faint);
    snprintf(date,sizeof date,"%d done",done);
    text(F_MED,12,g.x+96,foot,T.muted,date);
    if(n && g.w>365){
        int width=g.w-273;
        fill_rrect(g.x+174,foot+5,width,4,2,T.track);
        if(done)fill_rrect(g.x+174,foot+5,(float)width*done/n,4,2,red());
    }
    text_r(F_MED,12,g.x+g.w,foot,T.muted,"This month");
}

static void draw_agenda_row(const layout_t* v,int i,int cy) {
    int x=v->rows.x,w=v->rows.w;
    const task_t* t=&tasks[i];
    int d=(int)t->date,m=d/100%100;
    col_t accent=d<=v->now?red():T.muted;
    if(d==v->now)fill_rrect(x-5,cy-v->row_h/2+2,w+10,v->row_h-4,10,with_alpha(red(),.08f));
    stroke_circle(x+9,cy,8,1.5f,d<=v->now?red():T.muted);
    char buf[160];
    if(d==v->now)strcpy(buf,"Today");
    else if(d==cell_date(v->now-v->now%100+1,v->now%100+1))strcpy(buf,"Tomorrow");
    else if(d/10000!=v->now/10000)
        snprintf(buf,sizeof buf,"%.3s %d, %d%s",months[m],d%100,d/10000,d<v->now?"   ·   Overdue":"");
    else snprintf(buf,sizeof buf,"%.3s, %.3s %d%s",weekdays[weekday(d)],months[m],d%100,d<v->now?"   ·   Overdue":"");
    text(F_SEMI,11,x+26,cy-17,accent,buf);
    text_fit(F_MED,14,t->label,w-48,buf,sizeof buf);
    text(F_MED,14,x+26,cy-2,T.text,buf);
    icon("chevron-r",x+w-17,cy-8,16,2,T.muted);
    line_h(x+26,cy+v->row_h/2-1,w-26,T.hairline_soft);
}

static void sidebar_draw(const layout_t* v) {
    rect_t r=v->side,a=v->input,l=v->rows;
    int x=a.x,right=a.x+a.w;
    char s[160];
    fill_rect(r,mix(T.surface,T.surface2,.69f));
    line_v(r.x,r.y,r.h,T.hairline);
    rect_t day=v->day_tab,next=v->upcoming_tab,tab=upcoming?next:day;
    fill_rrect(x,day.y,a.w,day.h,9,with_alpha(T.text,.07f));
    fill_rrect(tab.x+2,tab.y+2,tab.w-4,tab.h-4,7,P.theme?HEX(0xffffff):T.surface3);
    text_c(F_SEMI,12,day.x+day.w/2,day.y+7,upcoming?T.muted:T.text,"Day");
    snprintf(s,sizeof s,"Upcoming  %d",agenda_count);
    text_c(F_SEMI,12,next.x+next.w/2,day.y+7,upcoming?T.text:T.muted,s);
    int top=day.y+day.h+(v->compact?5:11);
    if(upcoming){
        snprintf(s,sizeof s,"%d today   ·   %d overdue",v->due,v->late);
        text_ls(F_BOLD,v->compact?19:22,x,top,T.text,"Open tasks",-.55f);
        text(F_SEMI,12,x,top+(v->compact?25:29),v->late?red():T.muted,s);
    }else{
        snprintf(s,sizeof s,"%s%s",selected==v->now?"Today  ·  ":"",weekdays[weekday(selected)]);
        text(F_SEMI,12,x,top,red(),s);
        snprintf(s,sizeof s,"%s %d",months[selected/100%100],selected%100);
        text_ls(F_BOLD,v->compact?19:23,x,top+(v->compact?14:17),T.text,s,-.55f);
    }
    if(!upcoming && v->n){
        snprintf(s,sizeof s,"%d / %d",v->done,v->n);
        text_r(F_MED,12,right,top,T.muted,s);
        fill_rrect(x,a.y-12,a.w,3,1.5,T.track);
        if(v->done)fill_rrect(x,a.y-12,(float)a.w*v->done/v->n,3,1.5,red());
    }
    if(!upcoming){
        fill_rrect(a.x,a.y,a.w,a.h,11,T.surface);
        stroke_rrect(a.x+.5f,a.y+.5f,a.w-1,a.h-1,11,1,*draft||editing>=0?red():T.hairline);
        rect_t language=v->language,c=v->clear,p=v->save;
        fill_rrect(language.x,language.y+4,language.w,22,6,korean?with_alpha(red(),.15f):T.surface2);
        text_c(F_SEMI,11,language.x+language.w/2,a.y+11,korean?red():T.muted,korean?"KO":"EN");
        if(*draft || editing>=0)icon("x",c.x+3,c.y+6,17,2,T.muted);
        fill_rrect(p.x,p.y,p.w,p.h,8,*draft?HEX(0xe52f49):with_alpha(red(),.14f));
        icon(editing>=0?"check":"plus",p.x+5,p.y+5,20,2.5f,*draft?HEX(0xffffff):red());
        int tx=language.x+language.w+8;
        if(!*draft)text(F_REG,13,tx,a.y+9,T.muted,editing>=0?"Edit task":"New task");
        else {
            int i=0;
            while(draft[i] && text_w(F_REG,13,draft+i)>c.x-tx-4)i=kr_following(draft,i);
            float w=text(F_REG,13,tx,a.y+9,T.text,draft+i);
            line_v(tx+(int)w+1,a.y+10,16,red());
        }
    }
    if(!v->n){
        int cx=x+a.w/2,cy=l.y+l.h/2;
        fill_circle(cx,cy-22,19,with_alpha(red(),.12f));
        stroke_circle(cx,cy-22,10,1.4f,red());
        icon("check",cx-8,cy-30,16,2.4f,red());
        text_c(F_SEMI,15,cx,cy+6,T.text,upcoming?"All caught up":"No tasks yet");
        text_c(F_REG,12,cx,cy+29,T.muted,upcoming?"Pick a date to add a task.":"Type a task and press Enter.");
    }
    for(int k=0;k<v->per && offset+k<v->n;k++){
        int cy=l.y+k*v->row_h+v->row_h/2;
        if(upcoming){draw_agenda_row(v,agenda[offset+k],cy);continue;}
        int i=v->ids[offset+k];
        task_t* task=&tasks[i];
        if(i==editing || i==focus_task)fill_rrect(x-5,cy-v->row_h/2+2,l.w+10,v->row_h-4,8,with_alpha(red(),.075f));
        if(i==confirming) {
            text(F_MED,13,x,cy-8,T.text,"Delete task?");
            fill_rrect(right-91,cy-13,61,26,7,HEX(0xd22f42));
            text_c(F_SEMI,12,right-60,cy-8,HEX(0xffffff),"Delete");
            icon("x",right-21,cy-9,18,2,T.muted);
        }else{
            if(task->done){
                fill_circle(x+9,cy,8.5f,red());
                icon("check",x+1,cy-8,16,2.7f,T.surface);
            }else stroke_circle(x+9,cy,8,1.4f,T.muted);
            text_fit(F_MED,13,task->label,l.w-54,s,sizeof s);
            float w=text(F_MED,13,x+26,cy-8,task->done?T.muted:T.text,s);
            if(task->done)line_h(x+26,cy,(int)w,T.muted);
            icon("trash",right-18,cy-8,16,1.8f,T.muted);
        }
        line_h(x+25,cy+v->row_h/2-1,l.w-25,T.hairline_soft);
    }
    int pages=v->n>v->per;
    if(pages){
        nav_button(v->prev_page,"chevron-l",offset>0);
        nav_button(v->next_page,"chevron-r",offset+v->per<v->n);
    }
    if(status)text_fit(F_MED,12,status,a.w-(pages?63:0),s,sizeof s);
    else if(pages)snprintf(s,sizeof s,"Page %d of %d",1+offset/v->per,(v->n+v->per-1)/v->per);
    else if(upcoming)strcpy(s,v->n?"Click a task to view its day":"");
    else if(editing>=0)strcpy(s,"Enter to save changes");
    else if(v->n)snprintf(s,sizeof s,"%d of %d completed",v->done,v->n);
    else s[0]=0;
    text(F_MED,12,x,v->prev_page.y+5,status?red():T.muted,s);
}
void planner_draw(rect_t b) {
    load_tasks();
    layout_t v;
    arrange(b,&v);
    fill_rect(b,T.surface);
    calendar_draw(b,&v);
    sidebar_draw(&v);
}
static void choose_date(int date) {
    if(!date || (!upcoming && selected==date))return;
    if(*draft || editing>=0){status="Save or clear draft";return;}
    clear_input();selected=date;offset=upcoming=0;focus_task=-1;
}
static void open_day(int i) {
    choose_date((int)tasks[i].date);
    int row=0;
    for(int j=0;j<i;j++)row+=tasks[j].date==tasks[i].date;
    offset=row/page_size*page_size;
    focus_task=i;
}
int planner_click(rect_t b,int x,int y) {
    load_tasks();
    layout_t v;
    arrange(b,&v);
    int pending=confirming;
    confirming=-1;composing[0]=0;
    if(!readonly)status=NULL;
    if(in_rect(v.back,x,y))choose_date(shift_month(selected,-1));
    else if(in_rect(v.home,x,y))choose_date(today());
    else if(in_rect(v.next,x,y))choose_date(shift_month(selected,1));
    else if(in_rect(v.grid,x,y)){
        for(int k=0;k<v.weeks*7;k++)if(in_rect(cell(&v,k),x,y)){
            choose_date(v.dates[k]);break;
        }
    } else if(in_rect(v.day_tab,x,y))choose_date(selected);
    else if(in_rect(v.upcoming_tab,x,y)){
        if(*draft || editing>=0)status="Save or clear draft";
        else if(!upcoming){upcoming=1;offset=0;focus_task=-1;}
    } else if(readonly)return 1;
    else if(!upcoming && in_rect(v.language,x,y))korean=!korean;
    else if(!upcoming && in_rect(v.save,x,y))add_task(v.per);
    else if(!upcoming && in_rect(v.clear,x,y))clear_input();
    else if(in_rect(v.prev_page,x,y) && offset>0){offset-=v.per;focus_task=-1;}
    else if(in_rect(v.next_page,x,y) && offset+v.per<v.n){offset+=v.per;focus_task=-1;}
    else if(in_rect(v.rows,x,y)){
        int k=(y-v.rows.y)/v.row_h,right=v.rows.x+v.rows.w;
        if(k>=v.per || k+offset>=v.n)return 1;
        if(upcoming){
            int i=agenda[k+offset];
            if(x<v.rows.x+25)change_task(i,0);
            else open_day(i);
            return 1;
        }
        int i=v.ids[k+offset];
        if(i==pending) {
            if(x>=right-91 && x<right-30)change_task(i,1);
        }else if(x>=right-25)confirming=i;
        else if(x<v.rows.x+25)change_task(i,0);
        else if(editing==i)return 1;
        else if(*draft || editing>=0)status="Save or clear draft";
        else {strcpy(draft,tasks[i].label);editing=i;focus_task=-1;}
    }
    return 1;
}
// Reject a malformed or oversized line as a whole, before touching a draft.
static int valid_line(const unsigned char* s,int n) {
    for(int i=0;i<n;){
        unsigned c=s[i++];
        if(c<32 || c==127)return 0;
        if(c<128)continue;
        if(c<0xc2 || c>0xf4)return 0;
        int bytes=c<0xe0?1:c<0xf0?2:3;
        if(i+bytes>n)return 0;
        if((c==0xe0 && s[i]<0xa0) || (c==0xed && s[i]>=0xa0) ||
           (c==0xf0 && s[i]<0x90) || (c==0xf4 && s[i]>=0x90))return 0;
        while(bytes--)if((s[i++]&0xc0)!=0x80)return 0;
    }
    return 1;
}
static void paste_task(void) {
    const char* s=desk_paste();
    if(!s || !*s){status="Clipboard is empty";return;}
    while(*s=='\n' || *s=='\r' || *s==' ' || *s=='\t')s++;
    size_t n=0,start=strlen(draft);
    while(s[n] && s[n]!='\n' && s[n]!='\r')n++;
    int more=s[n]!=0;
    while(n && (s[n-1]==' ' || s[n-1]=='\t'))n--;
    if(!n){status="No text to paste";return;}
    if(n>=sizeof draft-start){status="Line too long to paste";return;}
    char line[TASK_BYTES];
    for(size_t i=0;i<n;i++)line[i]=s[i]=='\t'?' ':s[i];
    if(!valid_line((unsigned char*)line,(int)n)){status="Invalid clipboard text";return;}
    if(upcoming)choose_date(selected);
    memcpy(draft+start,line,n);
    draft[start+n]=composing[0]=0;
    status=more?"Pasted first line":NULL;
}
int planner_key(char c) {
    load_tasks();
    unsigned char key=(unsigned char)c;
    if(key==27){
        if(confirming>=0)confirming=-1;
        else if(*draft || editing>=0)clear_input();
        else if(upcoming)choose_date(selected);
        else {focus_task=-1;clear_input();}
        return 1;
    }
    if(confirming>=0 && (key=='\r' || key=='\n')){confirming=-1;return 1;}
    confirming=-1;
    if(key==PXK_HOME || key==PXK_END || key==PXK_LEFT || key==PXK_RIGHT ||
       key==PXK_UP || key==PXK_DOWN || key==PXK_PAGE_UP || key==PXK_PAGE_DOWN){
        int first=selected-selected%100+1;
        if(key==PXK_HOME)choose_date(today());
        else if(key==PXK_END)choose_date(first-1+month_days(selected/10000,selected/100%100));
        else if(key==PXK_PAGE_UP || key==PXK_PAGE_DOWN)choose_date(shift_month(selected,key==PXK_PAGE_UP?-1:1));
        else {
            int days=key==PXK_LEFT?-1:key==PXK_RIGHT?1:key==PXK_UP?-7:7;
            choose_date(cell_date(first,selected%100+days));
        }
        return 1;
    }
    if(readonly)return 1;
    if(key==PXK_CTRL_C){
        if(*draft){desk_copy(draft,(int)strlen(draft));status="Draft copied";}
        return 1;
    }
    if(key==PXK_CTRL_V){paste_task();return 1;}
    if(upcoming){
        if(key=='\t' || key==PXK_CTRL_SPACE || (key>=32 && key<127))choose_date(selected);
        else return 1;
    }
    if(key=='\t' || key==PXK_CTRL_SPACE){korean=!korean;composing[0]=0;return 1;}
    if(key=='\r' || key=='\n'){add_task(page_size);return 1;}
    if(key==PXK_DELETE && focus_task>=0 && !*draft && editing<0){
        confirming=focus_task;return 1;
    }
    int cursor=(int)strlen(draft);
    int changed=korean_edit(draft,sizeof draft,&cursor,composing,korean,c);
    if(changed){status=changed<0?"Task is too long":NULL;focus_task=-1;}
    return 1;
}
void planner_close(void) {
    // Every confirmed edit is saved immediately. Keep an unfinished draft
    // in memory when the window is closed and reopen it on its original day.
    confirming=-1;composing[0]=0;
    if(!*draft && editing<0)loaded=0;
}
