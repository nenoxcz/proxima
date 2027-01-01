// Bounded analysis of decoded audio. No FFT, allocations or persistent state.
#include "music_mix.h"
#include <math.h>
#include <stddef.h>

enum {
    RATE = 48000, HOP = 240, WINDOW = 10 * RATE, BINS = WINDOW / HOP,
    MIN_LAG = 64, MAX_LAG = 200, // 5 ms bins, roughly 60 to 187 BPM
    REFRACTORY = 16, MAX_HITS = BINS / REFRACTORY + 1
};
typedef struct { unsigned at; float strength; } hit_t;
typedef struct {
    unsigned begin, end, count, period;
    float level;
    hit_t hits[MAX_HITS];
} analysis_t;

static unsigned lesser(unsigned a, unsigned b) { return a < b ? a : b; }

// Measure repeating attack intervals instead of trusting a single loud peak.
// Soft votes spread small timing deviations across neighboring tempo bins.
// Fit the winning interval again in frames, without rounding to a 5 ms grid.
static unsigned tempo(const analysis_t* a) {
    if (a->count < 5) return 0;
    float votes[MAX_LAG+1] = {0}, total = 0;
    for (unsigned i = 0; i < a->count; ++i) {
        total += a->hits[i].strength;
        for (unsigned j = i+1; j < a->count; ++j) {
            unsigned d = a->hits[j].at - a->hits[i].at;
            if (d > (MAX_LAG+5)*HOP) break;
            if (d < (MIN_LAG-5)*HOP) continue;
            float w = fminf(a->hits[i].strength, a->hits[j].strength);
            int center = (int)((d+HOP/2)/HOP);
            for (int k = center-4; k <= center+4; ++k) {
                if (k < MIN_LAG || k > MAX_LAG) continue;
                float distance = fabsf((float)d-k*HOP)/(5*HOP);
                votes[k] += w * (1-distance);
            }
        }
    }
    unsigned best = MIN_LAG;
    for (unsigned k = MIN_LAG+1; k <= MAX_LAG; ++k)
        if (votes[k] > votes[best]) best = k;
    if (votes[best] < .46f*total) return 0;
    unsigned pairs = 0;
    float sum = 0, weights = 0;
    for (unsigned i = 0; i < a->count; ++i) {
        for (unsigned j = i+1; j < a->count; ++j) {
            unsigned d = a->hits[j].at - a->hits[i].at;
            if (d > (best+5)*HOP) break;
            if (d < (best-5)*HOP) continue;
            float weight = fminf(a->hits[i].strength, a->hits[j].strength);
            sum += weight*d;
            weights += weight;
            ++pairs;
        }
    }
    return pairs >= 4 && weights > 0 ? (unsigned)(sum/weights + .5f) : 0;
}

static analysis_t analyze(const int16_t* x, unsigned n, int outgoing) {
    analysis_t a = {0};
    float rms[BINS], peak = 0;
    unsigned bins = (n+HOP-1)/HOP;
    for (unsigned i = 0; i < bins; ++i) {
        unsigned from = i*HOP, to = lesser(from+HOP,n);
        uint64_t sum = 0;
        // Separate channels so an anti-phase stereo signal is never silent.
        for (unsigned j = from*2; j < to*2; ++j) {
            int sample = x[j];
            sum += (unsigned)(sample*sample);
        }
        rms[i] = sqrtf((float)sum/(2*(to-from)));
        if (rms[i] > peak) peak = rms[i];
    }
    float gate = fmaxf(12, peak*.0015f);
    if (peak < gate) return a;
    unsigned first = 0, stop = bins;
    while (first < bins && rms[first] < gate) ++first;
    while (stop > first && rms[stop-1] < gate) --stop;
    // Keep a 10 ms margin around attacks and decays. Never trim an internal rest.
    a.begin = first > 2 ? (first-2)*HOP : 0;
    a.end = lesser(n,(stop+2)*HOP);
    unsigned width = lesser(stop-first, 2*RATE/HOP);
    unsigned edge = outgoing ? stop-width : first;
    for (unsigned i = edge; i < edge+width; ++i) a.level += rms[i]*rms[i];
    a.level = sqrtf(a.level/width);

    float floor = 0;
    for (unsigned i = 0; i < bins; ++i) {
        float value = rms[i];
        float rise = value - fmaxf(1.24f*floor, i ? .97f*rms[i-1] : 0);
        floor += .14f*(value-floor);
        if (rise < .11f*peak || rise < gate) continue;
        // Explicit spacing suppresses multiple detections from one attack.
        if (a.count && i*HOP < a.hits[a.count-1].at + REFRACTORY*HOP) continue;
        unsigned at = i*HOP, limit = lesser(at+HOP,n);
        float crossing = value*.5f;
        while (at+1 < limit && fabsf((float)x[2*at]) < crossing &&
               fabsf((float)x[2*at+1]) < crossing) ++at;
        if (a.count < MAX_HITS)
            a.hits[a.count++] = (hit_t){at, sqrtf(rise/peak)};
    }
    a.period = tempo(&a);
    return a;
}

// Shift the outgoing transition until two actual attacks coincide near the
// equal-gain point. Keep the first incoming attack and the last outgoing one.
// No rate change or pitch shift is applied to either recording.
static unsigned align_attacks(const analysis_t* a, const analysis_t* b,
                              unsigned target, unsigned cap) {
    unsigned best = target;
    float cost = 1e9f;
    for (unsigned i = 0; i < a->count; ++i) {
        if (a->hits[i].at >= a->end) break;
        unsigned left = a->end - a->hits[i].at;
        for (unsigned j = 0; j < b->count; ++j) {
            if (b->hits[j].at < b->begin) continue;
            unsigned right = b->hits[j].at - b->begin;
            unsigned length = left + right;
            if (length > cap) break;
            if (length < 2*RATE) continue;
            float shift = fabsf((float)length-target);
            float center = fabsf((float)left-right);
            if (shift > 1.1f*a->period || center > 2.5f*a->period) continue;
            float strength = a->hits[i].strength + b->hits[j].strength;
            float score = shift + .58f*center - .3f*a->period*strength;
            if (score < cost) { cost = score; best = length; }
        }
    }
    return best;
}

static int bpm(unsigned period) { return period ? (60*RATE+period/2)/period : 0; }

mix_plan_t music_mix_plan(const int16_t* tail, unsigned n,
                          const int16_t* head, unsigned m) {
    if (!tail || !head || !n || !m) return (mix_plan_t){0};
    unsigned base = n > WINDOW ? n-WINDOW : 0;
    n -= base;
    m = lesser(m,WINDOW);
    analysis_t a = analyze(tail+(size_t)base*2,n,1);
    analysis_t b = analyze(head,m,0);
    if (!a.end || !b.end) {
        // A wholly silent window has no useful beat or trim endpoint.
        unsigned fade = lesser(lesser(a.end ? a.end : n, m-b.begin),RATE/4);
        return (mix_plan_t){base + (a.end ? a.end-fade : 0),
                            b.end ? b.begin : m-fade, fade, 0, 0};
    }
    unsigned available = lesser(a.end-a.begin,b.end-b.begin);
    unsigned cap = lesser(7*RATE, available - available/4);
    // Longer blends for low-level passages, shorter for dense or rhythmically
    // incompatible material. Use local RMS near the join, not file metadata.
    float density = fminf(1, (a.level+b.level)/22000.0f);
    unsigned length = lesser(cap,(unsigned)((6.4f-3.6f*density)*RATE));
    if (a.period && b.period) {
        unsigned short_beat = lesser(a.period,b.period);
        unsigned delta = a.period + b.period - 2*short_beat;
        if (delta*100 <= 6*short_beat) {
            unsigned beats = (length+short_beat/2)/short_beat;
            unsigned target = lesser(cap, beats*short_beat);
            if (target >= 2*RATE) length = align_attacks(&a,&b,target,cap);
        } else {
            length = lesser(length,(unsigned)((2.6f-.6f*density)*RATE));
        }
    }
    return (mix_plan_t){base+a.end-length,b.begin,length,bpm(a.period),bpm(b.period)};
}

static int16_t quantize(float v) {
    if (v >= 32767) return 32767;
    if (v <= -32768) return -32768;
    return (int16_t)(v + (v < 0 ? -.5f : .5f));
}

void music_mix_block(int16_t* out, const int16_t* in, unsigned frames,
                     unsigned offset, unsigned length) {
    if (!out || !frames) return;
    float step = length > 1 ? 1.0f/(length-1) : 0;
    for (unsigned i = 0; i < frames; ++i, out += 2) {
        float l = in ? in[0] : 0, r = in ? in[1] : 0;
        if (in) in += 2;
        if (length <= 1 || offset >= length-1) {
            out[0] = (int16_t)l; out[1] = (int16_t)r;
            continue;
        }
        if (offset++ == 0) continue;
        // Normalize two smoothstep gains to unit power. Derivatives vanish
        // at the boundaries, and an arbitrary block split has no phase state.
        float t = (offset-1)*step;
        float b = t*t*(3-2*t), a = 1-b;
        float norm = 1/sqrtf(a*a+b*b);
        a *= norm; b *= norm;
        l = a*out[0] + b*l;
        r = a*out[1] + b*r;
        // Linked stereo soft knee. Attenuate only near full scale during
        // overlap. A shared gain keeps the stereo image stable on transients.
        float room = in ? 8192*a*b : 0;
        float peak = fmaxf(fabsf(l),fabsf(r));
        float knee = 32767-room;
        if (room > 0 && peak > knee) {
            float over = peak-knee;
            float gain = (knee + room*over/(room+over))/peak;
            l *= gain; r *= gain;
        }
        out[0] = quantize(l); out[1] = quantize(r);
    }
}
