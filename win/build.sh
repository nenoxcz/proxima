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
$LINK /entry:DllMain /base:0xC0400000 /out:"$O/KERNEL32.DLL" /implib:"$O/kernel32.lib" "$O/obj/kernel32.o" "$O/ntdll.lib" \
    /export:RtlCaptureContext /export:RtlRestoreContext /export:RaiseException /export:RtlUnwindEx /export:RtlRaiseException /export:RtlCaptureStackBackTrace
# msvcrt: our part, then musl's printf/scanf/strtod and math (MIT, win/crt/musl/COPYRIGHT)
MW="-Wno-shift-op-parentheses -Wno-parentheses -Wno-unused-variable -Wno-unused-but-set-variable -Wno-sign-compare -Wno-unknown-pragmas -Wno-bitwise-op-parentheses -Wno-dangling-else -Wno-implicit-int-float-conversion"
$CC -fno-builtin -Iwin -Iwin/crt/include -c win/msvcrt.c -o "$O/obj/msvcrt.o"
# stage 67: the C++ runtime's names (new/delete, type_info, dynamic_cast, typeid)
clang++ --target=x86_64-pc-windows-msvc -ffreestanding -nostdlibinc -O2 -fno-stack-protector -mno-stack-arg-probe \
    -fno-exceptions -fno-rtti -fno-asynchronous-unwind-tables -Wall -mno-red-zone -c win/vcrt.cpp -o "$O/obj/vcrt.o"
objs="$O/obj/msvcrt.o $O/obj/vcrt.o"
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
$LINK /entry:DllMain /base:0xC0800000 /out:"$O/MSVCRT.DLL" /implib:"$O/msvcrt.lib" $objs $expf "$O/kernel32.lib" "$O/ntdll.lib" \
    /export:_CxxThrowException /export:PxCxxThrowCopy
# stage 67: Windows sockets on Proxima's TCP; ordinals as in Windows (programs import some by number)
$CC -fno-builtin -c win/ws2_32.c -o "$O/obj/ws2_32.o"
ords="/export:accept,@1 /export:bind,@2 /export:closesocket,@3 /export:connect,@4 /export:getpeername,@5 \
/export:getsockname,@6 /export:getsockopt,@7 /export:htonl,@8 /export:htons,@9 /export:ioctlsocket,@10 \
/export:inet_addr,@11 /export:inet_ntoa,@12 /export:listen,@13 /export:ntohl,@14 /export:ntohs,@15 /export:recv,@16 \
/export:recvfrom,@17 /export:select,@18 /export:send,@19 /export:sendto,@20 /export:setsockopt,@21 /export:shutdown,@22 \
/export:socket,@23 /export:gethostbyname,@52 /export:gethostname,@57 /export:WSAGetLastError,@111 \
/export:WSASetLastError,@112 /export:WSAStartup,@115 /export:WSACleanup,@116 /export:__WSAFDIsSet,@151"
$LINK /entry:DllMain /base:0xC1000000 /out:"$O/WS2_32.DLL" /implib:"$O/ws2_32.lib" "$O/obj/ws2_32.o" $ords "$O/ntdll.lib"
# stage 73: windows and drawing (GDI32 first: USER32 asks it for its windows' DCs)
$CC -fno-builtin -c win/gdi32.c -o "$O/obj/gdi32.o"
$LINK /entry:DllMain /base:0xC1400000 /out:"$O/GDI32.DLL" /implib:"$O/gdi32.lib" "$O/obj/gdi32.o" "$O/ntdll.lib"
$CC -fno-builtin -c win/user32.c -o "$O/obj/user32.o"
$LINK /entry:DllMain /base:0xC1800000 /out:"$O/USER32.DLL" /implib:"$O/user32.lib" "$O/obj/user32.o" "$O/gdi32.lib" "$O/kernel32.lib" "$O/ntdll.lib"
$CC -fno-builtin -c win/msimg32.c -o "$O/obj/msimg32.o"
$LINK /entry:DllMain /base:0xC1C00000 /out:"$O/MSIMG32.DLL" /implib:"$O/msimg32.lib" "$O/obj/msimg32.o" "$O/gdi32.lib"
# stage 81: sound. COM's start (OLE32), WASAPI (MMDEVAPI), AVRT, WINMM (timers, waveOut), XAudio2 and
# X3DAudio (XAUDIO2_9, also as XAUDIO2_8), DirectSound: each stream is a ring the desktop mixes (win/pxaudio.h)
$CC -fno-builtin -c win/ole32.c -o "$O/obj/ole32.o"
$LINK /entry:DllMain /base:0xC5000000 /out:"$O/OLE32.DLL" /implib:"$O/ole32.lib" "$O/obj/ole32.o" "$O/kernel32.lib" "$O/ntdll.lib"
$CC -fno-builtin -c win/mmdevapi.c -o "$O/obj/mmdevapi.o"
$LINK /entry:DllMain /base:0xC5200000 /out:"$O/MMDEVAPI.DLL" /implib:"$O/mmdevapi.lib" "$O/obj/mmdevapi.o" "$O/ole32.lib" "$O/kernel32.lib" "$O/ntdll.lib"
$CC -fno-builtin -DPXW_AVRT -c win/winmm.c -o "$O/obj/avrt.o"
$LINK /entry:DllMain /base:0xC5400000 /out:"$O/AVRT.DLL" /implib:"$O/avrt.lib" "$O/obj/avrt.o" "$O/kernel32.lib" "$O/ntdll.lib"
$CC -fno-builtin -c win/winmm.c -o "$O/obj/winmm.o"
$LINK /entry:DllMain /base:0xC5600000 /out:"$O/WINMM.DLL" /implib:"$O/winmm.lib" "$O/obj/winmm.o" "$O/kernel32.lib" "$O/ntdll.lib"
$CC -fno-builtin -c win/xaudio2.c -o "$O/obj/xaudio2.o"
$LINK /entry:DllMain /base:0xC5800000 /out:"$O/XAUDIO2_9.DLL" /implib:"$O/xaudio2_9.lib" "$O/obj/xaudio2.o" "$O/kernel32.lib" "$O/ntdll.lib"
cp "$O/XAUDIO2_9.DLL" "$O/XAUDIO2_8.DLL"
$CC -fno-builtin -c win/dsound.c -o "$O/obj/dsound.o"
$LINK /entry:DllMain /base:0xC5A00000 /out:"$O/DSOUND.DLL" /implib:"$O/dsound.lib" "$O/obj/dsound.o" "$O/kernel32.lib" "$O/ntdll.lib"
ls -l "$O"/*.DLL
