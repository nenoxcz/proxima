// Calculator. The editable expression and the completed calculation are kept
// separately so a result can be reused or reopened from the tape.
#include "desk.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { CAP=144, HISTORY=24, UNDO=32 };
typedef struct { char expr[CAP],result[36]; int done; } entry_t;
static entry_t edit,tape[HISTORY],prior[UNDO];
static int count,undos,page,show_tape;
static const char* error;
static const char* keys="c~%/789*456-123+0.\b=";
static int digit(char c) { return c>='0' && c<='9'; }
static int op(char c) { return c=='+' || c=='-' || c=='*' || c=='/'; }

// Recursive descent for parentheses, postfix percent, unary signs and the
// usual precedence. Only a standalone percentage after + or - is relative.
typedef struct { const char* p; const char* fail; } parser_t;
static double sum(parser_t* p,unsigned depth);
static double factor(parser_t* p,unsigned depth,int* percent) {
    int minus=0;
    while (*p->p=='-' || *p->p=='+') minus^=*p->p++=='-';
    double x;
    if (*p->p=='(') {
        if(depth>=20) { p->fail="Too many brackets"; return 0; }
        ++p->p; x=sum(p,depth+1);
        if(p->fail) return 0;
        if (*p->p!=')') { p->fail="Close the brackets"; return 0; }
        ++p->p;
    } else {
        char* end;
        x=strtod(p->p,&end);
        if(end==p->p) { p->fail="Enter a number"; return 0; }
        p->p=end;
    }
    *percent=*p->p=='%';
    if (*percent) { x/=100; ++p->p; }
    if(!isfinite(x)) p->fail="Out of range";
    return minus?-x:x;
}
static double product(parser_t* p,unsigned depth,int* percent) {
    double x=factor(p,depth,percent);
    while (!p->fail && (*p->p=='*' || *p->p=='/')) {
        char c=*p->p++;
        double y=factor(p,depth,percent);
        *percent=0;
        if (p->fail) break;
        if (c=='/' && y==0) { p->fail="Cannot divide by zero"; return 0; }
        x=c=='*'?x*y:x/y;
        if(!isfinite(x)) p->fail="Out of range";
    }
    return x;
}
static double sum(parser_t* p,unsigned depth) {
    int percent=0;
    double x=product(p,depth,&percent);
    while (!p->fail && (*p->p=='+' || *p->p=='-')) {
        char c=*p->p++;
        double y=product(p,depth,&percent);
        if(percent) y*=x;
        x=c=='+'?x+y:x-y;
        if(!isfinite(x)) p->fail="Out of range";
    }
    return x;
}

// Keep fourteen meaningful decimal digits and avoid dependence on the
// freestanding C library's choice of %g precision and exponent notation.
static void number(double x,char* dst) {
    if(x==0) { strcpy(dst,"0"); return; }
    if(x<0) { *dst++='-'; x=-x; }
    int exponent=0;
    while(x>=10) { x/=10; ++exponent; }
    while(x<1) { x*=10; --exponent; }
    uint64_t v=(uint64_t)(x*1e13+.5);
    if(v>=100000000000000ULL) { v/=10; ++exponent; }
    char digits[14];
    for(int i=13;i>=0;i--) { digits[i]=(char)('0'+v%10); v/=10; }
    int last=13;
    while(last>0 && digits[last]=='0') --last;
    int sci=exponent>13 || exponent< -6, point=sci?0:exponent;
    if(point<0) {
        *dst++='0'; *dst++='.';
        for(int i=-1;i>point;--i) *dst++='0';
    }
    for(int i=0;i<=last || i<=point;++i) {
        if(point>=0 && i==point+1) *dst++='.';
        *dst++=digits[i];
    }
    if(sci) snprintf(dst,10,"e%d",exponent);
    else *dst=0;
}
static const char* evaluate(const char* input,char* result) {
    parser_t p={input,NULL};
    double x=sum(&p,0);
    if(p.fail) return p.fail;
    if(*p.p) return "Check the expression";
    number(x,result);
    return NULL;
}
static void remember(void) {
    if(undos==UNDO) { memmove(prior,prior+1,(UNDO-1)*sizeof *prior); --undos; }
    prior[undos++]=edit;
}
static int sign_at(const char* s,int i) {
    return i>=0 && s[i]=='-' && (!i || op(s[i-1]) || s[i-1]=='(');
}
static int toggle_sign(char* s,int n) {
    int i=n;
    if(i && s[i-1]=='%') --i;
    if(i && s[i-1]==')') {
        int level=1; --i;
        while(i && level) { --i; level+=(s[i]=='(')-(s[i]==')'); }
    } else {
        while(i && (digit(s[i-1]) || s[i-1]=='.')) --i;
        if(i>1 && s[i-1]=='-' && s[i-2]=='e') --i;
        if(i && s[i-1]=='e') {
            --i;
            while(i && (digit(s[i-1]) || s[i-1]=='.')) --i;
        }
    }
    if(sign_at(s,i-1)) memmove(s+i-1,s+i,(size_t)(n-i+1));
    else if(n<CAP-1) { memmove(s+i+1,s+i,(size_t)(n-i+1)); s[i]='-'; }
    else return 0;
    return 1;
}
static int append(char* s,char c) {
    int n=(int)strlen(s);
    char last=n?s[n-1]:0;
    if(c=='~') return toggle_sign(s,n);
    if(n>=CAP-3) return 0; // implicit multiplication and a leading zero before '.'
    if(c=='(') {
        if(digit(last) || last==')' || last=='%' || last=='.') s[n++]='*';
    } else if(c==')') {
        int level=0;
        for(int i=0;i<n;i++) level+=(s[i]=='(')-(s[i]==')');
        if(level<=0 || op(last) || last=='(') return 0;
    } else if(c=='%') {
        if(!digit(last) && last!=')' && last!='.') return 0;
    } else if(op(c)) {
        if(!n || last=='(') {
            if(c!='-') return 0;
        } else if(op(last)) {
            if(sign_at(s,n-1)) return 0;
            if(c!='-') --n;
        }
    } else {
        if(last==')' || last=='%') s[n++]='*';
        int i=n;
        while(i && (digit(s[i-1]) || s[i-1]=='.')) {
            if(c=='.' && s[i-1]=='.') return 0;
            --i;
        }
        if(c=='.' && i==n) s[n++]='0';
        else if(c!='.' && n-i==1 && s[i]=='0') --n;
    }
    s[n++]=c; s[n]=0;
    return 1;
}
int calc_key(char c) {
    unsigned key=(unsigned char)c;
    if(key==PXK_CTRL_C) {
        const char* value=edit.done?edit.result:edit.expr;
        if(*value) desk_copy(value,(int)strlen(value));
        return 1;
    }
    if(key==PXK_CTRL_V) {
        entry_t e={0};
        int n=0;
        for(const char* p=desk_paste();*p;p++){
            if(*p==' ' || *p=='\t') continue;
            if(n>=CAP-1 || !strchr("0123456789.e()+-*/%x",*p)) {error="Paste a calculation";return 1;}
            e.expr[n++]=*p=='x'?'*':*p;
        }
        if(!n)return 1;
        error=evaluate(e.expr,e.result);
        if(!error){remember();edit=e;show_tape=0;}
        return 1;
    }
    if(key==PXK_CTRL_Z) c='z';
    if(key==PXK_DELETE) c='c';
    if(!c) return 0;
    if(c=='\n' || c=='\r') c='=';
    if(c=='x' || c=='X') c='*';
    if(c==',' ) c='.';
    if(c==127) c='\b';
    if(c==27 || c=='C') c='c';
    if(c=='z' || c=='Z' || c==26) {
        if(undos) edit=prior[--undos];
        error=NULL; show_tape=0; return 1;
    }
    if(!strchr(keys,c) && c!='(' && c!=')') return 0;
    show_tape=0;
    if(c=='=') {
        if(!*edit.expr || edit.done) return 1;
        error=evaluate(edit.expr,edit.result);
        if(error) return 1;
        remember(); edit.done=1;
        if(count<HISTORY) ++count;
        memmove(tape+1,tape,(count-1)*sizeof *tape);
        tape[0]=edit; page=0;
        return 1;
    }
    entry_t next=edit;
    if(c=='c') next=(entry_t){0};
    else if(c=='\b') {
        int n=(int)strlen(next.expr);
        if(n) next.expr[n-1]=0;
    } else {
        if(edit.done) {
            if(op(c) || c=='%' || c=='~') strcpy(next.expr,edit.result);
            else next.expr[0]=0;
        } else if(error && (digit(c) || c=='.' || c=='(')) next.expr[0]=0;
        if(!append(next.expr,c)) return 1;
    }
    next.done=0;
    error=NULL;
    if(strcmp(edit.expr,next.expr) || edit.done) { remember(); edit=next; }
    return 1;
}

// The tape occupies a right column at normal width, or opens as a separate
// page on compact windows. Buttons and hit testing share the same geometry.
static int side(rect_t b) { return b.w<480?0:b.w<750?b.w*36/100:b.w*40/100; }
static int pad(rect_t b) { return b.h>=408?14:10; }
static rect_t keybox(rect_t b,int i) {
    int top=b.h>=408?119:93, p=pad(b), gap=p-5;
    int w=b.w-side(b)-2*p+gap, h=b.h-top-p+gap;
    int x=i%4, y=i/4;
    return R(b.x+p+w*x/4,b.y+top+h*y/5,w*(x+1)/4-w*x/4-gap,h*(y+1)/5-h*y/5-gap);
}
static rect_t chip(rect_t b,int i) {
    int x=b.x+pad(b);
    return R(x+(i==3?127:i==2?65:i*32),b.y+8,i==3?76:i==2?58:28,24);
}
static rect_t history(rect_t b) {
    int w=side(b);
    return w?R(b.x+b.w-w,b.y,w,b.h):b;
}
static int rows(rect_t h) { return (h.h-84)/57; }
static void pretty(const char* s,char* d) {
    for(;*s;++s) {
        const char* t=*s=='*'?"×":*s=='/'?"÷":*s=='-'?"−":NULL;
        if(t) { while(*t) *d++=*t++; } else *d++=*s;
    }
    *d=0;
}
static void tape_draw(rect_t h,int compact,col_t orange) {
    fill_rect(h,P.theme?HEX(0xf8f8fa):HEX(0x222225));
    line_v(h.x,h.y,h.h,T.hairline);
    int left=h.x+16, right=h.x+h.w-16;
    if(compact) icon("chevron-l",left-4,h.y+14,20,2,orange);
    text(F_SEMI,16,left+compact*22,h.y+14,T.text,"History");
    if(count) text_r(F_MED,13,right,h.y+17,orange,"Clear");
    line_h(left,h.y+44,h.w-32,T.hairline);
    if(!count) {
        int cx=h.x+h.w/2, cy=h.y+h.h/2;
        fill_circle(cx,cy-24,23,with_alpha(orange,.12f));
        icon("clock",cx-13,cy-37,26,1.8f,orange);
        text_c(F_MED,14,cx,cy+13,T.muted,"No calculations yet");
        return;
    }
    int nr=rows(h);
    if(page>=count) page=0;
    for(int r=0;r<nr && r+page<count;r++) {
        entry_t* e=&tape[page+r];
        int top=h.y+45+r*57;
        char p[CAP*3],cut[CAP*3];
        pretty(e->expr,p); text_fit(F_REG,12,p,h.w-32,cut,sizeof cut);
        text_r(F_REG,12,right,top+8,T.muted,cut);
        pretty(e->result,p);
        float sz=19;
        while(sz>11 && text_w(F_SEMI,sz,p)>h.w-32) --sz;
        text_r(F_SEMI,sz,right,top+26,T.text,p);
        line_h(left,top+56,h.w-32,T.hairline_soft);
    }
    if(page || count>nr) {
        int y=h.y+h.h-29;
        text(F_MED,12,left,y,page?orange:T.faint,"Newer");
        text_r(F_MED,12,right,y,page+nr<count?orange:T.faint,"Older");
    }
}
void calc_draw(rect_t b) {
    int wide=side(b), w=b.w-wide, tall=b.h>=408;
    col_t orange=P.theme?HEX(0xb75b00):HEX(0xffa33d);
    fill_rect(b,P.theme?HEX(0xe9eaee):HEX(0x18181b));
    if(wide || show_tape) {
        tape_draw(history(b),!wide,orange);
        if(!wide) return;
    }
    const char* tools[]={"(",")","Undo","History"};
    for(int i=0;i<(wide?3:4);++i) {
        rect_t r=chip(b,i);
        fill_rrect(r.x,r.y,r.w,r.h,12,P.theme?HEX(0xffffff):HEX(0x313135));
        text_c(F_MED,i<2?15:12,r.x+r.w*.5f,r.y+(i<2?3:5),i==2&&!undos?T.faint:T.text,tools[i]);
    }
    char pretty_expr[CAP*3], result[36]="0", display[CAP*3];
    int valid=*edit.expr && !evaluate(edit.expr,result);
    pretty(edit.expr,pretty_expr);
    int right=b.x+w-pad(b)-3;
    clip_push(R(b.x+pad(b),b.y+33,w-2*pad(b),tall?85:59));
    if(error || edit.done || (valid && strcmp(result,edit.expr)))
        text_r(F_MED,14,right,b.y+36,T.muted,pretty_expr);
    if(error) strcpy(display,error);
    else pretty(edit.done?edit.result:valid?result:*edit.expr?edit.expr:"0",display);
    float sz=error?21:tall?46:31;
    while(sz>17 && text_w(F_REG,sz,display)>w-2*pad(b)-7) sz-=2;
    text_r(F_REG,sz,right,b.y+(tall?81:71)-sz*.58f,error?orange:T.text,display);
    clip_pop();
    const char* labels[]={"AC","±","%","÷","7","8","9","×","4","5","6","−","1","2","3","+","0",".","","="};
    for(int i=0;i<20;i++) {
        rect_t r=keybox(b,i);
        int opkey=i%4==3, fn=i<3;
        col_t bg=opkey?(P.theme?HEX(0xf28a14):HEX(0xff9f22)):
            fn?(P.theme?HEX(0xcfd0d6):HEX(0x626267)):(P.theme?HEX(0xffffff):HEX(0x39393e));
        col_t fg=opkey?HEX(0x201506):T.text;
        int rad=r.h/2;
        if(rad>r.w/2) rad=r.w/2;
        fill_rrect(r.x,r.y+1,r.w,r.h,rad,RGBA(0,0,0,34));
        fill_rrect(r.x,r.y,r.w,r.h,rad,bg);
        hairline_rrect(r.x,r.y,r.w,r.h,rad,RGBA(255,255,255,19));
        float cx=r.x+r.w*.5f,cy=r.y+r.h*.5f;
        if(i==18) {
            stroke_rrect(cx-10,cy-7,21,14,4,1.5f,fg);
            icon("x",cx-6,cy-6.5f,13,2.5f,fg);
        } else {
            float size=(i==0?18:opkey?28:23)*(r.h<47?.86f:1);
            text_c(F_MED,size,cx,cy-.59f*size,fg,labels[i]);
        }
    }
}
int calc_click(rect_t b,int x,int y) {
    int wide=side(b);
    rect_t h=history(b);
    if((wide || show_tape) && in_rect(h,x,y)) {
        int row=y-h.y, nr=rows(h);
        if(row<44) {
            if(x>=h.x+h.w-65) page=count=0;
            else if(!wide) show_tape=0;
        } else if(row>=h.h-37) {
            if(x>h.x+h.w/2) { if(page+nr<count) page+=nr; }
            else page=page>nr?page-nr:0;
        } else if(row>=45 && (row-45)/57<nr) {
            int k=page+(row-45)/57;
            if(k<count) { remember(); edit=tape[k]; error=NULL; show_tape=0; }
        }
        return 1;
    }
    for(int i=0;i<(wide?3:4);i++) {
        if(!in_rect(chip(b,i),x,y)) continue;
        if(i==3) { show_tape=1; return 1; }
        return calc_key("()z"[i]);
    }
    for(int i=0;i<20;i++) if(in_rect(keybox(b,i),x,y)) return calc_key(keys[i]);
    return 0;
}
