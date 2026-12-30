#!/bin/sh
# Stage 69: ehtest.exe (C++ exceptions and SEH) with clang for the msvc target,
# against our DLLs (win/build.sh and win/stl/build.sh into DLLDIR first)
# usage: win/tests/build_eh.sh DLLDIR OUTDIR
set -e
D=${1:-build/win}
O=${2:-build/win/tests}
mkdir -p "$O"
MI=${MINGW_INCLUDE:-/usr/x86_64-w64-mingw32/include}
CLANGINC=$(clang-20 -print-resource-dir)/include
for t in ehtest ehfail; do
clang++-20 --target=x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -fgnuc-version=13 -std=c++20 -O2 \
    -fexceptions -fcxx-exceptions -nostdinc -w -D_DLL -D_UCRT -D__MSVCRT_VERSION__=0xE00 \
    -isystem win/stl/include -isystem third_party/msstl/inc -isystem "$CLANGINC" -isystem "$D/stl/ov" -isystem "$MI" \
    -c win/tests/$t.cpp -o "$O/$t.obj"
lld-link /nologo /nodefaultlib /machine:x64 /subsystem:console /dynamicbase /nxcompat /entry:mainCRTStartup \
    /out:"$O/$t.exe" "$O/$t.obj" "$D/msvcrt.lib" "$D/kernel32.lib" "$D/msvcp140.lib"
done
ls -l "$O"/eh*.exe
