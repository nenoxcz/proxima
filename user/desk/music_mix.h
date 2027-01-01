#ifndef PX_MUSIC_MIX_H
#define PX_MUSIC_MIX_H

#include <stdint.h>

// All offsets and lengths are stereo frames, signed 16-bit PCM at 48 kHz.
// Play tail[0..start), blend tail[start..start+frames) with head[skip..],
// then continue from head[skip+frames]. A BPM of zero means uncertain.
typedef struct { unsigned start, skip, frames; int bpm_out, bpm_in; } mix_plan_t;

// Analyze up to the final / first ten seconds of two decoded tracks.
// Neither buffer is retained. Empty input returns a zero-length plan.
mix_plan_t music_mix_plan(const int16_t* tail, unsigned n,
                          const int16_t* head, unsigned m);

// Blend the current stereo blocks in place. offset is the number of frames
// already blended in this transition. NULL incoming audio fades to silence.
// At or past the end of the fade, copy incoming audio at unity.
void music_mix_block(int16_t* out, const int16_t* in, unsigned frames,
                     unsigned offset, unsigned length);

#endif
