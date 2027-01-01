# DXVK for Proxima

[DXVK](https://github.com/doitsujin/dxvk) 1.10.3 by Philip Rebohle, Joshua Ashton and contributors,
under the zlib/libpng licence (`LICENSE.dxvk`). This is an altered version: `patch.py` makes the
changes, each marked `// proxima:` in the source, and `proxima.diff` shows them all.

- Features Proxima's Vulkan (SwiftShader, on the CPU) lacks are taken only when the device has them:
  geometry and tessellation shaders, transform feedback, multiple viewports, dual-source blending,
  logic ops, gather with arbitrary offsets. Creating a geometry, hull or domain shader without them
  returns `E_INVALIDARG`.
- Each library is linked at its own base below 4 GB (dxgi 0xC2800000, d3d11 0xC3000000,
  d3d9 0xC3800000, d3d10core 0xC4000000) and stripped.
- The reason Vulkan refuses the device is logged.

`build.sh` clones the tag, runs `patch.py` and builds with mingw-w64 (`build-win64.txt`).

## Proxima's Direct3D 12 (stage 77)

`d3d12/` is Proxima's own `d3d12.dll`, written for Proxima without looking at vkd3d-proton or Wine.
`patch.py` copies it into the DXVK tree (`src/d3d12`) so it can use DXVK's Vulkan back end, its DXBC
compiler and its DXGI swap chain. Linked at 0xC4400000. The D3D12 declarations come from Microsoft's
[DirectX-Headers](https://github.com/microsoft/DirectX-Headers) (MIT, `LICENSE.DirectX-Headers`),
Shader Model 6 shaders go through dxil-spirv (`../dxil-spirv-proxima`).
