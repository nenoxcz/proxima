// Proxima (stage 67): mingw-w64's stdio.h, plus UCRT functions it lacks
#pragma once
#include_next <stdio.h>
#ifdef __cplusplus
extern "C" {
#endif
__declspec(dllimport) errno_t __cdecl _get_stream_buffer_pointers(FILE* _Stream, char*** _Base, char*** _Ptr, int** _Count);
#ifdef __cplusplus
}
#endif
