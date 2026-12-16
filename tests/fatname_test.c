// Host unit test for kernel/fs/fatname.c (paths, 8.3 forms, long names)
#include <stdio.h>
#include <string.h>
#include "fatname.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void join(const char* cwd, const char* p, const char* want) {
    char out[FS_PATH_MAX];
    int n = fs_path_join(cwd, p, out, sizeof out);
    if (n < 0 || strcmp(out, want) != 0 || (int)strlen(out) != n) {
        printf("FAIL join(%s, %s) = %s, want %s\n", cwd ? cwd : "NULL", p, n < 0 ? "(too long)" : out, want);
        fails++;
    }
}

static int parse(const char* s, fat_name_t* nm) { return fat_name_parse(s, (int)strlen(s), nm); }

static void s11(const char* s, uint8_t out[11]) { memcpy(out, s, 11); }

// Build the entries for a name the way the driver does, then read them back
static void roundtrip(const char* name, const char* alias11) {
    fat_name_t nm;
    CHECK(parse(name, &nm));
    uint8_t sh[11];
    if (alias11) s11(alias11, sh); else memcpy(sh, nm.short11, 11);
    uint8_t ent[21][32];
    int L = fat_lfn_count(&nm);
    uint8_t sum = fat_lfn_sum(sh);
    for (int i = 0; i < L; i++) fat_lfn_entry(ent[i], &nm, L - i, sum);
    memset(ent[L], 0, 32);
    memcpy(ent[L], sh, 11);
    ent[L][12] = nm.needs_lfn ? 0 : nm.ntcase;
    // matching
    fat_lfn_match_t m = { 0 };
    for (int i = 0; i < L; i++) fat_lfn_match_step(&m, ent[i], &nm);
    int r = fat_lfn_match_end(&m, ent[L]);
    CHECK(L == 0 ? r == 0 : r == 1);
    CHECK(r == 1 || fat_name_eq_short(&nm, ent[L]));
    // a different name must not match
    fat_name_t other;
    CHECK(parse("zz-not-this-one.bin", &other));
    m = (fat_lfn_match_t){ 0 };
    for (int i = 0; i < L; i++) fat_lfn_match_step(&m, ent[i], &other);
    CHECK(fat_lfn_match_end(&m, ent[L]) != 1);
    // listing gives the name back
    fat_lfn_collect_t c = { 0 };
    for (int i = 0; i < L; i++) fat_lfn_collect_step(&c, ent[i]);
    char out[FAT_NAME_UTF8_MAX];
    fat_entry_name(&c, ent[L], out, sizeof out);
    if (strcmp(out, name) != 0) { printf("FAIL listing %s gave %s\n", name, out); fails++; }
}

int main(void) {
    join(NULL, "", "/");
    join("/", "a/b", "/a/b");
    join("/x/y", "z", "/x/y/z");
    join("/x/y", "/z", "/z");
    join("/x/y", "..", "/x");
    join("/x/y", "../../..", "/");
    join("/x", "./a//b/./c/..", "/x/a/b");
    join("/", "\\win\\path", "/win/path");
    join("", "hello.elf", "/hello.elf");
    {
        char small[4];
        CHECK(fs_path_join("/", "abcdef", small, sizeof small) < 0);
    }

    fat_name_t nm;
    CHECK(parse("HELLO.ELF", &nm) && nm.fits83 && !nm.needs_lfn && !memcmp(nm.short11, "HELLO   ELF", 11));
    CHECK(parse("hello.elf", &nm) && nm.fits83 && !nm.needs_lfn && nm.ntcase == 0x18);
    CHECK(parse("readme", &nm) && !nm.needs_lfn && nm.ntcase == 0x08 && !memcmp(nm.short11, "README     ", 11));
    CHECK(parse("Hello.txt", &nm) && nm.fits83 && nm.needs_lfn);
    CHECK(parse("a long name.txt", &nm) && !nm.fits83 && nm.needs_lfn && fat_lfn_count(&nm) == 2);
    CHECK(parse("archive.tar.gz", &nm) && !nm.fits83 && (fat_name_basis(&nm), 1) && nm.blen == 8 && !memcmp(nm.basis, "ARCHIVET", 8) &&
          !memcmp(nm.bext, "GZ ", 3));
    CHECK(!parse("bad?name", &nm));
    {
        char big[400];
        for (int i = 0; i < 100; i++) memcpy(big + 3 * i, "\xED\x95\x9C", 3);   // 100 x U+D55C
        CHECK(fat_name_parse(big, 300, &nm) && nm.n == 100);
        memset(big, 'a', 256);
        CHECK(fat_name_parse(big, 255, &nm) && nm.n == 255);
        CHECK(!fat_name_parse(big, 256, &nm));
        CHECK(!fat_name_parse("a\x01b", 3, &nm) && !fat_name_parse("a\x7f", 2, &nm) && !fat_name_parse("a|b", 3, &nm));
        CHECK(parse("README.TXT", &nm) && fat_name_eq_short(&nm, (const uint8_t*)"readme  txt") &&
              fat_name_eq_short(&nm, (const uint8_t*)"README  TXT") && !fat_name_eq_short(&nm, (const uint8_t*)"README  TXX"));
    }
    CHECK(fs_path_tidy("/") && fs_path_tidy("/a/b.txt") && fs_path_tidy("/My Docs/x"));
    CHECK(!fs_path_tidy("a") && !fs_path_tidy("/a/") && !fs_path_tidy("//a") && !fs_path_tidy("/a/./b") &&
          !fs_path_tidy("/a/..") && !fs_path_tidy("/a\\b") && !fs_path_tidy("") && fs_path_tidy("/.x/..y"));
    CHECK(!parse("trailing.", &nm));
    CHECK(!parse("..", &nm));
    CHECK(parse("파일이름.txt", &nm) && nm.n == 8 && nm.needs_lfn);

    // aliases
    CHECK(parse("a long name.txt", &nm));
    uint8_t a[11];
    fat_alias_make(&nm, 1, a);
    CHECK(!memcmp(a, "ALONGN~1TXT", 11));
    CHECK(fat_alias_num(&nm, a) == 1);
    fat_alias_make(&nm, 12, a);
    CHECK(!memcmp(a, "ALONG~12TXT", 11));
    CHECK(fat_alias_num(&nm, a) == 12);
    uint8_t x[11];
    s11("ALONGN~1TXT", x);
    fat_name_t nm2;
    CHECK(parse("alongnest.txt", &nm2));
    CHECK(fat_alias_num(&nm2, x) == 1);       // same basis, so it takes a number
    s11("OTHER~1 TXT", x);
    CHECK(fat_alias_num(&nm, x) == 0);

    roundtrip("hello.elf", NULL);
    roundtrip("HELLO.ELF", NULL);
    roundtrip("Hello.txt", NULL);
    roundtrip("a long name.txt", "ALONGN~1TXT");
    roundtrip("exactly13char", "EXACTL~1   ");
    roundtrip("파일이름.txt", "____~1  TXT");
    roundtrip("emoji \xF0\x9F\x98\x80 name", "EMOJI_~1   ");
    {
        char longn[256];
        memset(longn, 'k', 255);
        longn[255] = 0;
        roundtrip(longn, "KKKKKK~1   ");
    }

    if (fails) { printf("fatname: %d failures\n", fails); return 1; }
    printf("fatname: all tests passed\n");
    return 0;
}
