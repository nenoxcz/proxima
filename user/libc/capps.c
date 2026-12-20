// capps.c - checks Sign Hop (stage 44) from outside. Signed as the system
// tool proxima.test.capps (whole disk), it:
//  - starts capp (signed, kept in its own folder) and reads its verdict;
//  - plays an infostealer: copies capp's sealed secret off the disk and
//    tries to open it with its own app key;
//  - starts an unsigned copy of capp (signature block cut off): it runs,
//    kept in /APPS/UNSIGNED with files only;
//  - starts copies with one byte changed in the code, in the app id and in
//    the signature: none of them runs.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../proxima.h"
#include "px_crypto.h"

static int failures;
static void check(int ok, const char* what, long v) {
    printf("CAPPS %s %s (%ld)\n", ok ? "ok  " : "FAIL", what, v);
    if (!ok) failures++;
}

static int contains(const unsigned char* b, long n, const char* w) {
    long m = (long)strlen(w);
    for (long i = 0; i + m <= n; i++) if (!memcmp(b + i, w, (size_t)m)) return 1;
    return 0;
}

static unsigned char* slurp(const char* path, long* n) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    unsigned char* b = malloc(4 << 20);
    *n = b ? (long)fread(b, 1, 4 << 20, f) : 0;
    fclose(f);
    return b;
}

static int spill(const char* path, const unsigned char* b, long n) {
    FILE* f = fopen(path, "wb");
    if (!f) return -1;
    int ok = fwrite(b, 1, (size_t)n, f) == (size_t)n;
    return (fclose(f) == 0 && ok) ? 0 : -1;
}

// Start path, wait for it: 0 it ran and exited, <0 it did not start
static long run(const char* path) {
    px_spawn_t o;
    memset(&o, 0, sizeof o);
    o.caps = 0xFFFF;
    long h = px_h_spawn(path, &o);
    if (h < 0) return h;
    long w = px_h_wait(h, 60000);
    px_h_close(h);
    return w;
}

static int result_is(const char* path, const char* want) {
    char line[64] = "";
    FILE* f = fopen(path, "r");
    if (!f) return 0;
    if (!fgets(line, sizeof line, f)) line[0] = 0;
    fclose(f);
    return !strncmp(line, want, strlen(want));
}

int main(void) {
    px_appinfo_t in;
    check(px_app_info(&in) == 0 && in.is_signed && !strcmp(in.id, "proxima.test.capps") &&
          (in.ent & APP_ENT_FS_ALL), "signed system tool", in.ent);

    // 1. The signed app, in its own folder
    remove("/APPS/proxima.test.capp/RESULT.TXT");
    check(run("/CAPP.ELF") == 0, "capp ran", 0);
    check(result_is("/APPS/proxima.test.capp/RESULT.TXT", "signed 0"), "capp: all its checks passed", 0);

    // 2. Infostealer: the sealed file is readable on the disk, but only
    // capp's key opens it
    long n = 0;
    unsigned char* box = slurp("/APPS/proxima.test.capp/SECRETS/token.sec", &n);
    check(box && n > PX_SEAL_EXTRA, "copy capp's secret file", n);
    if (box && n > PX_SEAL_EXTRA) {
        check(!contains(box, n, "proxima-7f3a9c"), "no plain text in it", 0);
        uint8_t key[32];
        unsigned char* out = malloc((size_t)n);
        check(px_app_key(key, "secret:token") == 0, "own app key for the same name", 0);
        check(out && px_unseal(out, key, "token", 5, box, (size_t)n) != 0, "own key can't open capp's secret", 0);
        free(out);
    }
    free(box);
    char tmp[128];
    check(px_secret_load("token", tmp, sizeof tmp) < 0, "no such secret of its own", 0);

    // 3. Unsigned copy: runs, kept in /APPS/UNSIGNED
    unsigned char* elf = slurp("/CAPP.ELF", &n);
    check(elf && n > 4096, "read capp's program", n);
    if (!elf) { printf("CAPPS done, failures %d\n", failures); return 1; }
    remove("/APPS/UNSIGNED/RESULT.TXT");
    check(spill("/CAPPU.ELF", elf, n - PXSIG_SIZE) == 0, "unsigned copy", 0);
    check(run("/CAPPU.ELF") == 0, "unsigned copy ran", 0);
    check(result_is("/APPS/UNSIGNED/RESULT.TXT", "unsigned 0"), "unsigned: all its checks passed", 0);

    // 4. Changed copies don't run
    long mid = (n - PXSIG_SIZE) / 2;
    elf[mid] ^= 1;
    check(spill("/CAPPT.ELF", elf, n) == 0 && run("/CAPPT.ELF") < 0, "one code byte changed: refused", 0);
    elf[mid] ^= 1;
    pxsig_t* s = (pxsig_t*)(elf + n - PXSIG_SIZE);
    s->id[13] = 'x';                                   // proxima.test.xapp
    check(spill("/CAPPI.ELF", elf, n) == 0 && run("/CAPPI.ELF") < 0, "app id changed: refused", 0);
    s->id[13] = 'c';
    s->ent |= APP_ENT_NET;
    check(spill("/CAPPE.ELF", elf, n) == 0 && run("/CAPPE.ELF") < 0, "entitlement added: refused", 0);
    s->ent &= ~(uint32_t)APP_ENT_NET;
    s->sig[5] ^= 0x40;
    check(spill("/CAPPS2.ELF", elf, n) == 0 && run("/CAPPS2.ELF") < 0, "signature changed: refused", 0);
    s->sig[5] ^= 0x40;
    check(spill("/CAPPOK.ELF", elf, n) == 0 && run("/CAPPOK.ELF") == 0, "unchanged copy still runs", 0);
    free(elf);
    remove("/CAPPU.ELF"); remove("/CAPPT.ELF"); remove("/CAPPI.ELF");
    remove("/CAPPE.ELF"); remove("/CAPPS2.ELF"); remove("/CAPPOK.ELF");

    // 5. Read-only system (stage 45): even a system tool without admin can
    // read programs but not change them, and can't touch the boot files
    check(fopen("/HELLO.ELF", "rb") != NULL, "programs are readable", 0);
    check(fopen("/HELLO.ELF", "wb") == NULL, "a program can't be overwritten", 0);
    check(remove("/HELLO.ELF") != 0, "a program can't be deleted", 0);
    check(rename("/HELLO.ELF", "/HELLO2.ELF") != 0, "a program can't be renamed", 0);
    check(fopen("/KERNEL.ELF", "rb") == NULL, "the kernel can't be read", 0);
    check(remove("/KERNEL.ELF") != 0, "the kernel can't be deleted", 0);
    check(rename("/EFI", "/EFI2") != 0, "the boot folder can't be renamed", 0);
    check(fopen("/EFI/BOOT/BOOTX64.EFI", "wb") == NULL, "the boot loader can't be overwritten", 0);
    check(fopen("/HELLO.ELF", "rb") != NULL, "the program is still there", 0);

    printf("CAPPS done, failures %d\n", failures);
    return failures;
}
