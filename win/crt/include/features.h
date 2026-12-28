/* Proxima msvcrt (stage 66): what musl's sources expect from features.h */
#ifndef PXCRT_FEATURES_H
#define PXCRT_FEATURES_H
#define hidden
#define weak_alias(old, new) extern __typeof(old) new __attribute__((alias(#old)))
#define restrict __restrict
#endif
