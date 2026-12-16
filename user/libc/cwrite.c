// cwrite.c - does a program keep computing while another thread writes a
// big file? The file goes to the disk when it is closed (one pass under the
// file system lock). One thread writes a 4 MB file three times while the
// main thread counts. Reports the counting done during the writes compared
// with the same time with no disk work, and checks the file by reading it
// back.
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int fails;
#define CHECK(what, ok) do { int ok_ = (ok); printf("CWRITE %s %s\n", ok_ ? "ok" : "FAIL", what); if (!ok_) fails++; } while (0)

#define SIZE (4u << 20)
#define ROUNDS 3

static long now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000L + t.tv_nsec / 1000;
}

static unsigned char* data;
static atomic_int done;
static long write_us;
static int write_ok = 1;

static long gen_us, put_us, close_us;   // the last write's parts
static int write_file(const char* name, unsigned seed) {
    long t0 = now_us();
    for (unsigned i = 0; i < SIZE / 4; i++) ((unsigned*)data)[i] = i * 2654435761u + seed;
    long t1 = now_us();
    FILE* f = fopen(name, "wb");
    if (!f) return 0;
    size_t n = fwrite(data, 1, SIZE, f);
    long t2 = now_us();
    int ok = fclose(f) == 0 && n == SIZE;
    long t3 = now_us();
    gen_us = t1 - t0; put_us = t2 - t1; close_us = t3 - t2;
    return ok;
}

static void* writer(void* arg) {
    (void)arg;
    long t0 = now_us();
    for (int r = 0; r < ROUNDS; r++) write_ok &= write_file("CWTEST.BIN", 7 + r);
    write_us = now_us() - t0;
    atomic_store(&done, 1);
    return NULL;
}

// mlibc has no unlink for Proxima yet, so call the kernel directly
static long px_unlink(const char* path) {
    long r;
    __asm__ volatile("syscall" : "=a"(r) : "a"(15L), "D"(path) : "rcx", "r11", "memory");
    return r;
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
    data = malloc(SIZE);
    if (!data) { printf("CWRITE no memory\n"); return 1; }
    long a0 = now_us();
    int aok = write_file("CWTEST.BIN", 3);
    long a_us = now_us() - a0;
    CHECK("write alone", aok);
    printf("CWRITE write alone %u KB in %ld us (%ld KB/s)\n", SIZE / 1024, a_us,
           a_us ? (long)(SIZE / 1024) * 1000000L / a_us : 0);
    printf("CWRITE parts: fill %ld us, write calls %ld us, close (to the disk) %ld us\n",
           gen_us, put_us, close_us);
    count_for(20000);                       // warm up
    unsigned long base = count_for(100000); // counts in 100 ms, no disk

    pthread_t t;
    pthread_create(&t, NULL, writer, NULL);
    unsigned long during = 0;
    long t0 = now_us();
    while (!atomic_load(&done)) {
        for (int i = 0; i < 1000; i++) sink += i;
        during++;
    }
    long span = now_us() - t0;
    pthread_join(t, NULL);
    CHECK("writes during counting", write_ok);

    // Read it back: the last round's contents
    FILE* f = fopen("CWTEST.BIN", "rb");
    unsigned char* back = malloc(SIZE + 1);
    size_t got = 0, k;
    while (f && back && (k = fread(back + got, 1, SIZE + 1 - got, f)) > 0) got += k;
    if (f) fclose(f);
    int same = got == SIZE;
    for (unsigned i = 0; same && i < SIZE / 4; i++)
        if (((unsigned*)back)[i] != i * 2654435761u + 7 + ROUNDS - 1) same = 0;
    CHECK("read back matches", same);
    CHECK("remove", px_unlink("CWTEST.BIN") == 0);

    long expect = (long)(base * span / 100000);
    printf("CWRITE wrote %u KB x %d in %ld us (%ld KB/s)\n", SIZE / 1024, ROUNDS, write_us,
           write_us ? (long)(SIZE / 1024) * ROUNDS * 1000000L / write_us : 0);
    printf("CWRITE counting during the writes: %lu of %ld with no writes (%ld%%)\n",
           during, expect, expect ? (long)during * 100 / expect : 0);
    printf("CWRITE failures %d\n", fails);
    return 0;
}
