#!/bin/bash
# Builds mlibc (MIT, https://github.com/managarm/mlibc) for Proxima OS.
# Fetches mlibc at a fixed commit, adds sysdeps/proxima from this folder,
# and installs headers, libc.a and crt files into build/sysroot.
# Needs: git, clang/lld/llvm-ar, meson, ninja.
set -e
MLIBC_COMMIT=5a167185cda8cb350f1ec04cc5c808141e3f4f1d
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
SRC="$ROOT/build/mlibc-src"
OUT="$ROOT/build/mlibc-build"
SYSROOT="$ROOT/build/sysroot"

if [ ! -d "$SRC/.git" ]; then
    git clone -q https://github.com/managarm/mlibc.git "$SRC"
fi
git -C "$SRC" fetch -q origin "$MLIBC_COMMIT" 2>/dev/null || true
git -C "$SRC" checkout -q -f "$MLIBC_COMMIT"

# Small fixes to mlibc itself, kept as patches (see patches/README in README.md)
for p in "$HERE"/patches/*.patch; do
    [ -f "$p" ] && git -C "$SRC" apply "$p"
done

# Our sysdeps, plus the Linux ABI headers through the same links mlibc's demo port uses
mkdir -p "$SRC/sysdeps/proxima"
cp -r "$HERE/sysdeps/proxima/." "$SRC/sysdeps/proxima/"
mkdir -p "$SRC/sysdeps/proxima/include/abi-bits"
: > "$SRC/sysdeps/proxima/abi-bits.list"
for h in "$SRC"/abis/linux/*.h; do
    n="$(basename "$h")"
    ln -sfn "../../../../abis/linux/$n" "$SRC/sysdeps/proxima/include/abi-bits/$n"
    echo "include/abi-bits/$n" >> "$SRC/sysdeps/proxima/abi-bits.list"
done
if ! grep -q "sysdeps/proxima" "$SRC/meson.build"; then
    sed -i "s|^elif host_machine.system() == 'demo'|elif host_machine.system() == 'proxima'\n\tsubdir('sysdeps/proxima')\n&|" "$SRC/meson.build"
fi

if [ ! -f "$OUT/build.ninja" ]; then
    meson setup "$OUT" "$SRC" --cross-file "$HERE/proxima.cross-file" \
        --prefix=/usr --libdir=lib -Ddefault_library=static -Dbuildtype=release \
        -Duse_freestnd_hdrs=enabled -Dlibgcc_dependency=disabled \
        -Dlinux_option=disabled -Dglibc_option=enabled -Dbsd_option=disabled
fi
# frigg (mlibc's allocator, a meson subproject fetched by the setup above)
# gets its own small patches, kept in patches/frigg
FRIGG="$SRC/subprojects/frigg"
if [ -d "$FRIGG/.git" ]; then
    git -C "$FRIGG" checkout -q -f -- .
    for p in "$HERE"/patches/frigg/*.patch; do
        [ -f "$p" ] && git -C "$FRIGG" apply "$p"
    done
fi
ninja -C "$OUT"
DESTDIR="$SYSROOT" meson install -C "$OUT" --quiet
echo "mlibc installed in $SYSROOT/usr"
