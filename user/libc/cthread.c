// cthread.c - POSIX threads on Proxima through mlibc: pthread_create/join,
// mutexes, condition variables, pthread_once, thread-local storage, and
// malloc from several threads at once.
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define THREADS 4
#define ADDS 50000

static int fails;
#define CHECK(what, ok) do { int ok_ = (ok); printf("CTHREAD %s %s\n", ok_ ? "ok" : "FAIL", what); if (!ok_) fails++; } while (0)

static long now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000L + t.tv_nsec / 1000;
}

// --- mutex counter, join values, TLS, pthread_self ---
static pthread_mutex_t mtx = PTHREAD_MUTEX_INITIALIZER;
static long counter;
static atomic_long acounter;
static _Thread_local long my_index = -1;
static pthread_t selves[THREADS];

static void* adder(void* arg) {
    long i = (long)arg;
    my_index = i;
    selves[i] = pthread_self();
    for (int k = 0; k < ADDS; k++) {
        pthread_mutex_lock(&mtx);
        counter++;
        pthread_mutex_unlock(&mtx);
        atomic_fetch_add(&acounter, 1);
    }
    return (void*)(my_index == i ? i + 100 : -1);   // TLS kept its own value
}

// --- condition variable ping-pong ---
static pthread_mutex_t pm = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t pc = PTHREAD_COND_INITIALIZER;
static int turn, rounds_done;
#define ROUNDS 500

static void* ponger(void* arg) {
    (void)arg;
    for (int r = 0; r < ROUNDS; r++) {
        pthread_mutex_lock(&pm);
        while (turn != 1) pthread_cond_wait(&pc, &pm);
        turn = 0;
        rounds_done++;
        pthread_cond_signal(&pc);
        pthread_mutex_unlock(&pm);
    }
    return NULL;
}

static void* noop(void* a) { return a; }

// --- pthread_once ---
static pthread_once_t once = PTHREAD_ONCE_INIT;
static atomic_int once_runs;
static void once_fn(void) { atomic_fetch_add(&once_runs, 1); }
static void* once_user(void* arg) { (void)arg; pthread_once(&once, once_fn); return NULL; }

// --- malloc from several threads ---
static void* allocator(void* arg) {
    long seed = (long)arg;
    void* keep[64] = {0};
    long bad = 0;
    for (int k = 0; k < 4000; k++) {
        int s = (int)((seed * 1103515245 + k * 12345) & 63);
        if (keep[s]) {
            if (((unsigned char*)keep[s])[0] != (unsigned char)s) bad++;
            free(keep[s]);
        }
        size_t n = 16 + ((k * 37 + seed) % 2000);
        keep[s] = malloc(n);
        if (!keep[s]) { bad++; continue; }
        memset(keep[s], s, n);
    }
    for (int s = 0; s < 64; s++) free(keep[s]);
    return (void*)bad;
}

int main(void) {
    printf("CTHREAD start\n");

    pthread_t t[THREADS];
    long t0 = now_us();
    int created = 1;
    for (long i = 0; i < THREADS; i++)
        if (pthread_create(&t[i], NULL, adder, (void*)i) != 0) created = 0;
    CHECK("create 4 threads", created);
    int join_ok = 1;
    for (long i = 0; i < THREADS; i++) {
        void* rv = NULL;
        if (pthread_join(t[i], &rv) != 0 || (long)rv != i + 100) join_ok = 0;
    }
    long t1 = now_us();
    CHECK("join returns each thread's value (TLS kept)", join_ok);
    CHECK("mutex counter exact", counter == (long)THREADS * ADDS);
    CHECK("atomic counter exact", atomic_load(&acounter) == (long)THREADS * ADDS);
    int distinct = 1;
    for (int i = 0; i < THREADS; i++) {
        if (pthread_equal(selves[i], pthread_self())) distinct = 0;
        for (int j = i + 1; j < THREADS; j++) if (pthread_equal(selves[i], selves[j])) distinct = 0;
    }
    CHECK("pthread_self differs per thread", distinct);
    CHECK("main thread TLS untouched", my_index == -1);
    printf("CTHREAD 4 threads x %d locked adds: %ld us\n", ADDS, t1 - t0);

    pthread_t pt;
    pthread_create(&pt, NULL, ponger, NULL);
    t0 = now_us();
    for (int r = 0; r < ROUNDS; r++) {
        pthread_mutex_lock(&pm);
        turn = 1;
        pthread_cond_signal(&pc);
        while (turn != 0) pthread_cond_wait(&pc, &pm);
        pthread_mutex_unlock(&pm);
    }
    pthread_join(pt, NULL);
    t1 = now_us();
    CHECK("condvar ping-pong 500 rounds", rounds_done == ROUNDS);
    printf("CTHREAD condvar round trip: %ld ns\n", (t1 - t0) * 1000 / ROUNDS);

    pthread_t ot[THREADS];
    for (long i = 0; i < THREADS; i++) pthread_create(&ot[i], NULL, once_user, NULL);
    for (int i = 0; i < THREADS; i++) pthread_join(ot[i], NULL);
    CHECK("pthread_once ran once", atomic_load(&once_runs) == 1);

    pthread_t at[THREADS];
    for (long i = 0; i < THREADS; i++) pthread_create(&at[i], NULL, allocator, (void*)(i + 1));
    long bad = 0;
    for (int i = 0; i < THREADS; i++) { void* rv; pthread_join(at[i], &rv); bad += (long)rv; }
    CHECK("malloc/free from 4 threads at once", bad == 0);

    // Many short threads one after another: thread slots must come back
    int many_ok = 1;
    long tc = 0, tj = 0, worst_c = 0, worst_j = 0;
    for (long i = 0; i < 200; i++) {
        pthread_t x;
        void* rv;
        long a = now_us();
        int e = pthread_create(&x, NULL, noop, (void*)i);
        long b = now_us();
        if (e != 0) { printf("CTHREAD create %ld failed: %d\n", i, e); many_ok = 0; break; }
        if (pthread_join(x, &rv) != 0 || (long)rv != i) many_ok = 0;
        long c = now_us();
        tc += b - a; tj += c - b;
        if (b - a > worst_c) worst_c = b - a;
        if (c - b > worst_j) worst_j = c - b;
    }
    CHECK("200 create+join in a row", many_ok);
    printf("CTHREAD create %ld us (worst %ld), join %ld us (worst %ld)\n", tc / 200, worst_c, tj / 200, worst_j);

    printf("CTHREAD done, failures %d\n", fails);
    return fails;
}
