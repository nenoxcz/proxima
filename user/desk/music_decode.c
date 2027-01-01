// One decoder instance per open file. Only the active PCM window, short
// filter history, and a sparse MP3 index are retained as playback advances.
#include "music_decode.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define DRMP3_API static
#define DRWAV_API static
#define DRMP3_PRIVATE static
#define DRWAV_PRIVATE static
#define DR_MP3_IMPLEMENTATION
#define DR_WAV_IMPLEMENTATION
#define DR_WAV_NO_WCHAR
#define DRMP3_ASSERT(e) ((void)0)
#define DRWAV_ASSERT(e) ((void)0)
#ifdef __GNUC__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include "../../third_party/dr_libs/dr_mp3.h"
#include "../../third_party/dr_libs/dr_wav.h"
#ifdef __GNUC__
#pragma GCC diagnostic pop
#endif

enum { MIX_RATE=48000, WINDOW=2048, TAPS=24, LEFT=TAPS/2-1,
       RIGHT=TAPS/2, PHASES=256, INDEX_SIZE=512 };

struct music_decoder {
    union { drmp3 mp3; drwav wav; } codec;
    int wav, failed;
    unsigned rate, channels;
    uint64_t input_frames, length, position;
    uint64_t base;
    unsigned count;
    int16_t samples[WINDOW * 2];
    float filter[PHASES+1][TAPS];
    drmp3_seek_point index[INDEX_SIZE];
};

unsigned music_rate(const music_decoder_t* m) { return m ? m->rate : 0; }
unsigned music_channels(const music_decoder_t* m) { return m ? m->channels : 0; }
uint64_t music_length(const music_decoder_t* m) { return m ? m->length : 0; }
uint64_t music_position(const music_decoder_t* m) { return m ? m->position : 0; }

void music_close(music_decoder_t* m) {
    if (!m) return;
    if (m->wav) drwav_uninit(&m->codec.wav);
    else drmp3_uninit(&m->codec.mp3);
    free(m);
}

// Hann-windowed sinc. Limit bandwidth on high-rate WAVs before discarding
// samples, and normalize each fractional phase for unity gain at DC.
static void make_filter(music_decoder_t* m) {
    const float pi=3.141592653589793f;
    float cutoff=m->rate>MIX_RATE ? (float)MIX_RATE/m->rate : 1.0f;
    for (int p=0; p<=PHASES; p++) {
        float norm=0;
        for (int i=0; i<TAPS; i++) {
            float x=(i-LEFT-(float)p/PHASES)*pi;
            float sinc=x==0 ? cutoff : sinf(cutoff*x)/x;
            m->filter[p][i]=sinc*(.5f+.5f*cosf(x/RIGHT));
            norm+=m->filter[p][i];
        }
        for (int i=0; i<TAPS; i++) m->filter[p][i]/=norm;
    }
}

static music_decoder_t* open_input(const char* path, const void* data, size_t size) {
    music_decoder_t* m=calloc(1,sizeof(*m));
    if (!m) return NULL;
    drwav* w=&m->codec.wav;
    m->wav=path ? drwav_init_file(w,path,NULL) : drwav_init_memory(w,data,size,NULL);
    if (m->wav) {
        m->rate=w->sampleRate;
        m->channels=w->channels;
        m->input_frames=w->totalPCMFrameCount;
        unsigned bits=w->bitsPerSample;
        if (w->translatedFormatTag==DR_WAVE_FORMAT_PCM) {
            if (bits!=8 && bits!=16 && bits!=24 && bits!=32) goto fail;
        } else if (w->translatedFormatTag==DR_WAVE_FORMAT_IEEE_FLOAT) {
            if (bits!=32 && bits!=64) goto fail;
        } else goto fail;
        if (w->fmt.blockAlign!=m->channels*(bits/8)) goto fail;
    } else {
        drmp3* mp=&m->codec.mp3;
        if (!(path ? drmp3_init_file(mp,path,NULL) : drmp3_init_memory(mp,data,size,NULL))) {
            free(m);
            return NULL;
        }
        m->rate=mp->sampleRate;
        m->channels=mp->channels;
        m->input_frames=drmp3_get_pcm_frame_count(mp);
        // Index compressed frame headers, never an entire decoded track.
        if (m->input_frames>(uint64_t)m->rate*5) {
            drmp3_uint32 entries=INDEX_SIZE;
            if (drmp3_calculate_seek_points(mp,&entries,m->index))
                drmp3_bind_seek_table(mp,entries,m->index);
            if (!drmp3_seek_to_pcm_frame(mp,0)) goto fail;
        }
    }
    if (!m->channels || m->channels>2 || m->rate<8000 || m->rate>192000 ||
        !m->input_frames || m->input_frames>UINT64_MAX/192000-1) goto fail;
    m->length=(m->input_frames*MIX_RATE+m->rate-1)/m->rate;
    if (m->rate!=MIX_RATE) make_filter(m);
    return m;
fail:
    music_close(m);
    return NULL;
}

music_decoder_t* music_open(const char* path) {
    return path && *path ? open_input(path,NULL,0) : NULL;
}

music_decoder_t* music_open_memory(const void* data, size_t size) {
    return data && size>=12 ? open_input(NULL,data,size) : NULL;
}

int music_seek(music_decoder_t* m, uint64_t frame) {
    if (!m || frame>m->length) return 0;
    uint64_t start=frame*m->rate/MIX_RATE;
    if (m->rate!=MIX_RATE) start=start>LEFT ? start-LEFT : 0;
    if (frame<m->length && !(m->wav ? drwav_seek_to_pcm_frame(&m->codec.wav,start)
                                     : drmp3_seek_to_pcm_frame(&m->codec.mp3,start))) {
        m->failed=1;
        return 0;
    }
    m->position=frame;
    m->base=start;
    m->count=m->failed=0;
    return 1;
}

// Move the retained tail to the front and fill a block from the codec.
static int refill(music_decoder_t* m, uint64_t need) {
    unsigned keep=m->count>TAPS ? TAPS : m->count;
    unsigned skip=m->count-keep;
    unsigned ch=m->channels;
    memmove(m->samples,m->samples+skip*ch,keep*ch*sizeof(int16_t));
    m->base+=skip;
    uint64_t n=m->input_frames-m->base-keep;
    if (n>WINDOW-keep) n=WINDOW-keep;
    int16_t* dst=m->samples+keep*ch;
    unsigned got=m->wav ? drwav_read_pcm_frames_s16(&m->codec.wav,n,dst)
                        : drmp3_read_pcm_frames_s16(&m->codec.mp3,n,dst);
    m->count=keep+got;
    return m->base+m->count>need;
}

static int16_t quantize(float s) {
    if (s>=32767) return 32767;
    if (s<=-32768) return -32768;
    return (int16_t)(s+(s>=0 ? .5f : -.5f));
}

int music_read(music_decoder_t* m, int16_t* stereo, int frames) {
    if (!m || !stereo || frames<0 || m->failed) return -1;
    int done=0;
    unsigned ch=m->channels;
    // Derive every phase from the absolute output position. Seeking and
    // changing device buffer sizes must give the same samples as playback.
    while (done<frames && m->position<m->length) {
        uint64_t clock=m->position*m->rate;
        uint64_t src=clock/MIX_RATE;
        uint64_t need=src+(m->rate==MIX_RATE ? 0 : RIGHT);
        if (need>=m->input_frames) need=m->input_frames-1;
        if (need>=m->base+m->count && !refill(m,need)) {
            m->failed=1;
            return done ? done : -1;
        }
        int at=(int)(src-m->base);
        if (m->rate==MIX_RATE) {
            int n=(int)m->count-at;
            if (n>frames-done) n=frames-done;
            const int16_t* s=m->samples+at*ch;
            if (ch==2) memcpy(stereo,s,n*2*sizeof(*s));
            else for (int i=0; i<n; i++) stereo[2*i]=stereo[2*i+1]=s[i];
            stereo+=2*n;
            done+=n;
            m->position+=n;
            continue;
        }
        unsigned phase=((clock%MIX_RATE)*PHASES+MIX_RATE/2)/MIX_RATE;
        const float* coeff=m->filter[phase];
        float l=0,r=0;
        for (int i=0; i<TAPS; i++) {
            int k=at+i-LEFT;
            if (k<0) k=0;
            if (k>=(int)m->count) k=m->count-1;
            l+=m->samples[k*ch]*coeff[i];
            r+=m->samples[k*ch+ch-1]*coeff[i];
        }
        *stereo++=quantize(l);
        *stereo++=quantize(r);
        done++;
        m->position++;
    }
    return done;
}
