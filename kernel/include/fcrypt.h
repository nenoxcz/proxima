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
#ifndef PROXIMA_FCRYPT_H
#define PROXIMA_FCRYPT_H
#include <stdint.h>
#include "fat32.h"

// In fat32_dirent_t.attr: contents encrypted. The FAT spec leaves this bit
// (0x40) unused on disks; the driver keeps attr as it is when it adds an
// entry, renames, sets the other attributes or rewrites a file
#define FCRYPT_MARK 0x40

// There are users with a file key (fat32.c skips everything when 0)
extern int fcrypt_on;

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
int fcrypt_begin(uint32_t first, uint32_t size, uint8_t nonce[7], uint8_t key[32]);   // 0: no key now
void fcrypt_piece(const uint8_t key[32], const uint8_t nonce[7], uint32_t first,
                  const uint8_t* in, uint8_t* out, uint32_t len, uint64_t off);
// Decrypt buf (bytes off .. off+len of the file at first/size) if that file
// is a known encrypted version; 1 if it was
int fcrypt_known(uint32_t first, uint32_t size, uint8_t* buf, uint32_t len, uint64_t off);
// The nonce of directory entry d (1 if it is marked)
int fcrypt_entry_nonce(const fat32_dirent_t* d, uint8_t nonce[7]);
void fcrypt_entry_put(fat32_dirent_t* d, const uint8_t nonce[7]);

// The readers of file contents call these in place of fat32's own
uint32_t fcrypt_read_file(uint32_t start_cluster, uint32_t file_size, uint8_t* out);
int fcrypt_read_pages(uint32_t start_cluster, uint32_t file_size, const uint64_t* phys);
#endif
