#ifndef PX_MUSIC_DECODE_H
#define PX_MUSIC_DECODE_H

#include <stdint.h>
#include <stddef.h>

typedef struct music_decoder music_decoder_t;
music_decoder_t* music_open(const char* path);
// Keep data valid and unchanged until music_close(). No ownership transfer.
music_decoder_t* music_open_memory(const void* data, size_t size);
void music_close(music_decoder_t* m);

// Source format, before mixing and sample-rate conversion.
unsigned music_rate(const music_decoder_t* m);
unsigned music_channels(const music_decoder_t* m);

// All frame counts below use stereo, signed 16-bit, 48000 Hz output.
uint64_t music_length(const music_decoder_t* m);
uint64_t music_position(const music_decoder_t* m);
int music_seek(music_decoder_t* m, uint64_t frame); // 1 on success
// Returns frames written, 0 at end, or -1 on decode error.
int music_read(music_decoder_t* m, int16_t* stereo, int frames);

#endif
