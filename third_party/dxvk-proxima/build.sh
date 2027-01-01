#!/bin/bash
# Stage 75 (DirectX for Windows programs): DXVK 1.10.3 (zlib licence,
# github.com/doitsujin/dxvk), Direct3D 9, 10 and 11 and DXGI on Vulkan, built for
# Windows with mingw-w64 and changed by patch.py for Proxima's Vulkan (SwiftShader).
# The libraries sit in /EFI/WIN beside vulkan-1.dll, at fixed bases below 4 GB as
# Proxima's system libraries do.
# usage: third_party/dxvk-proxima/build.sh [OUTDIR]
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
SRC="${DXVK_SRC:-$ROOT/build/dxvk-src}"
OUT="${1:-$ROOT/build/dxvk-win}"
if [ ! -d "$SRC/src/d3d11" ]; then
    git clone -q --depth 1 --branch v1.10.3 https://github.com/doitsujin/dxvk.git "$SRC"
fi
# Microsoft's DirectX-Headers (MIT) for Proxima's Direct3D 12 (stage 77)
DXH="${DXH_SRC:-$ROOT/build/dx12-src/DirectX-Headers}"
if [ ! -d "$DXH/include/directx" ]; then
    git clone -q https://github.com/microsoft/DirectX-Headers.git "$DXH"
    git -C "$DXH" checkout -q 364a2f4446b845e2046b3121a5d315e9e4e12f78
fi
# dxil-spirv (MIT) for Shader Model 6 shaders
DXIL_OUT="${DXIL_OUT:-$ROOT/build/dxil-spirv-win}"
bash "$ROOT/third_party/dxil-spirv-proxima/build.sh" "$DXIL_OUT" > /dev/null
python3 "$HERE/patch.py" "$SRC" "$DXH/include" "${DXIL_SPIRV_SRC:-$ROOT/build/dx12-src/dxil-spirv}" "$DXIL_OUT/libdxil-spirv.a"
if [ ! -f "$OUT/build.ninja" ]; then
    # GCC 13 wants <cstdint> where DXVK 1.10 leans on it coming along
    (cd "$SRC" && meson setup --cross-file build-win64.txt --buildtype release -Dcpp_args="-include cstdint" "$OUT" > /dev/null)
fi
ninja -C "$OUT" ${DXVK_NINJA_ARGS} src/dxgi/dxgi.dll src/d3d11/d3d11.dll src/d3d9/d3d9.dll src/d3d10/d3d10core.dll src/d3d12/d3d12.dll
