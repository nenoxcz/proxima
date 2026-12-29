#!/bin/sh
# Stage 67: MSVCP140.DLL, the C++ standard library of Visual C++ programs, built
# from Microsoft's STL (third_party/msstl, Apache-2.0 WITH LLVM-exception) with
# clang. The C side comes from our MSVCRT.DLL (C runtime plus the vcruntime
# part: new/delete, type_info, dynamic_cast) and KERNEL32.DLL.
# usage: win/stl/build.sh OUTDIR   (run from the repository root, after win/build.sh)
# Needs clang 20 (the STL checks for it) and the mingw-w64 C headers (Debian: mingw-w64-x86-64-dev) for the C library
# declarations the STL sources include; only used to compile, nothing is copied.
set -e
O=${1:-build/win}
S=third_party/msstl
MI=${MINGW_INCLUDE:-/usr/x86_64-w64-mingw32/include}
CLANG=${CLANG:-clang-20}
CLANGXX=${CLANGXX:-clang++-20}
CLANGINC=$($CLANG -print-resource-dir)/include
mkdir -p "$O/stl/obj" "$O/stl/ov"
# mingw's wchar.h declares mbstate_t again: guard it (our corecrt.h has MSVC's)
python3 - "$MI/wchar.h" "$O/stl/ov/wchar.h" <<'PY'
import sys
src = open(sys.argv[1]).read().split("\n")
out, i = [], 0
while i < len(src):
    l = src[i]
    if l.strip() == "#if defined(_UCRT) || defined(__LARGE_MBSTATE_T)" and i + 1 < len(src) and "_Mbstatet" in src[i + 1]:
        out.append("#ifndef _PX_MBSTATET")
        depth = 0
        while True:
            out.append(src[i])
            s = src[i].strip()
            if s.startswith("#if"): depth += 1
            elif s.startswith("#endif"):
                depth -= 1
                if depth == 0: break
            i += 1
        out.append("#endif")
    else:
        out.append(l)
    i += 1
assert "_PX_MBSTATET" in "\n".join(out), "wchar.h: mbstate_t block not found"
open(sys.argv[2], "w").write("\n".join(out))
PY
# <Windows.h> as the STL spells it (made here so the tree has no two names that differ only in case)
echo '#include <windows.h>' > "$O/stl/ov/Windows.h"
CXX="$CLANGXX --target=x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -fgnuc-version=13 -std=c++23 -O2 -fexceptions -fcxx-exceptions -nostdinc -w -D_CRTBLD -D_HAS_OLD_IOSTREAMS_MEMBERS=1 -DCRTDLL2 -D_DLL -D_UCRT -D__MSVCRT_VERSION__=0xE00 -D_CRT_RAND_S -isystem win/stl/include -isystem $S/inc -isystem $CLANGINC -isystem $O/stl/ov -isystem $MI"
# every source of Visual C++'s msvcp140.dll, in parallel
ls $S/src/*.cpp | grep -v '/syserror_import_lib.cpp$' > "$O/stl/srcs.txt"
echo win/stl/px_excptptr.cpp >> "$O/stl/srcs.txt"
export CXXCMD="$CXX" OD="$O/stl/obj"
xargs -P "$(nproc)" -I{} sh -c 'f={}; b=$(basename $f .cpp); $CXXCMD -c $f -o $OD/$b.obj || exit 255' < "$O/stl/srcs.txt"
$CLANG --target=x86_64-pc-windows-msvc -ffreestanding -nostdlibinc -O2 -fno-stack-protector -mno-stack-arg-probe -Wall -c win/stl/dllcrt.c -o "$O/stl/obj/dllcrt.obj"
lld-link /nologo /dll /nodefaultlib /machine:x64 /subsystem:console /dynamicbase /nxcompat /opt:ref /filealign:0x200 \
    /entry:_DllMainCRTStartup /base:0xC0C00000 /out:"$O/MSVCP140.DLL" /implib:"$O/msvcp140.lib" \
    "$O"/stl/obj/*.obj "$O/msvcrt.lib" "$O/kernel32.lib" "$O/ntdll.lib"
ls -l "$O/MSVCP140.DLL"
