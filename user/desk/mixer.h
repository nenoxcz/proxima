// mixer.h - the desktop's sound output (stage 81, Sound Hop). The music
// player and every program that plays sound (abi/pxwnd.h, WND_F_AUDIO) are
// mixed here into the one AC'97 queue the kernel gives the desktop.
#ifndef PX_MIXER_H
#define PX_MIXER_H
#include <stdint.h>

// the music player's side: the same meaning as DESK_PCM_WRITE/STOP/QUEUED
long mix_music_write(const int16_t* pcm, uint32_t frames);   // frames taken, 0 if full, <0 no device
void mix_music_stop(void);
long mix_music_queued(void);                                 // frames not yet heard, <0 no device

// progwin.c's side: a program's sound ring appeared (va mapped here) or goes
void mix_stream_set(int slot, void* va, uint32_t pid);
void mix_stream_gone(int slot);                              // returns once the mixer let go of it
int mix_streams_playing(void);                               // programs making sound now
#endif
