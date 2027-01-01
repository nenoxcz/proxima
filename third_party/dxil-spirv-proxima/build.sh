#!/bin/bash
# Stage 77: dxil-spirv (github.com/HansKristian-Work/dxil-spirv, MIT licence) as a
# static library for Proxima's Direct3D 12, built for Windows with mingw-w64. It turns
# Shader Model 6 (DXIL) shaders into SPIR-V. Its parts: bc-decoder (MIT), glslang's
# SPIR-V builder (BSD-3-Clause) and SPIRV-Headers (Khronos, MIT-style). The DXBC path
# through dxbc-spirv is left out (dxbc_stub.cpp): DXVK compiles DXBC shaders.
# usage: third_party/dxil-spirv-proxima/build.sh [OUTDIR]
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
SRC="${DXIL_SPIRV_SRC:-$ROOT/build/dx12-src/dxil-spirv}"
OUT="${1:-$ROOT/build/dxil-spirv-win}"
REV=5544e4080ad9d13863be6c2809b627a183d99c6e
if [ ! -f "$SRC/dxil_spirv_c.h" ]; then
    git clone -q https://github.com/HansKristian-Work/dxil-spirv.git "$SRC"
    git -C "$SRC" checkout -q $REV
fi
git -C "$SRC" submodule update --init --depth 1 third_party/spirv-headers > /dev/null
mkdir -p "$OUT/obj"
# the source list is the one in dxil-spirv's own meson.build
FILES=$(python3 -I - "$SRC/meson.build" <<'PY'
import re, sys
t = open(sys.argv[1]).read()
body = t[t.index("dxil_spirv_src = ["):]
body = body[:body.index("]")]
print(" ".join(re.findall(r"'([^']+\.cpp)'", body)))
PY
)
FLAGS="-std=c++14 -O2 -DAMD_EXTENSIONS -DHAVE_LLVMBC -DNOMINMAX -fno-exceptions -fvisibility=hidden -w
 -I$SRC -I$SRC/bc -I$SRC/debug -I$SRC/util -I$SRC/third_party/bc-decoder -I$SRC/third_party/glslang-spirv
 -I$SRC/third_party/spirv-headers/include/spirv/unified1"
OBJS=""
for f in $FILES; do
    o="$OUT/obj/$(echo "$f" | tr '/' '_').o"
    if [ ! -f "$o" ] || [ "$SRC/$f" -nt "$o" ]; then
        x86_64-w64-mingw32-g++ $FLAGS -c "$SRC/$f" -o "$o"
    fi
    OBJS="$OBJS $o"
done
x86_64-w64-mingw32-g++ $FLAGS -c "$HERE/dxbc_stub.cpp" -o "$OUT/obj/dxbc_stub.o"
python3 -c "import os; p='$OUT/libdxil-spirv.a'; os.path.exists(p) and os.remove(p)"
x86_64-w64-mingw32-ar rcs "$OUT/libdxil-spirv.a" $OBJS "$OUT/obj/dxbc_stub.o"
ls -l "$OUT/libdxil-spirv.a"
