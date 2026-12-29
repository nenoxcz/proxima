// Proxima (stage 67): setjmp.h as the UCRT declares it for x64 (16 x 16-byte
// jmp_buf), in place of mingw-w64's (whose _setjmp macro clashes with clang's intrin.h)
#pragma once
#include <vcruntime.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct __declspec(align(16)) _SETJMP_FLOAT128 { unsigned __int64 Part[2]; } SETJMP_FLOAT128;
#define _JBLEN 16
typedef SETJMP_FLOAT128 _JBTYPE;
#ifndef _JMP_BUF_DEFINED
#define _JMP_BUF_DEFINED
typedef _JBTYPE jmp_buf[_JBLEN];
#endif
int __cdecl _setjmp(jmp_buf _Buf);
#define setjmp _setjmp
__declspec(noreturn) void __cdecl longjmp(jmp_buf _Buf, int _Value);
#ifdef __cplusplus
}
#endif
