// Proxima (stage 67): mingw-w64's windows.h for building the Microsoft STL with
// clang: without its copies of the string intrinsics (clang's intrin.h has
// them), plus newer functions it does not declare yet
#pragma once
#define __INTRINSIC_DEFINED___movsb
#define __INTRINSIC_DEFINED___movsw
#define __INTRINSIC_DEFINED___movsd
#define __INTRINSIC_DEFINED___movsq
#define __INTRINSIC_DEFINED___stosb
#define __INTRINSIC_DEFINED___stosw
#define __INTRINSIC_DEFINED___stosd
#define __INTRINSIC_DEFINED___stosq
#include_next <windows.h>
#ifdef __cplusplus
extern "C" {
#endif
__declspec(dllimport) DWORD WINAPI GetTempPath2W(DWORD, LPWSTR);
#ifdef __cplusplus
}
#endif
