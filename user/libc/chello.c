// chello.c - the first Proxima program built on a real C library (mlibc).
// Exercises the parts of libc that lean on the kernel: printf to the
// terminal, malloc/free of small and large blocks, stdio file reading,
// seeking, stat, clocks, nanosleep, and thread-local storage.
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static _Thread_local int tls_counter = 41;

int main(int argc, char** argv) {
    int fails = 0;
#define CHECK(what, ok) do { int ok_ = (ok); printf("CHELLO %s %s\n", ok_ ? "ok" : "FAIL", what); if (!ok_) fails++; } while (0)

    printf("CHELLO hello from mlibc, argc %d, argv[0] %s, pid %d\n", argc, argc > 0 ? argv[0] : "?", (int)getpid());

    // Small and large allocations: large ones come straight from the kernel
    char* small[64];
    int small_ok = 1;
    for (int i = 0; i < 64; i++) {
        small[i] = malloc(24 + i * 8);
        if (!small[i]) small_ok = 0; else memset(small[i], i, 24 + i * 8);
    }
    for (int i = 0; i < 64; i++) {
        if (small[i] && small[i][23] != (char)i) small_ok = 0;
        free(small[i]);
    }
    CHECK("64 small mallocs", small_ok);
    size_t big = 8u << 20;
    unsigned char* b = malloc(big);
    int big_ok = b != NULL;
    if (b) {
        for (size_t o = 0; o < big; o += 4096) b[o] = (unsigned char)(o >> 12);
        for (size_t o = 0; o < big; o += 4096) if (b[o] != (unsigned char)(o >> 12)) big_ok = 0;
        free(b);
    }
    CHECK("8 MB malloc", big_ok);
    void* again = malloc(big);
    CHECK("8 MB malloc after free", again != NULL);
    free(again);

    // stdio on a file
    FILE* f = fopen("HELLO.ELF", "rb");
    CHECK("fopen", f != NULL);
    if (f) {
        unsigned char hdr[4] = {0};
        size_t n = fread(hdr, 1, 4, f);
        CHECK("fread ELF magic", n == 4 && hdr[0] == 0x7F && hdr[1] == 'E' && hdr[2] == 'L' && hdr[3] == 'F');
        fseek(f, 0, SEEK_END);
        long size = ftell(f);
        struct stat st;
        CHECK("fseek/ftell match stat", stat("HELLO.ELF", &st) == 0 && size == (long)st.st_size && size > 0);
        rewind(f);
        int c = fgetc(f);
        CHECK("rewind", c == 0x7F);
        fclose(f);
    }
    FILE* missing = fopen("NOPE.TXT", "rb");
    CHECK("missing file gives ENOENT", missing == NULL && errno == ENOENT);

    // Clocks and sleeping
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    struct timespec nap = {0, 30 * 1000000L};
    nanosleep(&nap, NULL);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    long ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
    CHECK("nanosleep 30 ms", ms >= 25 && ms < 1000);
    time_t now = time(NULL);
    struct tm tmv;
    gmtime_r(&now, &tmv);
    char date[32];
    strftime(date, sizeof date, "%Y-%m-%d %H:%M:%S", &tmv);
    printf("CHELLO time now (UTC) %s\n", date);
    CHECK("year after 2020", tmv.tm_year + 1900 > 2020);

    // Thread-local storage through FS
    tls_counter++;
    CHECK("thread-local variable", tls_counter == 42);

    // Formatting
    char buf[96];
    snprintf(buf, sizeof buf, "%5.2f|%x|%-4s|%lld", 3.14159, 0xBEEF, "ab", -123456789012LL);
    CHECK("snprintf", strcmp(buf, " 3.14|beef|ab  |-123456789012") == 0);
    double d = strtod("2.5e3", NULL);
    CHECK("strtod", d == 2500.0);

    printf("CHELLO failures %d\n", fails);
    return fails ? 1 : 0;
}
