#!/bin/sh
# Stage 66: the Windows test programs, built with mingw-w64 (gcc-mingw-w64-x86-64).
# Copy the .exe files to the disk (they run unsigned, in /APPS/UNSIGNED):
#   run hello.exe        prints a line and "heap ok", exit code 7
#   run wtest.exe        25 checks: printf, scanf, strtod, math, qsort, files (C and Win32),
#                        threads, critical sections, _beginthreadex, __thread, events,
#                        setjmp/longjmp, VirtualAlloc, malloc, time, Sleep, environment
#   run wcs.exe          4 threads x 100000: interlocked, critical section, SRW lock
#   run /APPS/UNSIGNED/ptest.exe  19 checks: CreateProcess, pipes, exit codes, _popen, system (stage 72;
#                        it starts itself, so it must sit in its own folder)
#   run "lua.exe test.lua"  Lua 5.4.7 (github.com/lua/lua, tag v5.4.7, every .c but
#                        ltests.c onelua.c luac.c) with test.lua in /APPS/UNSIGNED
set -e
O=${1:-build/win/tests}
mkdir -p "$O"
for t in hello wtest wcs ptest; do x86_64-w64-mingw32-gcc -O2 -o "$O/$t.exe" "win/tests/$t.c"; done
ls -l "$O"
