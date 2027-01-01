# dxil-spirv for Proxima

[dxil-spirv](https://github.com/HansKristian-Work/dxil-spirv) by Hans-Kristian Arntzen (MIT,
`LICENSE.dxil-spirv`) turns Shader Model 6 (DXIL) shaders into SPIR-V for Proxima's Direct3D 12.
`build.sh` clones a fixed commit and builds its library with mingw-w64, from the source list in its
own `meson.build`. It carries bc-decoder by Baldur Karlsson (MIT, `LICENSE.bc-decoder`), glslang's
SPIR-V builder (BSD-3-Clause, `LICENSE.glslang-spvbuilder`) and SPIRV-Headers (Khronos, MIT-style,
`LICENSE.spirv-headers`). Its DXBC path through dxbc-spirv is left out (`dxbc_stub.cpp`), since DXVK
compiles DXBC shaders. The source is not changed.
