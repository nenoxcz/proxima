// Home folder encryption (stage 54, Vault Hop; fs/fcrypt.c)
//
// Each user with a key has a random 32-byte file key, kept on the disk only
// wrapped by a key made from the login password and the machine key
// (sched/users.c). While that user is logged in, the key is here, and every
// file written inside /HOME/<user>/ is stored encrypted: XChaCha20 with a
// fresh 56-bit random value per saved version (in the directory entry's
// creation-time and access-date fields, the entry's attributes marked
// FCRYPT_MARK) and
// the version's first cluster. Encryption keeps the size, so sizes, offsets
// and mappings are the same as for any file. Reads from the disk are
// decrypted before they reach the file cache or a caller; with nobody
// logged in the files read as noise, and nobody can write into the home.
//
// Stage 58 (Veil Hop): inside the open home, names are stored encrypted
// (fcrypt_name_enc: the same name in the same folder always gives the same
// stored name, so lookups work), and a saved version is sealed
// (FCRYPT_SEALED): its size on the disk is padded (fcrypt_disk_size), the
// padding is keystream like the rest, and its last 64 bytes are the end
// block: 48 encrypted bytes holding the real size (4 bytes little-endian,
// then zeros), then a Poly1305 tag over the encrypted contents and those 48
// bytes. Every read checks the tag before decrypting; a changed file, or one
// under another key, is refused. Lookups and listings show the real size.
// Versions written before stage 58 (only FCRYPT_MARK) still read as before.
//
// Stage 59 (Map Hop): the end block also holds "PXV2" and the version's
// number in the home (8 bytes after the size); the home's map
// (/SYSTEM/<user>.VLT, fcrypt.c) keeps which version each name points at,
// so the login check finds files deleted, swapped or put back from before.
// Stage 58 end blocks (zeros there) still read.
#ifndef PROXIMA_FCRYPT_H
#define PROXIMA_FCRYPT_H
#include <stdint.h>
#include "fatname.h"
#include "fat32.h"

// In fat32_dirent_t.attr: contents encrypted. The FAT spec leaves this bit
// (0x40) unused on disks; the driver keeps attr as it is when it adds an
// entry, renames, sets the other attributes or rewrites a file
#define FCRYPT_MARK 0x40
#define FCRYPT_SEALED 0x80        // stage 58: padded, with the end block (with FCRYPT_MARK)
#define FCRYPT_TAIL 64            // bytes of the end block
#define FCRYPT_NAME_MAX 128       // bytes of a name inside the open home

// There are users with a file key (fat32.c skips everything when 0)
extern int fcrypt_on;
// Stage 58: a home is open, so its paths and listings go through the names
extern int fcrypt_names;
extern int fcrypt_legacy;   // the open home has names stored as they are (before stage 58)

// sched/users.c: the user whose home is /HOME/<name> has a file key;
// the file system is up (accounts load)
int users_home_keyed(const char* name, int len);
void users_fs_ready(void);
// Zero n bytes the compiler may not leave out
void crypto_wipe_bytes(void* p, uint32_t n);

void fcrypt_set_on(int on);
// The logged-in user's key: its files become readable, writes in its home
// encrypted. Lock: the key is wiped, its files drop out of the file cache.
int fcrypt_unlock(const char* home, const uint8_t key[32]);
void fcrypt_lock(void);
int fcrypt_key(uint8_t out[32]);                // a copy of the key now, 1 if any

// What a save to path is: 0 plain, 1 encrypted with the key now, -1 not
// allowed (a home whose user is not logged in)
int fcrypt_path(const char* path);
// A new encrypted version, in pieces (stage 57: a save writes each piece as
// soon as it is encrypted): the version's random value into nonce, a copy of
// the key (wipe it after) and the version known for reading; then each piece
// encrypted from in to out (may be the same memory) at its offset (a multiple of 64)
int fcrypt_begin(uint32_t first, uint32_t disk, uint32_t len, uint8_t nonce[7], uint8_t key[32],
                 uint64_t* gen);   // 0: no key now. Stage 59: the version's number into *gen
void fcrypt_piece(const uint8_t key[32], const uint8_t nonce[7], uint32_t first,
                  const uint8_t* in, uint8_t* out, uint32_t len, uint64_t off);
// Stage 58: sealing. disk_size: the padded size for len (0: too big). The
// tag goes over the encrypted contents in order (mac_add for each piece),
// then seal_tail encrypts the last bytes base..disk (plain contents to len,
// zeros after; base a multiple of the cluster size), fills in the end block
// and finishes the tag.
typedef struct { uint64_t opaque[12]; } fcrypt_mac_t;
uint32_t fcrypt_disk_size(uint32_t len, uint32_t cluster_bytes);
void fcrypt_mac_init(fcrypt_mac_t* m, const uint8_t key[32], const uint8_t nonce[7], uint32_t first);
void fcrypt_mac_add(fcrypt_mac_t* m, const uint8_t* p, uint32_t n);
void fcrypt_seal_tail(fcrypt_mac_t* m, const uint8_t key[32], const uint8_t nonce[7], uint32_t first,
                      uint32_t disk, uint32_t len, uint32_t base, uint8_t* t, uint64_t gen);
// The size to show for a sealed entry (its real size when known)
uint32_t fcrypt_size(uint32_t cluster, uint32_t disk);
// Decrypt the first len bytes of the file at first (as read from the disk)
// if it is a known version: 1 done, 0 not ours, -1 refused (changed)
int fcrypt_open_buf(uint32_t first, uint32_t len, uint8_t* buf);
int fcrypt_open_pages(uint32_t first, uint32_t len, const uint64_t* phys);
// Names: the stored form of name s (len bytes) in folder dir (its first
// cluster) into out (at least 235 bytes), its length or -1; the name a
// stored name s (n bytes) stands for, its length or 0 when it is not one
int fcrypt_name_enc(uint32_t dir, const char* s, int len, char* out);
int fcrypt_name_dec(uint32_t dir, const char* s, int n, char* out, int cap);
// The plain name s in folder dir as the parsed name stored on the disk,
// remembered for the next lookup. 0: not a valid name, or names not open.
int fcrypt_name_stored(uint32_t dir, const char* s, int len, fat_name_t* out);
int fcrypt_name_looks_stored(const char* s, int n);   // the shape of a stored name
// Stage 60: names are stored short (see fcrypt.c); a home with names stored
// the stage 58 way has fcrypt_v1names, and its names are searched that way too
extern int fcrypt_v1names;
int fcrypt_name_stored_v1(uint32_t dir, const char* s, int len, fat_name_t* out);
int fcrypt_name_plain(uint32_t dir, const char* s, int len, fat_name_t* out);  // a name outside the home, cached
// The byte where the hidden part of a tidy path starts (0: not in the open home)
int fcrypt_home_prefix(const char* path);
// fat32.c: the last 64 bytes of the file at first whose size on the disk is disk
int fat32_read_tail(uint32_t first, uint32_t disk, uint8_t out[64]);
// The nonce of directory entry d (1 if it is marked)
int fcrypt_entry_nonce(const fat32_dirent_t* d, uint8_t nonce[7]);
void fcrypt_entry_put(fat32_dirent_t* d, const uint8_t nonce[7]);

// Stage 59 (home map, fcrypt.c): fat32.c tells the open home's map of each
// entry added or rewritten in it (nm: its stored name) and each one that
// goes; core 0's idle loop writes the map while fcrypt_map_due. vault: the
// shell command; map_forget: the map file of a user goes (userdel, a reset key)
extern int fcrypt_map_due;
void fcrypt_map_put(uint32_t dir, const fat_name_t* nm, const fat32_dirent_t* d,
                    const char* path);   // stage 60: path (its last part is the plain name)
void fcrypt_map_drop(uint32_t dir, const fat_name_t* nm);
void fcrypt_map_idle(void);
int fcrypt_vault_cmd(const char* arg);
void fcrypt_map_forget(const char* user);
// fat32.c: nobody holds the file system's lock now
int fat32_lock_free(void);

// Stage 61: other cores share the encryption and the tag of a big save
// (fat32.c): crew_save posts the job (1) or leaves it to the caller (0); then
// wait until the first upto bytes are encrypted and in the tag before each
// piece goes out, and end.
// crew_help: an idle core asked to help (arch/smp.c, interrupts off)
int fcrypt_crew_save(fcrypt_mac_t* m, const uint8_t key[32], const uint8_t nonce[7], uint32_t first,
                     const uint8_t* in, uint8_t* out, uint32_t len);
void fcrypt_crew_wait(fcrypt_mac_t* m, uint32_t upto);
void fcrypt_crew_end(void);
void fcrypt_crew_help(void);
extern uint64_t fcrypt_crew_jobs, fcrypt_crew_chunks;

// The readers of file contents call these in place of fat32's own
uint32_t fcrypt_read_file(uint32_t start_cluster, uint32_t file_size, uint8_t* out);
int fcrypt_read_pages(uint32_t start_cluster, uint32_t file_size, const uint64_t* phys);
// Stage 65 (system files, fcrypt.c): with the machine key from a TPM, files
// outside the homes and /EFI are sealed under a system key and their names
// hidden. fcrypt_path says 2 for them. sys_top: what a top-level name is (1
// EFI, 2 HOME, 3 SYSTEM or APPS, 0 another: hidden); the names under the
// system key; start and migrate: users.c at boot; locked: sealed accounts
// but no key this start
extern int fcrypt_sys;
extern int fcrypt_home_names;   // the open home's names are open (after its login scan)
extern uint32_t fcrypt_sys_files, fcrypt_sys_bad, fcrypt_sys_moved;
int fcrypt_begin2(int st, uint32_t first, uint32_t disk, uint32_t len, uint8_t nonce[7], uint8_t key[32], uint64_t* gen);
int fcrypt_sys_top(const char* s, int n);
int fcrypt_sys_name_stored(uint32_t dir, const char* s, int len, fat_name_t* out);
int fcrypt_sys_name_dec(uint32_t dir, const char* s, int n, char* out, int cap);
void fcrypt_sys_start(void);
void fcrypt_sys_migrate(void);
int fcrypt_sys_locked(void);
uint32_t fat32_root_dir(void);
int fcrypt_sys_version(uint32_t cluster);
uint32_t fat32_read_file_raw(uint32_t start_cluster, uint32_t file_size, uint8_t* out);

#endif
