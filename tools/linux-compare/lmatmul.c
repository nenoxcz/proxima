// Linux twin of Proxima's matmul.elf, run as /init in QEMU TCG
// (the code is in user/matmul_core.h; only the platform calls differ)
// Build: clang -O2 -static -pthread -Iuser tools/linux-compare/lmatmul.c -o init,
// pack it with mkcpio.py, boot with -cpu max -smp 4 -m 512M as in run.sh.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <pthread.h>
#include <fcntl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/reboot.h>

static long now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000L + t.tv_nsec / 1000000; }
typedef struct { pthread_t id; } mm_thread_t;
static void* trampo(void* a) { void** p = (void**)a; ((void (*)(void*))p[0])(p[1]); free(a); return NULL; }
static void mm_start(mm_thread_t* t, void (*fn)(void*), void* arg) {
    void** p = malloc(2 * sizeof(void*)); p[0] = (void*)fn; p[1] = arg;
    pthread_create(&t->id, NULL, trampo, p);
}
#define MM_NOW_MS() now_ms()
#define MM_ALLOC(n) calloc(1, (n))
#define MM_START(t, fn, arg) mm_start((t), (fn), (arg))
#define MM_JOIN(t) pthread_join((t)->id, NULL)
#define MM_NCPU() sysconf(_SC_NPROCESSORS_ONLN)
#define MM_LINE(s) (fputs((s), stdout), fflush(stdout))
#include "../../user/matmul_core.h"

int main(void) {
    mkdir("/proc", 0755); mount("proc", "/proc", "proc", 0, 0);
    mkdir("/dev", 0755); mount("devtmpfs", "/dev", "devtmpfs", 0, 0);
    int c = open("/dev/console", O_RDWR); if (c >= 0) { dup2(c, 1); dup2(c, 2); }
    mm_main("linux");
    sync();
    reboot(RB_POWER_OFF);
    return 0;
}
