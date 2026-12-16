// cdir.c - folders and long file names through the C library.
// Makes nested folders, files with long, mixed-case and Korean names, lists
// them, renames and moves them, changes the working folder, and checks the
// error codes. Ends with "CDIR failures N". Cleans up after itself, so a
// second run starts from the same state (unless /CDKEEP exists).
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fails;
#define CHECK(what, ok) do { int ok_ = (ok); printf("CDIR %s %s\n", ok_ ? "ok" : "FAIL", what); if (!ok_) fails++; } while (0)

static int put(const char* path, const char* text) {
    FILE* f = fopen(path, "wb");
    if (!f) return -1;
    size_t n = strlen(text);
    int ok = fwrite(text, 1, n, f) == n;
    return (fclose(f) == 0 && ok) ? 0 : -1;
}

static int get_eq(const char* path, const char* text) {
    char b[256];
    FILE* f = fopen(path, "rb");
    if (!f) return 0;
    size_t n = fread(b, 1, sizeof b - 1, f);
    fclose(f);
    b[n] = 0;
    return strcmp(b, text) == 0;
}

// Does the folder list exactly this name (case kept)? Counts entries too.
static int listed(const char* dir, const char* name, int* count) {
    DIR* d = opendir(dir);
    if (!d) return 0;
    int found = 0, n = 0;
    struct dirent* e;
    while ((e = readdir(d))) {
        n++;
        if (strcmp(e->d_name, name) == 0) found = 1;
    }
    closedir(d);
    if (count) *count = n;
    return found;
}

static int is_dir(const char* p) {
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static void cleanup(void) {
    const char* files[] = {
        "/CDT/Sub/Deep/A Long File Name.txt", "/CDT/Sub/Deep/a long file name.TXT",
        "/CDT/한국어 파일.txt", "/CDT/MixedCase.Data", "/CDT/renamed.dat",
        "/CDT/target.txt", "/CDT/source.txt", "/CDT/Moved/inner.txt",
        "/CDT/Moved/Deep/x.bin", "/CDT/Moved/Deep/A Long File Name.txt", "/CDT/Sub/Deep/x.bin", "/CDT/rel.txt",
        "/CDT/many/f00.txt", "/CDT/gone.txt", "/CDT/other.txt", "/CDT/Cdir/f.txt", 0 };
    for (int i = 0; files[i]; i++) remove(files[i]);
    char p[64];
    for (int i = 0; i < 40; i++) { snprintf(p, sizeof p, "/CDT/many/long file number %02d.txt", i); remove(p); }
    const char* dirs[] = { "/CDT/Cdir", "/CDT/Sub/Deep", "/CDT/Moved/Deep", "/CDT/Sub", "/CDT/Moved",
                           "/CDT/many", "/CDT", 0 };
    for (int i = 0; dirs[i]; i++) rmdir(dirs[i]);
}

int main(void) {
    cleanup();

    // folders
    CHECK("mkdir /CDT", mkdir("/CDT", 0755) == 0);
    CHECK("mkdir again gives EEXIST", mkdir("/CDT", 0755) == -1 && errno == EEXIST);
    CHECK("mkdir nested", mkdir("/CDT/Sub", 0755) == 0 && mkdir("/CDT/Sub/Deep", 0755) == 0);
    CHECK("mkdir under missing parent gives ENOENT", mkdir("/CDT/nope/x", 0755) == -1 && errno == ENOENT);
    CHECK("stat says folder", is_dir("/CDT/Sub/Deep"));

    // long, mixed-case and Korean names
    CHECK("create long name", put("/CDT/Sub/Deep/A Long File Name.txt", "long") == 0);
    CHECK("read long name back", get_eq("/CDT/Sub/Deep/A Long File Name.txt", "long"));
    CHECK("other case finds same file", get_eq("/CDT/SUB/deep/a long file name.TXT", "long"));
    CHECK("listing keeps the case", listed("/CDT/Sub/Deep", "A Long File Name.txt", 0));
    CHECK("create Korean name", put("/CDT/한국어 파일.txt", "hangul") == 0);
    CHECK("read Korean name back", get_eq("/CDT/한국어 파일.txt", "hangul"));
    CHECK("listing shows Korean name", listed("/CDT", "한국어 파일.txt", 0));
    CHECK("create MixedCase.Data", put("/CDT/MixedCase.Data", "mixed") == 0);
    CHECK("listing shows MixedCase.Data", listed("/CDT", "MixedCase.Data", 0));
    CHECK("folder listing shows Sub", listed("/CDT", "Sub", 0));

    // many long names: the folder has to grow past one cluster
    mkdir("/CDT/many", 0755);
    int made = 0;
    char p[64];
    for (int i = 0; i < 40; i++) {
        snprintf(p, sizeof p, "/CDT/many/long file number %02d.txt", i);
        if (put(p, p) == 0) made++;
    }
    int cnt = 0;
    int last = listed("/CDT/many", "long file number 39.txt", &cnt);
    CHECK("40 long names made", made == 40);
    CHECK("40 long names listed", last && cnt == 40);
    snprintf(p, sizeof p, "/CDT/many/long file number %02d.txt", 17);
    CHECK("middle long name reads back", get_eq(p, p));

    // rename
    CHECK("rename file", rename("/CDT/MixedCase.Data", "/CDT/renamed.dat") == 0);
    CHECK("old name gone", access("/CDT/MixedCase.Data", F_OK) == -1 && errno == ENOENT);
    CHECK("new name reads", get_eq("/CDT/renamed.dat", "mixed"));
    CHECK("case-only rename", rename("/CDT/renamed.dat", "/CDT/Renamed.DAT") == 0 &&
          listed("/CDT", "Renamed.DAT", 0) && !listed("/CDT", "renamed.dat", 0));
    rename("/CDT/Renamed.DAT", "/CDT/renamed.dat");
    put("/CDT/source.txt", "new");
    put("/CDT/target.txt", "old");
    CHECK("rename replaces a file", rename("/CDT/source.txt", "/CDT/target.txt") == 0 &&
          get_eq("/CDT/target.txt", "new") && access("/CDT/source.txt", F_OK) == -1);

    // move a folder to another parent; its contents come along
    put("/CDT/Sub/Deep/x.bin", "xx");
    mkdir("/CDT/Moved", 0755);
    CHECK("move folder", rename("/CDT/Sub/Deep", "/CDT/Moved/Deep") == 0);
    CHECK("moved contents read", get_eq("/CDT/Moved/Deep/x.bin", "xx") &&
          get_eq("/CDT/Moved/Deep/A Long File Name.txt", "long"));
    CHECK("old place gone", !is_dir("/CDT/Sub/Deep"));
    CHECK("dot-dot points to new parent", put("/CDT/Moved/Deep/../inner.txt", "in") == 0 &&
          get_eq("/CDT/Moved/inner.txt", "in"));
    CHECK("folder into itself refused", rename("/CDT/Moved", "/CDT/Moved/Deep/M") == -1);

    // working folder
    char cwd[256];
    CHECK("chdir", chdir("/CDT/Moved") == 0);
    CHECK("getcwd", getcwd(cwd, sizeof cwd) && strcmp(cwd, "/CDT/Moved") == 0);
    CHECK("relative read", get_eq("inner.txt", "in") && get_eq("Deep/x.bin", "xx"));
    CHECK("relative dot-dot write", put("../rel.txt", "r") == 0 && get_eq("/CDT/rel.txt", "r"));
    CHECK("chdir to a file gives ENOTDIR", chdir("/CDT/rel.txt") == -1 && errno == ENOTDIR);
    chdir("/");

    // the name cache must never answer for what is gone or moved
    struct stat st;
    put("/CDT/gone.txt", "g");
    CHECK("stat before delete", stat("/CDT/gone.txt", &st) == 0 && st.st_size == 1);
    remove("/CDT/gone.txt");
    CHECK("stat after delete gives ENOENT", stat("/CDT/gone.txt", &st) == -1 && errno == ENOENT);
    put("/CDT/other.txt", "o");       // likely takes the freed slot
    CHECK("other file in its slot is not it", stat("/CDT/gone.txt", &st) == -1 && errno == ENOENT &&
          get_eq("/CDT/other.txt", "o"));
    put("/CDT/gone.txt", "back");
    CHECK("made again, found again", get_eq("/CDT/gone.txt", "back"));
    remove("/CDT/gone.txt");
    remove("/CDT/other.txt");
    mkdir("/CDT/Cdir", 0755);
    put("/CDT/Cdir/f.txt", "one");
    CHECK("file in folder", get_eq("/CDT/Cdir/f.txt", "one"));
    remove("/CDT/Cdir/f.txt");
    rmdir("/CDT/Cdir");
    CHECK("removed folder's file gone", stat("/CDT/Cdir/f.txt", &st) == -1);
    mkdir("/CDT/Cdir", 0755);
    CHECK("new folder of same name is empty", stat("/CDT/Cdir/f.txt", &st) == -1 && errno == ENOENT);
    rmdir("/CDT/Cdir");
    CHECK("moved folder's old path gone", stat("/CDT/Sub/Deep/x.bin", &st) == -1 &&
          stat("/CDT/Sub/Deep", &st) == -1);

    // errors and removal
    CHECK("rmdir non-empty gives ENOTEMPTY", rmdir("/CDT/Moved") == -1 && errno == ENOTEMPTY);
    CHECK("unlink folder refused", unlink("/CDT/Moved/Deep") == -1);
    CHECK("open file as folder gives ENOTDIR", opendir("/CDT/rel.txt") == 0 && errno == ENOTDIR);
    CHECK("bad name refused", put("/CDT/a*b.txt", "x") == -1);
    CHECK("remove file", remove("/CDT/rel.txt") == 0 && access("/CDT/rel.txt", F_OK) == -1);
    CHECK("remove empty folder", remove("/CDT/Sub") == 0 && !is_dir("/CDT/Sub"));

    // With /CDKEEP on the disk the files stay, so another tool can check them
    if (access("/CDKEEP", F_OK) != 0) {
        cleanup();
        CHECK("cleanup removed /CDT", access("/CDT", F_OK) == -1);
    }
    CHECK("root still lists HELLO.ELF", listed("/", "HELLO.ELF", 0));
    printf("CDIR failures %d\n", fails);
    return fails != 0;
}
