// ccrash.c - a save workload for the power-cut check (tools/crashcheck.py).
// Creates, overwrites, renames, moves and deletes files and folders whose
// contents check themselves: every file of 16 bytes or more starts with
// "PXCK", its length, a seed and a checksum of the rest, so a check after a
// simulated power cut can tell a whole file from one whose entry reached the
// disk before its data. Ends with "CCRASH done N". Run it on a scratch image.
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static unsigned char* buf;
static int fails;

static unsigned body_sum(const unsigned char* p, unsigned n) {
    unsigned h = 2166136261u;
    for (unsigned i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}

static int put(const char* path, unsigned seed, unsigned len) {
    for (unsigned i = 16; i < len; i++) buf[i] = (unsigned char)((i * 2654435761u + seed) >> 13);
    memcpy(buf, "PXCK", 4);
    memcpy(buf + 4, &len, 4);
    memcpy(buf + 8, &seed, 4);
    unsigned s = body_sum(buf + 16, len - 16);
    memcpy(buf + 12, &s, 4);
    FILE* f = fopen(path, "wb");
    if (!f) { printf("CCRASH open %s failed %d\n", path, errno); fails++; return -1; }
    int ok = fwrite(buf, 1, len, f) == len;
    ok &= fclose(f) == 0;
    if (!ok) { printf("CCRASH write %s failed\n", path); fails++; }
    return ok ? 0 : -1;
}

static void chk(const char* what, int ok) {
    if (!ok) { printf("CCRASH FAIL %s errno %d\n", what, errno); fails++; }
}

int main(void) {
    static const unsigned sizes[] = { 16, 600, 4096, 70000, 300000 };
    buf = malloc(400000);
    if (!buf) return 1;
    mkdir("/CKD", 0755);
    mkdir("/CKD/sub", 0755);
    char a[96], b[96];
    for (int r = 0; r < 6; r++) {
        for (int i = 0; i < 5; i++) {
            snprintf(a, sizeof a, "/CKD/F%d.BIN", i);
            put(a, (unsigned)(r * 16 + i), sizes[(i + r) % 5]);      // new, then overwritten
        }
        snprintf(a, sizeof a, "/CKD/Long file name %d.data", r);
        put(a, 100u + r, 4096);
        snprintf(a, sizeof a, "/CKD/Long file name %d.data", r);
        snprintf(b, sizeof b, "/CKD/sub/Moved %d.data", r);
        chk("move", rename(a, b) == 0);
        snprintf(a, sizeof a, "/CKD/T%d", r);
        chk("mkdir", mkdir(a, 0755) == 0);
        snprintf(b, sizeof b, "/CKD/T%d/in.bin", r);
        put(b, 200u + r, 700);
        if (r % 2) {
            chk("unlink in", unlink(b) == 0);
            chk("rmdir", rmdir(a) == 0);
        } else {                                 // a folder moves: its ".." changes
            snprintf(b, sizeof b, "/CKD/sub/Dir %d", r);
            chk("move dir", rename(a, b) == 0);
        }
        snprintf(a, sizeof a, "/CKD/F%d.BIN", r % 5);
        snprintf(b, sizeof b, "/CKD/R%d.BIN", r);
        chk("rename", rename(a, b) == 0);
        if (r >= 2) {
            snprintf(a, sizeof a, "/CKD/R%d.BIN", r - 2);
            chk("unlink", unlink(a) == 0);
            snprintf(a, sizeof a, "/CKD/sub/Moved %d.data", r - 2);
            chk("unlink moved", unlink(a) == 0);
        }
        for (int k = 0; k < 20; k++) {           // a run of small creates
            snprintf(a, sizeof a, "/CKD/S%02d.BIN", k);
            put(a, (unsigned)(1000 + r * 32 + k), 16 + (unsigned)k * 37);
        }
    }
    printf("CCRASH done %d\n", fails);
    return fails != 0;
}
