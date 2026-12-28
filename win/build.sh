#!/bin/sh
# Stage 66: builds NTDLL.DLL, KERNEL32.DLL and MSVCRT.DLL for Proxima's Windows layer.
# usage: win/build.sh OUTDIR   (run from the repository root)
set -e
O=${1:-build/win}
mkdir -p "$O/obj"
CC="clang --target=x86_64-pc-windows-msvc -ffreestanding -nostdlibinc -O2 -fno-stack-protector -mno-stack-arg-probe -fno-asynchronous-unwind-tables -fno-unwind-tables -Wall -Wno-unused-function -Wno-empty-body -mno-red-zone"
LINK="lld-link /nologo /dll /nodefaultlib /machine:x64 /subsystem:console /dynamicbase /nxcompat /opt:ref /filealign:0x200"
# ntdll first: the others import from it
$CC -fno-builtin -c win/ntdll.c -o "$O/obj/ntdll.o"
$LINK /entry:PxStart /base:0xC0000000 /out:"$O/NTDLL.DLL" /implib:"$O/ntdll.lib" "$O/obj/ntdll.o"
$CC -fno-builtin -c win/kernel32.c -o "$O/obj/kernel32.o"
$LINK /entry:DllMain /base:0xC0400000 /out:"$O/KERNEL32.DLL" /implib:"$O/kernel32.lib" "$O/obj/kernel32.o" "$O/ntdll.lib"
# msvcrt: our part, then musl's printf/scanf/strtod and math (MIT, win/crt/musl/COPYRIGHT)
MW="-Wno-shift-op-parentheses -Wno-parentheses -Wno-unused-variable -Wno-unused-but-set-variable -Wno-sign-compare -Wno-unknown-pragmas -Wno-bitwise-op-parentheses -Wno-dangling-else -Wno-implicit-int-float-conversion"
$CC -fno-builtin -Iwin -Iwin/crt/include -c win/msvcrt.c -o "$O/obj/msvcrt.o"
objs="$O/obj/msvcrt.o"
for f in vfprintf vfscanf floatscan intscan shgetc; do
    $CC $MW -Iwin/crt/include -c win/crt/musl/$f.c -o "$O/obj/m_$f.o"
    objs="$objs $O/obj/m_$f.o"
done
for f in win/crt/musl/math/*.c; do
    b=$(basename "$f" .c)
    $CC $MW -Iwin/crt/include -Iwin/crt/musl/math -c "$f" -o "$O/obj/math_$b.o"
    objs="$objs $O/obj/math_$b.o"
done
# every function the math files define is exported by name (not musl's own __ helpers)
expf=""
for b in $(llvm-nm-20 --defined-only -g "$O"/obj/math_*.o | awk '$2=="T"{print $3}' | grep -v '^__' | sort -u); do
    expf="$expf /export:$b"
done
$LINK /entry:DllMain /base:0xC0800000 /out:"$O/MSVCRT.DLL" /implib:"$O/msvcrt.lib" $objs $expf "$O/kernel32.lib" "$O/ntdll.lib"
ls -l "$O"/*.DLL
