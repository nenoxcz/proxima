// From repository root:
// cc -O2 -std=c11 -Iuser/desk tools/test-mix.c user/desk/music_mix.c -lm -o test-mix
#include "music_mix.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { RATE = 48000, N = 10*RATE, SHORT = 12001 };
static int16_t a[2*N], b[2*N], ref[2*SHORT], dst[2*SHORT];
static unsigned checks;
#define CHECK(c) do { ++checks; if (!(c)) { \
    printf("line %d failed: %s\n",__LINE__,#c); exit(1); } } while (0)

static unsigned seed = 7;
static unsigned next(void) {
    seed = 1664525u*seed + 1013904223u;
    return seed;
}
static void noise(int16_t* x, unsigned n, int amplitude) {
    for (unsigned i=0; i<n*2; ++i)
        x[i]=(int16_t)(((int)(next()>>16)-32768)*amplitude/32768);
}
static void pulses(int16_t* x, unsigned start, unsigned interval) {
    memset(x,0,sizeof a);
    for (unsigned i=start; i<N; i+=interval)
        for (unsigned k=i; k<i+720 && k<N; ++k) {
            x[2*k]=12000;
            x[2*k+1]=-12000;
        }
}
static mix_plan_t plan(unsigned n, unsigned m) {
    mix_plan_t p = music_mix_plan(a,n,b,m);
    CHECK(p.start<=n && p.frames<=n-p.start);
    CHECK(p.skip<=m && p.frames<=m-p.skip);
    CHECK((p.frames>0)==(n>0 && m>0));
    CHECK(p.frames<=7*RATE);
    return p;
}
static void edges(void) {
    CHECK(!music_mix_plan(NULL,0,NULL,0).frames);
    CHECK(!music_mix_plan(NULL,1,b,12).frames);
    CHECK(!music_mix_plan(a,12,NULL,1).frames);
    CHECK(!plan(0,0).frames);
    CHECK(!plan(220,0).frames);
    CHECK(!plan(0,991).frames);
    mix_plan_t silence=plan(N,N);
    CHECK(!silence.bpm_out && !silence.bpm_in);
    noise(a,N,7600);
    CHECK(!plan(N,N).bpm_in);
    noise(b,N,11000);
    for (unsigned i=1; i<=721; i++) plan(i,722-i);
    for (unsigned i=0; i<200; ++i) {
        unsigned n=next()%N, m=next()%N;
        plan(n,m);
    }
    music_mix_block(NULL,NULL,1,0,0);
    int16_t one[]={1,2,3,4,5,6}, two[]={9,10,11,12};
    music_mix_block(one,two,0,0,0);
    CHECK(one[0]==1 && one[1]==2);
    music_mix_block(one,two,1,0,0);
    CHECK(one[0]==9 && one[1]==10 && one[2]==3);
    music_mix_block(one,two,2,0,1);
    CHECK(one[2]==11 && one[3]==12 && one[4]==5);
    music_mix_block(one,NULL,2,UINT32_MAX,48000);
    CHECK(!one[0] && !one[1] && !one[2] && !one[3] && one[4]==5);
}
static void plans(void) {
    noise(a,N,1600); noise(b,N,1700);
    mix_plan_t quiet=plan(N,N);
    CHECK(!quiet.bpm_out && !quiet.bpm_in);
    CHECK(quiet.frames>=5*RATE);
    noise(a,N,26000); noise(b,N,25000);
    mix_plan_t loud=plan(N,N);
    CHECK(!loud.bpm_out && !loud.bpm_in);
    CHECK(loud.frames>=2*RATE && loud.frames+RATE<quiet.frames);
    noise(a+2*(N-RATE),RATE,5);
    noise(b,2*RATE,5);
    mix_plan_t trimmed=plan(N,N);
    unsigned end=trimmed.start+trimmed.frames;
    CHECK(end>=N-RATE && end<=N-RATE+960);
    CHECK(trimmed.skip<=2*RATE && trimmed.skip>=2*RATE-960);
    CHECK(trimmed.frames>=2*RATE);

    // Separate onset phases at 120 BPM. Neither offset is a bin boundary.
    const unsigned first=1033, second=27811, period=24000;
    pulses(a,first,period);
    pulses(b,second,period);
    mix_plan_t match=plan(N,N);
    CHECK(match.bpm_out==120 && match.bpm_in==120);
    CHECK(match.frames>=2*RATE && match.skip<=second);
    int phase=((int)match.start+(int)second-(int)match.skip-(int)first)%(int)period;
    CHECK(phase>=-240 && phase<=240);
    pulses(b,second,32000);
    mix_plan_t different=plan(N,N);
    CHECK(different.bpm_out==120 && different.bpm_in==90);
    CHECK(different.frames>=2*RATE && different.frames<=3*RATE);
    CHECK(different.frames+RATE<match.frames);
    pulses(b,second,23607);
    mix_plan_t close=plan(N,N);
    CHECK(close.bpm_out==120 && close.bpm_in==122);
    CHECK(close.frames>different.frames);
    unsigned hit=second+((close.frames/2 + close.skip-second+11803)/23607)*23607;
    unsigned err=(close.start + hit - close.skip - first)%period;
    CHECK(err<600 || err>period-600);
    printf("quiet %.3fs, loud %.3fs, 120+120 %.3fs, phase %d frames, 120+90 %.3fs\n",
        (double)quiet.frames/RATE,(double)loud.frames/RATE,
        (double)match.frames/RATE,phase,(double)different.frames/RATE);
}
static void blocks(void) {
    // Independent channels expose the two gain envelopes directly.
    for (unsigned i=0; i<SHORT; ++i) {
        ref[i*2]=16000; ref[i*2+1]=0;
        b[i*2]=0; b[i*2+1]=16000;
    }
    music_mix_block(ref,b,SHORT,0,SHORT);
    CHECK(ref[0]==16000 && !ref[1]);
    CHECK(!ref[SHORT*2-2] && ref[SHORT*2-1]==16000);
    CHECK(abs(ref[SHORT-1]-11314)<=1 && abs(ref[SHORT]-11314)<=1);
    for (unsigned i=1; i<SHORT; ++i) {
        int l=ref[i*2], r=ref[i*2+1];
        CHECK(l<=ref[i*2-2] && r>=ref[i*2-1]);
        CHECK(abs(l*l+r*r-16000*16000)<=24000);
        CHECK(ref[i*2-2]-l<6 && r-ref[i*2-1]<6);
    }

    noise(ref,SHORT,32767); noise(b,SHORT,32767);
    memcpy(dst,ref,sizeof ref);
    music_mix_block(ref,b,SHORT,0,SHORT);
    for (unsigned i=0; i<SHORT;) {
        unsigned len=1+next()%1024;
        if (len>SHORT-i) len=SHORT-i;
        music_mix_block(dst+2*i,b+2*i,len,i,SHORT);
        i+=len;
    }
    CHECK(!memcmp(ref,dst,sizeof dst));
    for (unsigned i=0; i<SHORT; ++i) {
        dst[i*2]=b[i*2]=32767;
        dst[i*2+1]=b[i*2+1]=-16384;
    }
    music_mix_block(dst,b,SHORT,0,SHORT);
    CHECK(dst[0]==32767 && dst[1]==-16384);
    CHECK(dst[SHORT-1]>30000 && dst[SHORT-1]<32767);
    CHECK(abs(dst[SHORT-1]+2*dst[SHORT])<4);
    for (unsigned i=0; i<SHORT*2; ++i) dst[i]=INT16_MIN;
    music_mix_block(dst,NULL,SHORT,0,SHORT);
    CHECK(dst[0]==INT16_MIN && dst[SHORT*2-1]==0);
    for (unsigned i=1; i<SHORT*2; ++i) CHECK(dst[i]>=dst[i-1] && dst[i]<=0);
}
int main(void) {
    edges(); plans(); blocks();
    printf("PASS %u checks\n",checks);
    return 0;
}
