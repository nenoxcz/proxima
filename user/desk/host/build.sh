#!/bin/bash
# build.sh - the desktop for the build machine (stage 70): the same drawing
# code, with hsys.c standing in for the kernel. Run it with run.sh.
# usage: user/desk/host/build.sh [OUTDIR]   (run from anywhere)
set -e
R=$(cd "$(dirname "$0")/../../.." && pwd)
O=${1:-$R/build/deskhost}
mkdir -p "$O/obj"
CC=${CC:-clang-20}
CF="-O2 -w -DDESK_HOST -I$R/third_party/plutovg/include -I$R/third_party/stb -I$R/abi -I$R/user/desk -DPLUTOVG_BUILD_STATIC"
for f in "$R"/third_party/plutovg/source/*.c; do
    b=$(basename "$f" .c)
    [ "$O/obj/pv_$b.o" -nt "$f" ] || $CC $CF -c "$f" -o "$O/obj/pv_$b.o"
done
for f in shell gfx text icons apps lock; do $CC $CF -c "$R/user/desk/$f.c" -o "$O/obj/d_$f.o"; done
$CC $CF -c "$R/user/desk/host/hsys.c" -o "$O/obj/hsys.o"
WALL=; [ -f "$R/user/desk/wallpaper.jpg" ] && WALL=-DHAVE_WALL
$CC -c -x assembler-with-cpp $WALL -I"$R" "$R/user/desk/assets.S" -o "$O/obj/assets.o"
$CC -o "$O/desk" "$O"/obj/*.o -lm
echo "$O/desk"
