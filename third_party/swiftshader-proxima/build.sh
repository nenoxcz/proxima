#!/bin/bash
# Builds SwiftShader (Vulkan on the CPU, Apache 2.0, https://github.com/google/swiftshader)
# for Proxima OS on top of mlibc and libc++, with the Subzero JIT back end
# (NCSA). Pulls in marl (Apache 2.0), SPIRV-Tools (Apache 2.0) and
# SPIRV-Headers (Khronos, MIT style). The result is a static library,
# libvk_swiftshader.a, that a program links in and calls through
# vk_icdGetInstanceProcAddr: Proxima has no shared libraries.
# Needs: git, clang-20, lld-20, cmake, ninja, python3, and mlibc + libc++
# already installed in build/sysroot.
set -e
SS_COMMIT=391ec386e00f0918de2aff8841419bda24cdbf71
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
SRC="${SS_SRC:-$ROOT/build/swiftshader-src}"
OUT="${SS_OUT:-$ROOT/build/swiftshader-build}"
SYSROOT="$ROOT/build/sysroot"
CC=${CC:-clang-20}
CXX=${CXX:-clang++-20}

if [ ! -f "$SYSROOT/usr/lib/libc++.a" ]; then
    echo "libc++ is not built yet: run third_party/libcxx-proxima/build.sh first" >&2
    exit 1
fi
if [ ! -d "$SRC/.git" ]; then
    git clone -q --filter=blob:none --no-checkout https://github.com/google/swiftshader.git "$SRC"
    git -C "$SRC" sparse-checkout set --no-cone '/*' '!/third_party/*' \
        /third_party/subzero /third_party/llvm-subzero /third_party/marl \
        /third_party/SPIRV-Tools /third_party/SPIRV-Headers
    git -C "$SRC" checkout -q "$SS_COMMIT"
fi
# Our changes, in order. The marker lists the patches applied; when the list
# here changes (a new patch), the tree is reset and all of them applied again.
WANT=$(cd "$HERE/patches" && ls *.patch 2>/dev/null)
if [ "$(cat "$SRC/.proxima-patched" 2>/dev/null)" != "$WANT" ]; then
    git -C "$SRC" checkout -q "$SS_COMMIT" -- .
    for p in "$HERE"/patches/*.patch; do
        [ -f "$p" ] && git -C "$SRC" apply "$p"
    done
    printf '%s\n' "$WANT" > "$SRC/.proxima-patched"
fi

FLAGS="--target=x86_64-unknown-none-elf --sysroot=$SYSROOT -D_GNU_SOURCE -fno-stack-protector -D__proxima__=1 -D__unix__=1 -D__unix=1"
CXXFLAGS="$FLAGS -nostdinc++ -isystem $SYSROOT/usr/include/c++/v1"
if [ ! -f "$OUT/build.ninja" ]; then
    cmake -S "$SRC" -B "$OUT" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=x86_64 \
        -DCMAKE_C_COMPILER="$CC" -DCMAKE_CXX_COMPILER="$CXX" -DCMAKE_ASM_COMPILER="$CC" \
        -DCMAKE_SYSROOT="$SYSROOT" \
        -DCMAKE_C_FLAGS="$FLAGS" -DCMAKE_CXX_FLAGS="$CXXFLAGS" -DCMAKE_ASM_FLAGS="$FLAGS" \
        -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY \
        -DPROXIMA=ON \
        -DREACTOR_BACKEND=Subzero \
        -DSWIFTSHADER_BUILD_TESTS=OFF -DSWIFTSHADER_BUILD_BENCHMARKS=OFF -DSWIFTSHADER_BUILD_PVR=OFF \
        -DSWIFTSHADER_BUILD_WSI_XCB=OFF -DSWIFTSHADER_BUILD_WSI_WAYLAND=OFF \
        -DSWIFTSHADER_BUILD_WSI_DIRECTFB=OFF -DSWIFTSHADER_BUILD_WSI_D2D=OFF \
        -DSWIFTSHADER_ENABLE_ASTC=OFF -DSWIFTSHADER_WARNINGS_AS_ERRORS=OFF \
        -DMARL_BUILD_TESTS=OFF -DMARL_BUILD_EXAMPLES=OFF
fi
ninja -C "$OUT" ${SS_NINJA_ARGS} vk_swiftshader
echo "SwiftShader built: $OUT/src/Vulkan/libvk_swiftshader.a"
