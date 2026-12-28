#ifndef PXCRT_WCHAR_H
#define PXCRT_WCHAR_H
#include <stddef.h>
typedef unsigned short wint_t;
typedef struct { unsigned count; unsigned value; } mbstate_t;
#define WEOF 0xffff
int wctomb(char*, wchar_t);
size_t wcslen(const wchar_t*);
size_t mbrtowc(wchar_t* __restrict, const char* __restrict, size_t, mbstate_t* __restrict);
int mbsinit(const mbstate_t*);
#endif
