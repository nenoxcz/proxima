# libc++ for Proxima OS

The C++ standard library comes from the LLVM project, release `llvmorg-20.1.2`:

- [libc++](https://libcxx.llvm.org/) (the standard library: containers, strings, streams, `std::thread`, ...)
- libc++abi (exceptions, RTTI, `new`/`delete`)
- libunwind (stack unwinding for exceptions)

All three are under the Apache License 2.0 with LLVM Exceptions; the license is in `LICENSE.llvm`.
Programs are also linked with LLVM compiler-rt's builtins library (`libclang_rt.builtins`, same license),
taken from the installed clang.

This folder holds only the build script. `build.sh` fetches the three libraries (sparse clone of
llvm-project at the tag) into `build/llvm-src`, configures LLVM's `runtimes` build with CMake against
the mlibc sysroot, and installs static `libc++.a`, `libc++abi.a`, `libunwind.a` and the headers into
`build/sysroot/usr`. Nothing in LLVM's sources is changed.

```
third_party/mlibc-proxima/build.sh    # first: the C library
third_party/libcxx-proxima/build.sh   # needs git, cmake, ninja, clang 20, lld 20
make                                  # then builds cxxtest.elf and puts it in the image
```

## Settings that matter

- Static libraries only; programs are linked with `ld.lld -static`.
- `LIBCXX_EXTRA_SITE_DEFINES=_LIBCPP_PROVIDES_DEFAULT_RUNE_TABLE`: mlibc has no glibc-style
  ctype table, so libc++ uses its own.
- Time zone database off (`std::chrono::tzdb`), tests and benchmarks off.
- Threads use mlibc's pthread, so `std::thread`, `std::mutex`, `std::condition_variable`
  and `thread_local` destructors work.
- `std::thread::hardware_concurrency()` reads the number of online cores
  (`sysconf(_SC_NPROCESSORS_ONLN)`, added to the mlibc port for this).
