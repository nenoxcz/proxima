#ifndef PROXIMA_KOREAN_H
#define PROXIMA_KOREAN_H
#include <string.h>

// Two-set Korean input. Keep at most one unfinished syllable. A following
// vowel may carry the last consonant into the start of the next syllable.
static inline int kr_syllable(const char* keys) {
    static const char* vowel[]={"k","o","i","O","j","p","u","P","h","hk","ho","hl","y","n","nj","np","nl","b","m","ml","l"};
    static const char* tail[]={"","r","R","rt","s","sw","sg","e","f","fr","fa","fq","ft","fx","fv","fg","a","q","qt","t","T","d","w","c","z","x","v","g"};
    static const char initials[]="rRseEfaqQtTdwWczxvg";
    static const int jamo[]={0,1,3,6,7,8,16,17,18,20,21,22,23,24,25,26,27,28,29};
    if(!*keys) return 0;
    const char* first=strchr(initials,*keys);
    if(first && !keys[1]) return 0x3131+jamo[first-initials];
    for(int v=0;v<21;v++) {
        if(!first) { if(!strcmp(keys,vowel[v])) return 0x314f+v; continue; }
        size_t n=strlen(vowel[v]);
        if(strncmp(keys+1,vowel[v],n)) continue;
        for(int t=0;t<28;t++) if(!strcmp(keys+1+n,tail[t]))
            return 0xac00+((first-initials)*21+v)*28+t;
    }
    return 0;
}
static inline int kr_encode(char* p,int cp) {
    p[0]=0xe0|(cp>>12); p[1]=0x80|((cp>>6)&63); p[2]=0x80|(cp&63);
    return 3;
}
static inline int kr_previous(const char* s,int at) {
    if(at>0) at--;
    while(at>0 && (s[at]&0xc0)==0x80) at--;
    return at;
}
static inline int kr_following(const char* s,int at) {
    if(s[at]) at++;
    while((s[at]&0xc0)==0x80) at++;
    return at;
}
// cursor is a UTF-8 byte position. Clear composing[0] when moving focus or cursor.
// Returns 1 for a change, 0 for ignored input, -1 if the edit would not fit.
static inline int korean_edit(char* s,int cap,int* cursor,char composing[8],int korean,char c) {
    int len=strlen(s),at=*cursor,begin=at,n=0;
    if(at<0 || at>len) return 0;
    char out[8],next[8]="";
    int k=strlen(composing);
    if(c=='\b') {
        if(!at) return 0;
        begin=kr_previous(s,at);
        if(k>1) { strcpy(next,composing); next[k-1]=0; n=kr_encode(out,kr_syllable(next)); }
    } else if(korean && ((c>='A'&&c<='Z')||(c>='a'&&c<='z'))) {
        if(c<='Z' && !strchr("REQTWOP",c)) c+='a'-'A';
        strcpy(next,composing); next[k]=c; next[k+1]=0;
        int cp=kr_syllable(next);
        if(cp) {
            if(k) begin=kr_previous(s,at);
            n=kr_encode(out,cp);
        } else {
            char pair[3]={k?composing[k-1]:0,c,0};
            if(k>=3 && kr_syllable(pair)>=0xac00 && kr_syllable(composing)>=0xac00) {
                next[k-1]=0; begin=kr_previous(s,at);
                n=kr_encode(out,kr_syllable(next)); strcpy(next,pair);
            } else { next[0]=c; next[1]=0; }
            n+=kr_encode(out+n,kr_syllable(next));
        }
    } else if((c>=32 && c<127) || c=='\n') out[n++]=c;
    else return 0;
    if(len-(at-begin)+n>=cap) return -1;
    memmove(s+begin+n,s+at,len-at+1); memcpy(s+begin,out,n); strcpy(composing,next);
    *cursor=begin+n;
    return 1;
}
#endif
