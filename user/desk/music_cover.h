#ifndef PX_MUSIC_COVER_H
#define PX_MUSIC_COVER_H

#include <stddef.h>

// Extract an inline ID3v2.3/2.4 APIC. On success the result borrows the
// source bytes until the caller releases them. Decoding can still fail.
int music_cover(const void* file_bytes, size_t size, const void** image, size_t* length);

#endif
