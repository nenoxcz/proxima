// capp.c - an ordinary app for the Sign Hop test (stage 44). tools/apps.txt
// signs it as proxima.test.capp with fs-read and fs-write only, so the kernel
// keeps it in /APPS/proxima.test.capp. It checks what it can and can't reach,
// that its app keys are its own, and that a secret it keeps comes back.
// capps starts it (signed, then as an unsigned copy) and reads the verdict
// it leaves in its folder: RESULT.TXT.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../proxima.h"
#include "px_crypto.h"

static int failures;
static void check(int ok, const char* what, long v) {
    printf("CAPP %s %s (%ld)\n", ok ? "ok  " : "FAIL", what, v);
    if (!ok) failures++;
}

static int can_open(const char* path, const char* mode) {
    FILE* f = fopen(path, mode);
    if (!f) return 0;
    fclose(f);
    return 1;
}

static const char token[] = "session=proxima-7f3a9c; browser cookie for the test";

int main(void) {
    px_appinfo_t in;
    check(px_app_info(&in) == 0, "who am I", 0);
    long caps = (px_whoami() >> 32) & 0x3F;
    char cwd[128] = "";
    getcwd(cwd, sizeof cwd);

    if (!in.is_signed) {
        // An unsigned copy: kept in /APPS/UNSIGNED with files only, and (stage 72) starting
        // programs that are inside its own folder
        check(!strcmp(in.home, "/APPS/UNSIGNED"), "unsigned: folder /APPS/UNSIGNED", 0);
        check(!strcasecmp(cwd, in.home), "unsigned: starts in it", 0);
        check(caps == 7, "unsigned: only read and write files, start its own programs", caps);
        check(!can_open("/CMP.ELF", "rb"), "unsigned: no files outside its folder", 0);
        check(!can_open("/APPS/proxima.test.capp/note.txt", "rb"), "unsigned: not the signed app's folder", 0);
        uint8_t k[32];
        check(px_app_key(k, "a") != 0, "unsigned: no app key", 0);
        check(px_secret_store("token", token, sizeof token) != 0, "unsigned: no secrets", 0);
        FILE* r = fopen("RESULT.TXT", "w");
        if (r) { fprintf(r, "unsigned %d\n", failures); fclose(r); }
        printf("CAPP unsigned done, failures %d\n", failures);
        return failures;
    }

    check(!strcmp(in.id, "proxima.test.capp"), "app id", 0);
    check(in.ent == (APP_ENT_FS_READ | APP_ENT_FS_WRITE), "entitlements: files only", in.ent);
    // root's run: /APPS/<id>; a user's (stage 53): /HOME/<user>/APPS/<id>
    size_t hl = strlen(in.home), tl = strlen("/APPS/proxima.test.capp");
    check(hl >= tl && !strcmp(in.home + hl - tl, "/APPS/proxima.test.capp")
          && (hl == tl || (hl > tl + 6 && !strncasecmp(in.home, "/HOME/", 6)
                           && !memchr(in.home + 6, '/', hl - tl - 6))), "own folder", 0);
    check(!strcasecmp(cwd, in.home), "starts in it", 0);
    check(caps == 3, "abilities cut to its entitlements", caps);

    // Its folder is its own; nothing else is reachable
    FILE* f = fopen("note.txt", "w");
    check(f != NULL, "write in own folder", 0);
    if (f) { fputs("hello from capp\n", f); fclose(f); }
    check(can_open("note.txt", "rb"), "read it back", 0);
    check(!can_open("/CMP.ELF", "rb"), "no program files outside", 0);
    check(!can_open("/APPS/proxima.test.capps/peek.txt", "w"), "no other app's folder", 0);
    check(!can_open("../proxima.test.capps/peek.txt", "w"), "no way out with ..", 0);

    // App keys: the same for the same context, different for another
    uint8_t k1[32], k2[32], k3[32], z[32] = {0};
    check(px_app_key(k1, "a") == 0 && px_app_key(k2, "a") == 0 && px_app_key(k3, "b") == 0, "app keys", 0);
    check(px_equal(k1, k2, 32) == 0 && px_equal(k1, k3, 32) != 0 && px_equal(k1, z, 32) != 0,
          "same context same key, other context other key", 0);

    // A secret kept sealed in its folder; a second run finds the first one's
    char got[128];
    long n = px_secret_load("token", got, sizeof got);
    if (n < 0) {
        check(px_secret_store("token", token, sizeof token) == 0, "keep a secret", 0);
        n = px_secret_load("token", got, sizeof got);
        check(n == (long)sizeof token && !memcmp(got, token, sizeof token), "read the secret back", n);
    } else {
        check(n == (long)sizeof token && !memcmp(got, token, sizeof token), "secret from an earlier run", n);
    }
    check(px_secret_load("other", got, sizeof got) < 0, "no secret that was never kept", 0);

    FILE* r = fopen("RESULT.TXT", "w");
    if (r) { fprintf(r, "signed %d\n", failures); fclose(r); }
    printf("CAPP done, failures %d\n", failures);
    return failures;
}
