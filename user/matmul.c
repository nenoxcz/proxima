// matmul.c - matrix multiply speed: scalar, SSE2, AVX2+FMA on 1..N threads
// (the code is in matmul_core.h, shared with the Linux twin)
#include "proxima.h"

#define MM_NOW_MS() px_uptime_fast()
#define MM_ALLOC(n) px_mem_map(n)
typedef px_thread_t mm_thread_t;
#define MM_START(t, fn, arg) px_thread_start((t), (fn), (arg), 64 * 1024)
#define MM_JOIN(t) px_thread_join(t)
#define MM_NCPU() px_ncpu()
#define MM_LINE(s) px_write(s)
#include "matmul_core.h"

void _start(void) {
    mm_main("proxima");
    px_exit();
}
