// TPM 2.0 (stage 45, Boot Hop; drivers/tpm.c): sealing the machine key to
// the boot chain (PCR 4: the loader, PCR 8: the kernel's signer)
#ifndef PROXIMA_TPM_H
#define PROXIMA_TPM_H
#include <stdint.h>

int tpm_ready(void);                                   // 1: a TPM 2.0 answers
// The sealed object for key: outPrivate and outPublic (TPM2Bs) in blob
int tpm_seal(const uint8_t key[32], uint8_t* blob, uint32_t room, uint32_t* len);   // 0, or -1
int tpm_unseal(const uint8_t* blob, uint32_t len, uint8_t key[32]);                  // 0, or -1
void tpm_cap(void);   // extend PCR 8 again: no more unsealing until the next boot

// Stage 62: the homes' counter in the TPM's NV memory (pw: its auth value).
// op TPMC_READ reads it, TPMC_BUMP adds one first, TPMC_MAKE defines it if it
// is not there yet. *value: the count afterwards.
#define PX_NV_INDEX 0x01805850u          // the owner's range (0x01800000-0x01BFFFFF)
#define TPMC_READ 0
#define TPMC_BUMP 1
#define TPMC_MAKE 2
#define TPMC_OK      0
#define TPMC_NONE    1                   // no TPM
#define TPMC_MISSING 2                   // no counter there
#define TPMC_ERROR   3                   // refused (wrong auth value) or no answer
int tpm_counter(const uint8_t pw[32], int op, uint64_t* value);

#endif
