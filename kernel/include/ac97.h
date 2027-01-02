#ifndef PROXIMA_AC97_H
#define PROXIMA_AC97_H

#include <stdint.h>

void ac97_init(void);
void ac97_claim(int pid);
void ac97_release(int pid);
long ac97_pcm(int pid, unsigned op, const void* samples, uint32_t frames);
// The desktop's sound: AC'97 where the machine has it, else Intel HDA (hda.c)
void snd_claim(int pid);
void snd_release(int pid);
long snd_pcm(int pid, unsigned op, const void* samples, uint32_t frames);

#endif
