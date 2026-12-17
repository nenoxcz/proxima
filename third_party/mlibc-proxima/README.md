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
make                                  # then builds the C programs (chello, cthread, cbig, cbench) into the image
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
| `sysdeps/proxima/string-x86_64.c` | written for Proxima: SSE2 memcpy, memmove, memset, memcmp, memchr, strlen, strchr, strcmp |
| `sysdeps/proxima/malloc.cpp` | written for Proxima: malloc and free with a per-thread cache in front of mlibc's slab allocator (small blocks per size class, up to 4 large blocks), handed back when a thread exits |
| `patches/*.patch` | written for Proxima: small changes to mlibc itself, applied by `build.sh` in order |
| `proxima.cross-file`, `build.sh` | written for Proxima |

## Patches to mlibc

| Patch | What it changes |
|---|---|
| `0001-mutex-uncontended-unlock.patch` | A mutex taken with nobody waiting is marked that way, so unlocking it needs no futex wake (system call). |
| `0002-thread-exit-skip-unset-keys.patch` | At thread exit, only keys the thread set are looked at (was 1024 keys × 8 rounds, each under a lock: ~0.4 ms per thread), and the rounds stop once no destructor ran. A key's value is cleared before its destructor runs, as POSIX says. |
| `0003-use-proxima-string-functions.patch` | Leaves mlibc's generic memcpy, memmove, memset, strlen, memcmp, strcmp, memchr and strchr out when `MLIBC_PROXIMA_STRING` is defined (our `meson.build` defines it). |
| `0004-use-proxima-malloc-front-cache.patch` | Leaves mlibc's own malloc and free out when `MLIBC_PROXIMA_MALLOC` is defined, so `malloc.cpp` provides them. realloc, calloc and the rest stay mlibc's. |
| `0005-fgetc-buffer-fast-path.patch` | With `MLIBC_PROXIMA_STDIO`, fgetc and fgetc_unlocked return a byte straight from the read buffer when the last operation was a read and nothing was pushed back with ungetc. |
| `0006-mutex-spin-before-sleep.patch` | When the mutex is held by another thread, re-reads it with `pause` up to 200 times before setting the waiters bit and sleeping on the futex, so a lock held briefly on another core is taken without two system calls. |
| `0007-pthread-trace-check-once.patch` | pthread functions read the `MLIBC_DEBUG_PTHREAD_TRACE` setting once and keep it, instead of looking up the global config twice per call; the trace code is moved out of the fast path. |
| `0008-stdio-large-direct.patch` | stdio reads a request at least a buffer (4 KB) long straight into the caller's memory when the buffer is empty, and writes one straight to the file when nothing is buffered, as glibc does: a 4 MB `fread` was 1024 read calls and two copies. The buffer stays empty, so `ftell` and `fseek` stay right. |
| `0009-mutex-inline-fast-path.patch` | `pthread_mutex_lock` takes a free mutex in place, and `pthread_mutex_unlock` releases a normal mutex with no waiters in place, before falling back to `thread_mutex_lock` / `thread_mutex_unlock`. |
| `frigg/0001-large-block-colour.patch` | In frigg (mlibc's allocator, a meson subproject), large page-aligned blocks start 0 to 14 pages into their 256 KB chunk in turn, so big buffers do not all share one page offset (they did, because the kernel places big maps on 2 MB boundaries, and that made memcpy between two of them about 10x slower in QEMU). `build.sh` resets frigg and applies `patches/frigg/*.patch`. |

`string-x86_64.c` can be checked on Linux: build it with `-DPX_HOST_TEST` (every name gets a
`px_` prefix) and compare against the host's C library. `make test` does this with
`tests/string_test.c`: 200,000 random rounds for the SSE2 versions and, on a host with AVX2,
200,000 more for the AVX2 ones, with every buffer ending right before an unreadable page.
`build/string_test bench` times both.

Programs built for x86-64-v3 or newer (`make CPU=v3`, `CPU=native` on an AVX2 PC) link a
second copy of `string-x86_64.c`, built with `-DPX_AVX2`, ahead of `libc.a`, whose copies are
weak: there memcpy (33 to 511 bytes), memcmp, memchr, strlen and strchr use 32-byte versions,
with no check at run time (the kernel refuses such a program on a CPU without AVX2). The
default `libc.a` keeps exactly the SSE2 code: a startup check with a branch in every call was
tried first, and under QEMU it made cmp's open+read and malloc 256 KB about 5% slower.
On a 2.3 GHz Xeon: memcmp and memchr of 4 KB 117/113 -> 67/62 ns, strlen 4 KB 78 -> 51 ns,
memcpy 256 B 5.8 -> 3.7 ns. memset stays on 16-byte stores (the 32-byte loop measured slower).

## How the port maps things

- fd 0, 1, 2 are the terminal (writes go through `SYS_CONSOLE_WRITE`, reads of fd 0 give end of file).
  mlibc fd N (N ≥ 3) is kernel file N − 3.
- Files open read-only, or write-only from the start or at the end (FAT32 writes are copy-on-write).
- `mmap` of anonymous memory, `munmap` and `mprotect` use `SYS_VM_MAP` / `SYS_VM_UNMAP` / `SYS_VM_PROTECT`.
  Mapping files is not there yet.
- Thread-local storage: `SYS_SET_FS` sets the FS base of the calling thread.
- Clocks: `clock_gettime` reads the kernel's shared time page (TSC at boot, ns per TSC tick, boot time
  in ns since 1970) and the TSC, with no system call; `SYS_CLOCK` is the fallback.
- `sysconf(_SC_NPROCESSORS_ONLN)` asks the kernel for the number of online cores (call 34).
- Not yet: sockets, `dup2`, signals, `fork`/`exec`.
- Threads: `pthread_create` maps a 1 MB stack of 4 KB pages (`PX_VM_SMALL`: reserved, filled on
  first touch) with an unmapped guard page below it, puts a small frame at its top and starts a
  kernel thread (`SYS_THREAD_CREATE`) at `proxima_thread_start`. When the thread ends, the kernel
  gives its stack back (`SYS_THREAD_EXIT` with the stack's address and length). The thread
  control block itself is still kept, as in mlibc.
