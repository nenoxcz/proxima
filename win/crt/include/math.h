#ifndef PXCRT_MATH_H
#define PXCRT_MATH_H
#include <features.h>
typedef double double_t;
typedef float float_t;
#define NAN       __builtin_nanf("")
#define INFINITY  __builtin_inff()
#define HUGE_VAL  __builtin_huge_val()
#define HUGE_VALF __builtin_huge_valf()
#define HUGE_VALL __builtin_huge_vall()
#define FP_NAN       0
#define FP_INFINITE  1
#define FP_ZERO      2
#define FP_SUBNORMAL 3
#define FP_NORMAL    4
#define FP_ILOGBNAN (-1-0x7fffffff)
#define FP_ILOGB0 FP_ILOGBNAN
#define MATH_ERRNO 1
#define MATH_ERREXCEPT 2
#define math_errhandling 2
#define fpclassify(x) __builtin_fpclassify(FP_NAN, FP_INFINITE, FP_NORMAL, FP_SUBNORMAL, FP_ZERO, x)
#define isinf(x) __builtin_isinf(x)
#define isnan(x) __builtin_isnan(x)
#define isnormal(x) __builtin_isnormal(x)
#define isfinite(x) __builtin_isfinite(x)
#define signbit(x) __builtin_signbit(x)
#define isunordered(x,y) __builtin_isunordered(x,y)
#define isless(x,y) __builtin_isless(x,y)
#define islessequal(x,y) __builtin_islessequal(x,y)
#define isgreater(x,y) __builtin_isgreater(x,y)
#define isgreaterequal(x,y) __builtin_isgreaterequal(x,y)
#define M_PI 3.14159265358979323846
#define M_PI_2 1.57079632679489661923
double acos(double); double asin(double); double atan(double); double atan2(double, double);
double cos(double); double sin(double); double tan(double);
double cosh(double); double sinh(double); double tanh(double);
double acosh(double); double asinh(double); double atanh(double);
double exp(double); double exp2(double); double exp10(double); double expm1(double);
double frexp(double, int*); double ldexp(double, int); double scalbn(double, int);
double log(double); double log10(double); double log2(double); double log1p(double); double logb(double);
int ilogb(double); double modf(double, double*);
double pow(double, double); double sqrt(double); double cbrt(double); double hypot(double, double);
double ceil(double); double floor(double); double trunc(double); double round(double); double rint(double);
double nearbyint(double); long lround(double); long long llround(double);
double fabs(double); double fmod(double, double); double remainder(double, double); double remquo(double, double, int*);
double copysign(double, double); double nextafter(double, double); double fmax(double, double); double fmin(double, double);
double erf(double); double erfc(double); double tgamma(double); double lgamma(double); double lgamma_r(double, int*);
float lgammaf(float); float tgammaf(float);
float sqrtf(float); float fabsf(float);
float acosf(float); float asinf(float); float atanf(float); float atan2f(float, float);
float cosf(float); float sinf(float); float tanf(float); float coshf(float); float sinhf(float); float tanhf(float);
float expf(float); float exp2f(float); float expm1f(float); float logf(float); float log10f(float); float log2f(float);
float powf(float, float); float floorf(float); float ceilf(float); float fmodf(float, float); float frexpf(float, int*);
float ldexpf(float, int); float scalbnf(float, int); float modff(float, float*); float truncf(float); float roundf(float);
float copysignf(float, float); float fmaxf(float, float); float fminf(float, float); float hypotf(float, float); float cbrtf(float);
float rintf(float); float nearbyintf(float); float erff(float); float erfcf(float); float fmaf(float, float, float); int ilogbf(float);
float log1pf(float); long lroundf(float); float nextafterf(float, float);
long lrint(double); double fdim(double, double); double fma(double, double, double);
double j0(double); double j1(double); double jn(int, double); double y0(double); double y1(double); double yn(int, double);
long double frexpl(long double, int*); long double scalbnl(long double, int); long double fmodl(long double, long double);
long double copysignl(long double, long double); long double fabsl(long double);
#endif
