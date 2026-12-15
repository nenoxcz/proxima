// cdisk.c - does a program keep computing while another thread reads a big
// file from the disk? One thread reads VKDEMO.ELF (about 11 MB, not yet in
// the file cache) while the main thread counts. Reports how much counting
// got done during the read compared with the same time with no read, and
// checks the file against a second read that comes from the cache.
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int fails;
#define CHECK(what, ok) do { int ok_ = (ok); printf("CDISK %s %s\n", ok_ ? "ok" : "FAIL", what); if (!ok_) fails++; } while (0)

static long now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000L + t.tv_nsec / 1000;
}

static atomic_int done;
static long read_us;
static size_t got;
static unsigned char* buf;

static size_t read_all(const char* name, unsigned char** out) {
    FILE* f = fopen(name, "rb");
    if (!f) return 0;
    size_t cap = 16u << 20, n = 0, k;
    unsigned char* b = malloc(cap);
    while (b && (k = fread(b + n, 1, cap - n, f)) > 0) n += k;
    fclose(f);
    *out = b;
    return n;
}

static void* reader(void* arg) {
    (void)arg;
    long t0 = now_us();
    got = read_all("VKDEMO.ELF", &buf);
    read_us = now_us() - t0;
    atomic_store(&done, 1);
    return NULL;
}

static volatile unsigned long sink;
static unsigned long count_for(long us) {
    unsigned long n = 0;
    long end = now_us() + us;
    while (now_us() < end) {
        for (int i = 0; i < 1000; i++) sink += i;
        n++;
    }
    return n;
}

int main(void) {
    unsigned char* alone = NULL;
    long a0 = now_us();
    size_t an = read_all("CBIG.ELF", &alone);
    long a_us = now_us() - a0;
    printf("CDISK read alone %lu KB in %ld us (%ld KB/s)\n", (unsigned long)(an / 1024), a_us,
           a_us ? (long)(an / 1024) * 1000000L / a_us : 0);
    free(alone);
    count_for(20000);                       // warm up
    unsigned long base = count_for(100000); // counts in 100 ms, no disk

    pthread_t t;
    pthread_create(&t, NULL, reader, NULL);
    unsigned long during = 0;
    long t0 = now_us();
    while (!atomic_load(&done)) {
        for (int i = 0; i < 1000; i++) sink += i;
        during++;
    }
    long span = now_us() - t0;
    pthread_join(t, NULL);

    CHECK("big file read", got > (1u << 20));
    unsigned char* again = NULL;
    size_t got2 = read_all("VKDEMO.ELF", &again);
    CHECK("second read matches", got2 == got && again && memcmp(buf, again, got) == 0);

    long expect = (long)(base * span / 100000);
    printf("CDISK read %lu KB in %ld us (%ld KB/s)\n", (unsigned long)(got / 1024), read_us,
           read_us ? (long)(got / 1024) * 1000000L / read_us : 0);
    printf("CDISK counting during the read: %lu of %ld with no read (%ld%%)\n",
           during, expect, expect ? (long)during * 100 / expect : 0);
    printf("CDISK failures %d\n", fails);
    return 0;
}
