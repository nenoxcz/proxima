// Proxima (stage 67): mingw-w64's corecrt.h, plus what the UCRT's has that the
// Microsoft STL expects from it (_Mbstatet)
#pragma once
#include_next <corecrt.h>
#ifndef _PX_MBSTATET
#define _PX_MBSTATET
#ifdef __cplusplus
extern "C" {
#endif
typedef struct _Mbstatet {
    unsigned long _Wchar;
    unsigned short _Byte, _State;
} _Mbstatet;
typedef _Mbstatet mbstate_t;
#ifdef __cplusplus
}
#endif
#endif
// UCRT locale internals the Microsoft STL calls
#ifdef __cplusplus
extern "C" {
#endif
__declspec(dllimport) wchar_t** __cdecl ___lc_locale_name_func(void);
__declspec(dllimport) unsigned int __cdecl ___lc_collate_cp_func(void);
__declspec(dllimport) void __cdecl _lock_locales(void);
__declspec(dllimport) void __cdecl _unlock_locales(void);
#ifdef __cplusplus
}
#endif
