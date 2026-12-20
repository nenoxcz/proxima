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

#endif
