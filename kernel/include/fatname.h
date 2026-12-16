#ifndef PROXIMA_FATNAME_H
#define PROXIMA_FATNAME_H
#include <stdint.h>

// FAT names and paths (fs/fatname.c): pure code, no disk, tested on the
// host (tests/fatname_test.c). Long names are VFAT long file names: UTF-16
// in 13-character entries in front of the 8.3 entry, which carries their
// checksum. Names compare without case for ASCII letters, like Windows.

#define FS_PATH_MAX 256      // bytes of a path, with the NUL
#define FAT_LFN_MAX 255      // UTF-16 units in a long name
#define FAT_NAME_UTF8_MAX 768

typedef struct {
    uint16_t u[FAT_LFN_MAX];   // the name as given (UTF-16)
    int n;                     // its length in units
    uint8_t short11[11];       // its 8.3 form in upper case, when fits83
    uint8_t fits83;            // a valid 8.3 name (in any case)
    uint8_t ntcase;            // 0x08 / 0x10: base / extension all lower case
    uint8_t needs_lfn;         // must be stored with long-name entries
    uint8_t basis[8], blen;    // base of an alias NAME~N (blen 0: not made yet)
    uint8_t bext[3];           // extension of the alias (space padded)
} fat_name_t;

// cwd (absolute, may be NULL or "") and path joined into an absolute path
// with no ".", ".." or empty parts, '/' between parts ("/" for the root).
// Returns its length, -1 when it does not fit in cap.
int fs_path_join(const char* cwd, const char* path, char* out, int cap);
// 1 when path is already what fs_path_join would make of it (and fits)
int fs_path_tidy(const char* path);

// One path part (len bytes of UTF-8). 1 when it can be a file name.
int fat_name_parse(const char* s, int len, fat_name_t* nm);

uint8_t fat_lfn_sum(const uint8_t name11[11]);
int fat_lfn_count(const fat_name_t* nm);   // long-name entries it needs (0 for none)
// Long-name entry seq (1 is the first 13 characters; the last one gets 0x40)
void fat_lfn_entry(uint8_t e[32], const fat_name_t* nm, int seq, uint8_t sum);

// The 8.3 entry name11 is nm's 8.3 form
int fat_name_eq_short(const fat_name_t* nm, const uint8_t name11[11]);

// Matching a name against the long-name entries in front of an 8.3 entry:
// step for each long-name entry, end at the 8.3 entry (or reset on
// anything else). end gives 1 when the long name is nm, 2 when there was a
// long name that is not nm, 0 when there was none.
typedef struct { int next; uint8_t sum, ok, active; } fat_lfn_match_t;
void fat_lfn_match_step(fat_lfn_match_t* m, const uint8_t e[32], const fat_name_t* nm);
int fat_lfn_match_end(fat_lfn_match_t* m, const uint8_t name11[11]);

// Short aliases (NAME~N): N when name11 is an alias of nm's basis, else 0
// Fill basis/bext (parse leaves them for later: only new entries need them)
void fat_name_basis(fat_name_t* nm);
uint32_t fat_alias_num(const fat_name_t* nm, const uint8_t name11[11]);
void fat_alias_make(const fat_name_t* nm, uint32_t num, uint8_t out11[11]);

// Collecting a long name for a listing, the same way as matching
typedef struct { uint16_t u[260]; int next, total; uint8_t sum, active; } fat_lfn_collect_t;
void fat_lfn_collect_step(fat_lfn_collect_t* c, const uint8_t e[32]);
// The name of the 8.3 entry ent as UTF-8 (its long name when the collected
// one belongs to it). Resets c. Returns the length.
int fat_entry_name(fat_lfn_collect_t* c, const uint8_t ent[32], char* out, int cap);

#endif
