# SwiftShader for Proxima OS (Vulkan on the CPU)

Vulkan 1.3 comes from Google's [SwiftShader](https://github.com/google/swiftshader), a CPU
implementation of Vulkan, at commit `391ec386e00f0918de2aff8841419bda24cdbf71`. Shaders are
compiled to x86-64 machine code at run time by its Subzero JIT.

| Part | What it does | License | File here |
|---|---|---|---|
| SwiftShader | Vulkan driver, rasterizer, SPIR-V to machine code | Apache 2.0 | `LICENSE.swiftshader` |
| Subzero | the JIT back end (from the Chromium/PNaCl project) | University of Illinois/NCSA | `LICENSE.subzero` |
| llvm-subzero | the small part of LLVM that Subzero uses | University of Illinois/NCSA | `LICENSE.llvm-subzero` |
| marl | fiber task scheduler that spreads draws and dispatches over cores | Apache 2.0 | `LICENSE.marl` |
| SPIRV-Tools | SPIR-V validator and optimizer | Apache 2.0 | `LICENSE.spirv-tools` |
| SPIRV-Headers | SPIR-V grammar headers | Khronos, MIT style | `LICENSE.spirv-headers` |

The Vulkan headers that programs include come with SwiftShader (`include/vulkan`, Khronos,
Apache 2.0 / MIT).

This folder holds only the build script and our patches. `build.sh` makes a sparse clone of
SwiftShader at the commit (only the five `third_party` folders above) into
`build/swiftshader-src`, applies `patches/*.patch` (again from a clean tree whenever the list of patches changes), and builds the static library
`libvk_swiftshader.a` (plus its helper libraries) with CMake and Ninja against the mlibc and
libc++ sysroot.

```
third_party/mlibc-proxima/build.sh         # the C library
third_party/libcxx-proxima/build.sh        # the C++ library
third_party/swiftshader-proxima/build.sh   # needs git, cmake, ninja, python3, clang 20, lld 20
make                                       # then builds vkdemo.elf and puts it in the image
```

## How it fits Proxima

- No shared libraries and no Vulkan loader: a program links the driver in statically and calls
  `vkCreateInstance` and the rest directly. `vkdemo.elf` is about 11 MB.
- Built as if for Linux (`CMAKE_SYSTEM_NAME=Linux`) but without `__linux__`, with
  `__proxima__` and `__unix__` defined, so the generic POSIX paths in SwiftShader and marl are used.
- JIT memory needs nothing special: Proxima's user pages are executable, and the JIT's memory
  comes from `mmap`.
- marl starts one worker per online core (`sysconf(_SC_NPROCESSORS_ONLN)`).

## Patches

- `0001-proxima-port.patch`: build the LLVM back end only when it is chosen (we use Subzero);
  make `vk_swiftshader` a static library on Proxima; turn off glibc-only bits that mlibc lacks
  (`lseek64`, `mallinfo`, `malloc.h`, `sys/ioctl.h`, `sbrk`, `memfd_create`, `ptrace`);
  let marl use its POSIX page allocator.
- `0002-compute-no-queue-without-barriers.patch`: a compute shader with no barriers runs each
  workgroup in one direct call instead of building a queue of coroutines (one heap block per
  workgroup). 1M-element dispatch on one core: 116 ms to 90 ms under QEMU.
- `0003-faster-compute-jit.patch`: faster compute shaders.
  - `gl_LocalInvocationID` comes from the workgroup size known when the pipeline is made, so no
    run-time vector division (it was 8 `idiv` per 4 lanes): none for 1D, shifts for powers of two.
  - Buffer loads and stores whose offsets are only known at run time take one vector access when
    every lane is active, in bounds and 4 bytes apart (checked at run time), instead of one
    branch and scalar access per lane.
  - A shader with no barriers runs a whole batch of workgroups per call (16 calls per dispatch
    instead of one coroutine start per workgroup), with base groups and 2D/3D dispatches handled.
  - 1M-element dispatch on a real CPU: 14-16 ms to 2.7-4.2 ms on one thread, 2.7-4.0 to
    1.25-1.6 ms on four. Under QEMU on Proxima: 123 to 56 ms on one core, 66-79 to 32-33 ms on four.
- `0004-reactor-mem2reg.patch`: Reactor's optimizer promotes stack variables that live across
  basic blocks (loop counters, values merged after branches) to SSA values with phis, so Subzero
  keeps them in registers. Phis that only feed each other are removed. 1M-element dispatch on a
  real CPU, one thread: 2.6-2.9 to 2.2-2.5 ms. Under QEMU on Proxima: 60 to 46 ms on one core,
  34 to 24 ms on four. Shader compile is 10-20% slower on a real CPU.
- `0005-reactor-constants-once.patch`: each vector constant is loaded once per function, in the
  entry block, and reused (the shader loop used to reload the same constant with movabs + movups
  for every use). While a function is built, x+0, x|0, x^0, x-0, shifts by or of 0, integer
  multiplies by 0 or 1, x&x and lane reads of a constant vector fold away. 1M-element dispatch on
  a real CPU, one thread: 1.73 to 1.33 ms. Under QEMU on Proxima: 39.7 to 16.2 ms on one core,
  14.9 to 6.8 ms on four.
- `0006-reactor-dominator-cse.patch`: Reactor's optimizer computes each pure value (arithmetic,
  compares, casts, lane extracts and inserts, shuffles, selects, SignMask and other side-effect-free
  intrinsics) once where an identical earlier copy dominates it, walking the dominator tree. The
  run-time sequential-offset check of a buffer store now reuses the check of the load of the same
  element before it, and repeated lane extracts go away. Only single-definition variables take part.
  1M-element dispatch on a real CPU, one thread, same session: 1.68-1.77 to 1.18-1.48 ms. Under QEMU
  on Proxima: 15.7-16.0 to 14.8-15.2 ms on one core.
- `0007-reactor-straight-fast-path.patch`: the fast path of a buffer load, math and store runs as
  straight-line code. Subzero lays blocks out by following each block's not-yet-placed successor,
  the true side of a two-way branch first, instead of keeping creation order. Reactor's optimizer
  threads a branch on a condition that an earlier branch already decided: the block is copied for
  the predecessors where the condition is false, so the store's sequential check no longer branches
  again after the load's. It also hoists pure, non-trapping loop-invariant instructions (broadcast
  workgroup size and base) to the loop's preheader, and the check broadcasts lane 0 with one
  shuffle. 1M-element dispatch on a real CPU, same session: one thread 1.56-1.68 to 1.28-1.45 ms,
  four threads 0.74-0.97 to 0.60-0.95 ms. Under QEMU on Proxima: 18.1-18.4 to 16.3-17.1 ms on one
  core; four cores unchanged within noise.
- `0008-spirv-lane-steps.patch`: the shader emitter records, for each integer value, how much it
  grows from one SIMD lane to the next when that is known at build time (compute ids, constants,
  push constants and uniforms, through add, sub, multiply and shift by constants). A buffer index
  such as `gl_GlobalInvocationID.x` then gives a pointer known to be lane-sequential, so loads and
  stores skip the run-time offset check. When the workgroup size is a multiple of the SIMD width the
  active lane mask is passed as a constant, and while the shader is still under that mask an
  access to a buffer without robust bounds checks is a single vector load or store. 1M-element
  dispatch on a real CPU, same session: one thread 1.13-1.40 to 0.82-0.90 ms, four threads
  0.54-0.67 to 0.42-0.52 ms. Under QEMU on Proxima: 16.6-18.3 to 15.7-15.9 ms on one core; four
  cores unchanged within noise.
- `0009-draw-parameters.patch` (stage 75, for DXVK): `shaderDrawParameters`. The vertex stage reads
  BaseVertex (the draw's vertex offset, or first vertex for a draw without indices), BaseInstance
  (its first instance) and DrawIndex (0: each draw of a multi-draw is a draw of its own here).
  Feature structures asked about one at a time start zeroed, so a field the device leaves unset
  reads as unsupported rather than as whatever was on the stack.

## For Windows programs (stage 74)

`build-win.sh` builds the same tree, with the same patches, as `vk_swiftshader.dll` with mingw-w64,
for Windows programs on Proxima, which load it as `vulkan-1.dll` from `/EFI/WIN`. The few places
the source assumes MSVC on Windows are edited by the script, once each, without touching the Linux
build. It builds with `-fno-strict-aliasing`, as Chromium does: SwiftShader reads each structure's
type through `VkBaseOutStructure`, and GCC's strict aliasing could move that read ahead of the write.
