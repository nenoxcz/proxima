#!/bin/sh
# isa_level.sh CC FLAGS... : prints the x86-64 level (1 to 4) that code built
# with these flags needs. Any feature above a level rounds up to the next
# one, so a -march with AVX but no AVX2 counts as v3: the kernel then refuses
# it on a v2 CPU rather than let it stop on an AVX instruction.
CC=$1; shift
m=$(echo | $CC -target x86_64-none-elf "$@" -dM -E - 2>/dev/null)
has() { echo "$m" | grep -q "#define __$1__ "; }
if has AVX512F || has AVX512BW || has AVX512VL || has AVX512DQ || has AVX512CD; then echo 4
elif has AVX || has AVX2 || has FMA || has BMI2 || has F16C || has BMI || has LZCNT || has MOVBE; then echo 3
elif has SSE4_2 || has SSE4_1 || has SSSE3 || has POPCNT || has SSE3; then echo 2
else echo 1; fi
