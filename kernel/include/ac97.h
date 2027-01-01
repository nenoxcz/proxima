#ifndef PROXIMA_AC97_H
#define PROXIMA_AC97_H

#include <stdint.h>

void ac97_init(void);
void ac97_claim(int pid);
void ac97_release(int pid);
long ac97_pcm(int pid, unsigned op, const void* samples, uint32_t frames);

#endif
