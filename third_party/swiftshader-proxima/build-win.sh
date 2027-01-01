#!/bin/bash
# Stage 74 (Vulkan for Windows programs): the same SwiftShader (Vulkan on the
# CPU, Apache 2.0) with the same patches, built as a Windows library for
# Windows programs on Proxima: vulkan-1.dll. It answers vkGetInstanceProcAddr
# itself (no loader) and shows its pictures through VK_KHR_win32_surface,
# which draws with StretchDIBits into the window: Proxima's GDI32 and USER32
# (win/) put that on the desktop.
# Built with mingw-w64 (g++-mingw-w64-x86-64-posix); the C++ runtime is linked
# in, so the DLL needs only Windows' own libraries, which Proxima has.
# usage: third_party/swiftshader-proxima/build-win.sh [OUTDIR]
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
SRC="${SS_SRC:-$ROOT/build/swiftshader-src}"
OUT="${1:-$ROOT/build/swiftshader-win}"
if [ ! -f "$SRC/.proxima-patched" ]; then
    echo "the SwiftShader tree is not there yet: run build.sh first" >&2
    exit 1
fi
cat > "$OUT.toolchain.cmake" <<'EOF'
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(CMAKE_C_COMPILER x86_64-w64-mingw32-gcc-posix)
set(CMAKE_CXX_COMPILER x86_64-w64-mingw32-g++-posix)
set(CMAKE_RC_COMPILER x86_64-w64-mingw32-windres)
set(CMAKE_FIND_ROOT_PATH /usr/x86_64-w64-mingw32)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
EOF
mkdir -p "$OUT"
if [ ! -f "$OUT/build.ninja" ]; then
    cmake -S "$SRC" -B "$OUT" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_TOOLCHAIN_FILE="$OUT.toolchain.cmake" \
        -DCMAKE_SHARED_LINKER_FLAGS="-static -static-libgcc -static-libstdc++" \
        -DREACTOR_BACKEND=Subzero \
        -DSWIFTSHADER_BUILD_TESTS=OFF -DSWIFTSHADER_BUILD_BENCHMARKS=OFF -DSWIFTSHADER_BUILD_PVR=OFF \
        -DSWIFTSHADER_BUILD_WSI_XCB=OFF -DSWIFTSHADER_BUILD_WSI_WAYLAND=OFF \
        -DSWIFTSHADER_BUILD_WSI_DIRECTFB=OFF -DSWIFTSHADER_BUILD_WSI_D2D=OFF \
        -DSWIFTSHADER_ENABLE_ASTC=OFF -DSWIFTSHADER_WARNINGS_AS_ERRORS=OFF \
        -DMARL_BUILD_TESTS=OFF -DMARL_BUILD_EXAMPLES=OFF
fi
ninja -C "$OUT" ${SS_NINJA_ARGS} vk_swiftshader
echo "SwiftShader for Windows built: $(find "$OUT" -name 'vk_swiftshader.dll' | head -1)"
