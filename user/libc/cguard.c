// cguard.c - checks the stage 41 hardware defences from a program's side.
// W^X: memory is never writable and runnable at once; code made at run time
// (a JIT) is written first, then switched to runnable. ASLR: prints where
// the stack, the heap and mmap memory landed, so two runs can be compared.
// The last check runs bytes from a data page on purpose: the kernel must
// stop the program there ("User program fault").
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <stdint.h>
#include <sys/mman.h>

static int failures;
static void check(int ok, const char* what) {
    printf("GUARD %s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) failures++;
}

int main(void) {
    // 1. write and run together: refused
    void* wx = mmap(0, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    check(wx == MAP_FAILED, "mmap write+run refused");

    // 2. JIT path: write, then switch to runnable, then call
    unsigned char* code = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    check(code != MAP_FAILED, "mmap write");
    if (code != MAP_FAILED) {
        static const unsigned char ret42[] = {0xb8, 42, 0, 0, 0, 0xc3};   // mov eax, 42; ret
        memcpy(code, ret42, sizeof ret42);
        check(mprotect(code, 4096, PROT_READ | PROT_WRITE | PROT_EXEC) != 0, "mprotect write+run refused");
        check(mprotect(code, 4096, PROT_READ | PROT_EXEC) == 0, "mprotect to run");
        int (*fn)(void) = (int (*)(void))code;
        check(fn() == 42, "run written code");
        check(mprotect(code, 4096, PROT_READ | PROT_WRITE) == 0, "mprotect back to write");
        code[1] = 7;
        check(mprotect(code, 4096, PROT_READ | PROT_EXEC) == 0 && fn() == 7, "rewrite and run again");
    }

    // 3. where things landed (ASLR)
    int local = 0;
    void* heap = malloc(64);
    void* big = mmap(0, 1 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    printf("GUARD where stack %p heap %p mmap %p code %p\n", (void*)&local, heap, big, (void*)&main);
    free(heap);

    printf("GUARD done, failures %d\n", failures);

    // 4. data is not code: this must stop the program
    unsigned char* data = malloc(64);
    data[0] = 0xc3;   // ret
    printf("GUARD running a data page next, the program should be stopped\n");
    fflush(stdout);
    ((void (*)(void))data)();
    printf("GUARD FAIL data page ran\n");
    return 1;
}
