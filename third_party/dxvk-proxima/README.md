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
