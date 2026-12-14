# mlibc for Proxima OS

[mlibc](https://github.com/managarm/mlibc) is a portable C library written for hobby
operating systems. It is MIT-licensed; its license is in `LICENSE.mlibc`.

This folder holds only the Proxima port. `build.sh` fetches mlibc at a fixed commit
(`5a167185cda8cb350f1ec04cc5c808141e3f4f1d`) into `build/mlibc-src`, copies
`sysdeps/proxima` into it, adds one line to mlibc's `meson.build` to pick it, and
installs headers, `libc.a` and `crt1.o`/`crti.o`/`crtn.o` into `build/sysroot/usr`.
mlibc downloads its own helper libraries (frigg, freestanding headers) the same way.

```
third_party/mlibc-proxima/build.sh   # needs git, clang 19+, lld, meson, ninja
make                                  # then builds chello.elf and cthread.elf and puts them in the image
```

## What is ours and what is mlibc's

| File | From |
|---|---|
| `sysdeps/proxima/sysdeps.cpp` | written for Proxima: each system function mlibc needs, on Proxima system calls |
| `sysdeps/proxima/include/mlibc/sysdeps.hpp`, `meson.build` | written for Proxima, after the shape of mlibc's `sysdeps/demo` |
| `sysdeps/proxima/thread.cpp` | written for Proxima; the thread start routine follows mlibc's `sysdeps/astral/threading` (MIT) |
| `sysdeps/proxima/entry.cpp` | mlibc's `sysdeps/astral/generic/entry.cpp` (MIT) |
| `sysdeps/proxima/crt-x86_64/crti.S`, `crtn.S` | mlibc's `sysdeps/astral/crt-x86_64` (MIT) |
| `sysdeps/proxima/crt-x86_64/crt1.S` | mlibc's astral `crt1.S`, plus stack alignment |
| `proxima.cross-file`, `build.sh` | written for Proxima |

## How the port maps things

- fd 0, 1, 2 are the terminal (writes go through `SYS_CONSOLE_WRITE`, reads of fd 0 give end of file).
  mlibc fd N (N ≥ 3) is kernel file N − 3.
- Files open read-only, or write-only from the start or at the end (FAT32 writes are copy-on-write).
- `mmap` of anonymous memory, `munmap` and `mprotect` use `SYS_VM_MAP` / `SYS_VM_UNMAP` / `SYS_VM_PROTECT`.
  Mapping files is not there yet.
- Thread-local storage: `SYS_SET_FS` sets the FS base of the calling thread.
- Clocks: `SYS_CLOCK` (real time from the CMOS clock at boot plus the TSC; time since boot from the TSC).
- `sysconf(_SC_NPROCESSORS_ONLN)` asks the kernel for the number of online cores (call 34).
- Not yet: sockets, `dup2`, signals, `fork`/`exec`.
- Threads: `pthread_create` maps a 1 MB stack (reserved, filled on first touch), puts a small
  frame at its top and starts a kernel thread (`SYS_THREAD_CREATE`) at `proxima_thread_start`.
  Like mlibc itself, finished threads' stacks are not given back yet.
