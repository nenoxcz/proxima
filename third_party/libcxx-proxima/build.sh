#!/bin/bash
# Builds LLVM's C++ runtime (libc++, libc++abi, libunwind) for Proxima OS on
# top of mlibc. Apache 2.0 with LLVM exception, https://github.com/llvm/llvm-project
# Fetches the runtimes at the tag matching clang 20 (sparse checkout, about
# 180 MB), builds static libraries and installs them into build/sysroot.
# Needs: git, clang-20, lld-20, cmake, ninja, and mlibc already installed
# (third_party/mlibc-proxima/build.sh).
set -e
LLVM_TAG=llvmorg-20.1.2
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
SRC="$ROOT/build/llvm-src"
OUT="$ROOT/build/libcxx-build"
SYSROOT="$ROOT/build/sysroot"
CC=${CC:-clang-20}
CXX=${CXX:-clang++-20}

if [ ! -f "$SYSROOT/usr/lib/libc.a" ]; then
    echo "mlibc is not built yet: run third_party/mlibc-proxima/build.sh first" >&2
    exit 1
fi
if [ ! -d "$SRC/.git" ]; then
    git clone -q --depth 1 --branch "$LLVM_TAG" --filter=blob:none --sparse \
        https://github.com/llvm/llvm-project.git "$SRC"
    git -C "$SRC" sparse-checkout set libcxx libcxxabi libunwind runtimes cmake \
        llvm/cmake llvm/utils/llvm-lit llvm/utils/lit libc
fi

FLAGS="--target=x86_64-unknown-none-elf --sysroot=$SYSROOT -D_GNU_SOURCE -fno-stack-protector"
if [ ! -f "$OUT/build.ninja" ]; then
    cmake -S "$SRC/runtimes" -B "$OUT" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX=/usr \
        -DCMAKE_SYSTEM_NAME=Linux \
        -DCMAKE_C_COMPILER="$CC" -DCMAKE_CXX_COMPILER="$CXX" -DCMAKE_ASM_COMPILER="$CC" \
        -DCMAKE_C_COMPILER_TARGET=x86_64-unknown-none-elf \
        -DCMAKE_CXX_COMPILER_TARGET=x86_64-unknown-none-elf \
        -DCMAKE_ASM_COMPILER_TARGET=x86_64-unknown-none-elf \
        -DCMAKE_SYSROOT="$SYSROOT" \
        -DCMAKE_C_FLAGS="$FLAGS" -DCMAKE_CXX_FLAGS="$FLAGS" -DCMAKE_ASM_FLAGS="$FLAGS" \
        -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY \
        -DLLVM_ENABLE_RUNTIMES="libcxx;libcxxabi;libunwind" \
        -DLIBCXX_ENABLE_SHARED=OFF -DLIBCXXABI_ENABLE_SHARED=OFF -DLIBUNWIND_ENABLE_SHARED=OFF \
        -DLIBCXX_ENABLE_STATIC=ON -DLIBCXXABI_ENABLE_STATIC=ON -DLIBUNWIND_ENABLE_STATIC=ON \
        -DLIBCXX_CXX_ABI=libcxxabi \
        -DLIBCXXABI_USE_LLVM_UNWINDER=ON -DLIBCXXABI_ENABLE_STATIC_UNWINDER=ON \
        -DLIBCXXABI_USE_COMPILER_RT=ON -DLIBUNWIND_USE_COMPILER_RT=ON -DLIBCXX_USE_COMPILER_RT=ON \
        -DLIBCXX_HAS_PTHREAD_API=ON -DLIBCXXABI_HAS_PTHREAD_API=ON \
        -DLIBCXX_HAS_MUSL_LIBC=OFF \
        -DLIBCXX_EXTRA_SITE_DEFINES=_LIBCPP_PROVIDES_DEFAULT_RUNE_TABLE \
        -DLIBCXX_INCLUDE_TESTS=OFF -DLIBCXX_INCLUDE_BENCHMARKS=OFF \
        -DLIBCXXABI_INCLUDE_TESTS=OFF -DLIBUNWIND_INCLUDE_TESTS=OFF \
        -DLIBCXX_ENABLE_STATIC_ABI_LIBRARY=ON \
        -DLIBCXX_ENABLE_TIME_ZONE_DATABASE=OFF
fi
ninja -C "$OUT"
DESTDIR="$SYSROOT" ninja -C "$OUT" install
echo "libc++ installed in $SYSROOT/usr"
