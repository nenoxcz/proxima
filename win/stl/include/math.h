// Proxima (stage 67): mingw-w64's math.h, without its classification macros in
// C++ (the UCRT has none there; the Microsoft STL's <cmath> defines them)
#pragma once
#include_next <math.h>
#ifdef __cplusplus
#undef fpclassify
#undef isfinite
#undef isinf
#undef isnan
#undef isnormal
#undef signbit
#undef isgreater
#undef isgreaterequal
#undef isless
#undef islessequal
#undef islessgreater
#undef isunordered
#endif
// The UCRT's classification values (mingw-w64's differ), and its C++ overloads
#undef FP_INFINITE
#undef FP_NAN
#undef FP_NORMAL
#undef FP_SUBNORMAL
#undef FP_ZERO
#define FP_INFINITE  1
#define FP_NAN       2
#define FP_NORMAL    (-1)
#define FP_SUBNORMAL (-2)
#define FP_ZERO      0
#ifdef __cplusplus
extern "C++" {
inline int fpclassify(float _X) noexcept { return __builtin_fpclassify(FP_NAN, FP_INFINITE, FP_NORMAL, FP_SUBNORMAL, FP_ZERO, _X); }
inline int fpclassify(double _X) noexcept { return __builtin_fpclassify(FP_NAN, FP_INFINITE, FP_NORMAL, FP_SUBNORMAL, FP_ZERO, _X); }
inline int fpclassify(long double _X) noexcept { return __builtin_fpclassify(FP_NAN, FP_INFINITE, FP_NORMAL, FP_SUBNORMAL, FP_ZERO, _X); }
inline bool signbit(float _X) noexcept { return __builtin_signbit(_X); }
inline bool signbit(double _X) noexcept { return __builtin_signbit(_X); }
inline bool signbit(long double _X) noexcept { return __builtin_signbit(_X); }
}
#endif
// Dinkumware's layout of double and float (the STL's x*.cpp helpers use these)
#define _DOFF  4
#define _DFRAC ((unsigned short)((1 << _DOFF) - 1))
#define _DMASK ((unsigned short)(0x7fff & ~_DFRAC))
#define _DMAX  ((unsigned short)((1 << (15 - _DOFF)) - 1))
#define _DSIGN ((unsigned short)0x8000)
#define _FOFF  7
#define _FFRAC ((unsigned short)((1 << _FOFF) - 1))
#define _FMASK ((unsigned short)(0x7fff & ~_FFRAC))
#define _FMAX  ((unsigned short)((1 << (15 - _FOFF)) - 1))
#define _FSIGN ((unsigned short)0x8000)
