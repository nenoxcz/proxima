#!/bin/bash
# Stage 74 (Vulkan for Windows programs): the same SwiftShader (Vulkan on the
# CPU, Apache 2.0) with the same patches, built as a Windows library for
# Windows programs on Proxima: vulkan-1.dll. It answers vkGetInstanceProcAddr
# itself (no loader) and shows its pictures through VK_KHR_win32_surface,
# which draws with StretchDIBits into the window: Proxima's GDI32 and USER32
# (win/) put that on the desktop.
# Its base, 0xC2000000, follows the other system libraries' (win/build.sh): Proxima
# puts system libraries where they ask to be, below 4 GB.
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
mkdir -p "$OUT/shim"
# mingw's headers are lower case; SwiftShader and marl include <Windows.h>
echo '#include <windows.h>' > "$OUT/shim/Windows.h"
ln -sf /usr/x86_64-w64-mingw32/lib/libws2_32.a "$OUT/shim/libWS2_32.a"   # and -lWS2_32
# The source was written for MSVC on Windows; what mingw needs instead (each edit is
# made once, and none changes the Linux build):
# - subzero adds MSVC's /wd warning switches for any Windows build, not only MSVC's
sed -i 's/^if(WIN32)$/if(MSVC)  # proxima: MSVC switches only for MSVC/' "$SRC/third_party/subzero/CMakeLists.txt"
# - (the C++ flags: SwiftShader reads each Vulkan structure's type through VkBaseOutStructure,
#   which GCC's strict aliasing may read before it is written, as Chromium builds it: without)
# - ::write is in <io.h> there
grep -q 'proxima: mingw' "$SRC/third_party/llvm-subzero/lib/Support/ErrorHandling.cpp" || \
    sed -i 's|^#include <cassert>$|#include <cassert>\n#ifdef _WIN32\n#include <io.h>  // proxima: mingw\n#endif|' \
        "$SRC/third_party/llvm-subzero/lib/Support/ErrorHandling.cpp"
# - PRId64 needs <cinttypes>
grep -q 'proxima: mingw' "$SRC/third_party/llvm-subzero/lib/Support/Timer.cpp" || \
    sed -i 's|^#include "llvm/Support/Timer.h"$|#include "llvm/Support/Timer.h"\n#include <cinttypes>  // proxima: mingw|' \
        "$SRC/third_party/llvm-subzero/lib/Support/Timer.cpp"
# - __nop() and __cpuid() are MSVC's own; gcc takes the inline asm the other systems use
python3 - "$SRC" <<'PY'
import sys
src = sys.argv[1]
for f, old, new in [
    ("third_party/marl/src/scheduler.cpp", "#if defined(_WIN32)\n  __nop();", "#if defined(_MSC_VER)  // proxima: mingw\n  __nop();"),
    # MSVC's stack probe is __chkstk; gcc's, with the same rules (probes down to rsp - rax,
    # changes no register), is ___chkstk_ms
    ("third_party/subzero/src/IceTargetLoweringX8664.cpp", 'extern "C" void __chkstk();\n',
     'extern "C" void __chkstk();\n#ifdef __MINGW32__  // proxima: mingw\nextern "C" void ___chkstk_ms();\n#define __chkstk ___chkstk_ms\n#endif\n'),
    ("src/Reactor/SubzeroReactor.cpp", "#\tif defined(_WIN32)\n\t\t__cpuid(", "#\tif defined(_MSC_VER)  // proxima: mingw\n\t\t__cpuid("),
]:
    p = src + "/" + f
    t = open(p).read()
    if old in t:
        open(p, "w").write(t.replace(old, new, 1))
PY
if [ ! -f "$OUT/build.ninja" ]; then
    cmake -S "$SRC" -B "$OUT" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_TOOLCHAIN_FILE="$OUT.toolchain.cmake" \
        -DCMAKE_SHARED_LINKER_FLAGS="-L$OUT/shim -static -static-libgcc -static-libstdc++ -Wl,--image-base,0xC2000000 $SRC/src/Vulkan/vk_swiftshader.def" \
        -DCMAKE_CXX_FLAGS="-I$OUT/shim -fno-strict-aliasing -D__STDC_LIMIT_MACROS -D__STDC_CONSTANT_MACROS -D__STDC_FORMAT_MACROS -DHAVE_LIBPSAPI=1 -DHAVE_LIBSHELL32=1" \
        -DCMAKE_C_FLAGS="-I$OUT/shim" \
        -DREACTOR_BACKEND=Subzero \
        -DSWIFTSHADER_BUILD_TESTS=OFF -DSWIFTSHADER_BUILD_BENCHMARKS=OFF -DSWIFTSHADER_BUILD_PVR=OFF \
        -DSWIFTSHADER_BUILD_WSI_XCB=OFF -DSWIFTSHADER_BUILD_WSI_WAYLAND=OFF \
        -DSWIFTSHADER_BUILD_WSI_DIRECTFB=OFF -DSWIFTSHADER_BUILD_WSI_D2D=OFF \
        -DSWIFTSHADER_ENABLE_ASTC=OFF -DSWIFTSHADER_WARNINGS_AS_ERRORS=OFF \
        -DMARL_BUILD_TESTS=OFF -DMARL_BUILD_EXAMPLES=OFF
fi
ninja -C "$OUT" ${SS_NINJA_ARGS} vk_swiftshader
echo "SwiftShader for Windows built: $(find "$OUT" -name 'libvk_swiftshader.dll' | head -1)"
# the import library programs link with (-lvulkan-1), naming the DLL as Windows programs know it
x86_64-w64-mingw32-dlltool -d "$SRC/src/Vulkan/vk_swiftshader.def" -D vulkan-1.dll -l "$OUT/libvulkan-1.a"
