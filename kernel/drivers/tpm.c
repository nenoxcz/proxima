// tpm.c - Boot Hop (stage 45): a TPM 2.0 behind the TIS interface (locality 0
// at 0xFED40000, as on PCs and QEMU's tpm-tis), just enough to keep the
// machine key sealed: the key leaves the TPM only while PCR 4 (the boot
// loader, as the firmware measured it) and PCR 8 (the key that signed the
// kernel, measured by our loader: boot/bootloader.c) hold what they held
// when the key was sealed.
//
//   tpm_seal:   trial policy session -> PolicyPCR(4, 8) -> its digest;
//               storage primary key (ECC P-256, made again the same from
//               the owner seed on every boot); Create a sealed object with
//               the key as its data and that policy as its only way in
//   tpm_unseal: Load it, policy session, PolicyPCR(4, 8), Unseal
//   tpm_cap:    extend PCR 8 once more, so nothing later in this boot can
//               unseal again
//
// No TPM2 ACPI table, or no answer at the registers: there is no TPM and
// appsig.c keeps the key as before (stage 44). All of it is cold: it runs
// once per boot, on the first app-key call. The command bytes are spelt
// out with the TPM 2.0 Library spec's names, big-endian as the TPM wants.
#include <stdint.h>
#include <stddef.h>
#include "kstring.h"
#include "mm.h"
#include "serial.h"
#include "sched.h"
#include "acpi.h"
#include "random.h"
#include "px_cold.h"
#include "tpm.h"
#include "monocypher.h"

#define TIS_BASE      0xFED40000ULL
#define TIS_ACCESS    0x00
#define TIS_STS       0x18
#define TIS_FIFO      0x24
#define TIS_DIDVID    0xF00
#define ACC_VALID     0x80
#define ACC_ACTIVE    0x20
#define ACC_REQUEST   0x02
#define STS_VALID     0x80
#define STS_READY     0x40
#define STS_GO        0x20
#define STS_AVAIL     0x10

#define ST_NO_SESSIONS 0x8001
#define ST_SESSIONS    0x8002
#define RH_OWNER       0x40000001
#define RH_NULL        0x40000007
#define RS_PW          0x40000009
#define ALG_SHA256     0x000B
#define ALG_AES        0x0006
#define ALG_CFB        0x0043
#define ALG_NULL       0x0010
#define ALG_ECC        0x0023
#define ALG_KEYEDHASH  0x0008
#define ECC_P256       0x0003
#define SE_POLICY      0x01
#define SE_TRIAL       0x03
#define CC_CreatePrimary    0x131
#define CC_Create           0x153
#define CC_Load             0x157
#define CC_Unseal           0x15E
#define CC_FlushContext     0x165
#define CC_StartAuthSession 0x176
#define CC_PolicyPCR        0x17F
#define CC_PCR_Extend       0x182
#define CC_PolicyGetDigest  0x189
#define CC_NV_DefineSpace   0x12A
#define CC_NV_Increment     0x134
#define CC_NV_Read          0x14E
#define CC_NV_ReadPublic    0x169
#define RC_NV_UNINIT        0x14A

extern uint64_t kmain_rsdp_phys(void);

PX_BSS_LATE2 static int tpm_state;     // 0 not looked yet, 1 there, -1 none

PX_SIDE static volatile uint8_t* tis(uint32_t off) {
    return (volatile uint8_t*)(TIS_BASE + HHDM_OFFSET + off);
}

// Up to 5 s by the clock (a sleep can end early, so not by counting).
// Stage 62: with interrupts off (a login or logout typed at the console runs
// in the keyboard interrupt) it spins instead of sleeping: sleeping there
// would put whatever program was interrupted to sleep
PX_LATE2 static int wait_bits_late(uint32_t reg, uint8_t mask, uint8_t want) {
    uint64_t until = sched_now_ms() + 5000, fl;
    __asm__ volatile("pushfq; pop %0" : "=r"(fl));
    for (;;) {
        if ((*tis(reg) & mask) == want) return 1;
        if (sched_now_ms() >= until) return 0;
        if (fl & 0x200) sched_wait_side(1);
        else for (int i = 0; i < 1000; i++) __asm__ volatile("pause");
    }
}
// stage 62: the body is wait_bits_late (.pxl_text); this stub keeps the old size here
PX_SIDE static int wait_bits(uint32_t reg, uint8_t mask, uint8_t want) {
    PX_FILL(243);
    return wait_bits_late(reg, mask, want);
}

PX_SIDE int tpm_ready(void) {
    if (tpm_state) return tpm_state > 0;
    tpm_state = -1;
    if (!acpi_has_table(kmain_rsdp_phys(), PX_STR("TPM2"))) return 0;
    uint32_t id = *(volatile uint32_t*)tis(TIS_DIDVID);
    if (id == 0 || id == 0xFFFFFFFFu || !(*tis(TIS_ACCESS) & ACC_VALID)) return 0;
    *tis(TIS_ACCESS) = ACC_REQUEST;
    if (!wait_bits(TIS_ACCESS, ACC_ACTIVE | ACC_VALID, ACC_ACTIVE | ACC_VALID)) return 0;
    write_serial(PX_STR("[TPM] TPM 2.0 at the TIS registers, id "));
    write_serial_hex(id);
    write_serial(PX_STR("\n"));
    tpm_state = 1;
    return 1;
}

// One command: cmd (size in its header) in, the response in rsp (room).
// Returns the response code, or -1 when the TPM didn't answer.
PX_SIDE static long tpm_cmd(const uint8_t* cmd, uint8_t* rsp, uint32_t room) {
    *tis(TIS_STS) = STS_READY;
    if (!wait_bits(TIS_STS, STS_READY, STS_READY)) {
        write_serial(PX_STR("[TPM] not ready for a command\n"));
        return -1;
    }
    uint32_t n = ((uint32_t)cmd[2] << 24) | ((uint32_t)cmd[3] << 16) | ((uint32_t)cmd[4] << 8) | cmd[5];
    for (uint32_t i = 0; i < n; i++) *tis(TIS_FIFO) = cmd[i];
    *tis(TIS_STS) = STS_GO;
    if (!wait_bits(TIS_STS, STS_VALID | STS_AVAIL, STS_VALID | STS_AVAIL)) {
        write_serial(PX_STR("[TPM] no answer\n"));
        return -1;
    }
    for (uint32_t i = 0; i < 10; i++) rsp[i] = *tis(TIS_FIFO);
    uint32_t m = ((uint32_t)rsp[2] << 24) | ((uint32_t)rsp[3] << 16) | ((uint32_t)rsp[4] << 8) | rsp[5];
    if (m < 10 || m > room) { *tis(TIS_STS) = STS_READY; return -1; }
    for (uint32_t i = 10; i < m; i++) rsp[i] = *tis(TIS_FIFO);
    *tis(TIS_STS) = STS_READY;
    return ((long)rsp[6] << 24) | ((long)rsp[7] << 16) | ((long)rsp[8] << 8) | rsp[9];
}

// --- Building commands -----------------------------------------------------------

typedef struct { uint8_t* b; uint32_t n; } buf_t;

PX_SIDE static void u8(buf_t* w, uint32_t v) { w->b[w->n++] = (uint8_t)v; }
PX_SIDE static void u16(buf_t* w, uint32_t v) { u8(w, v >> 8); u8(w, v); }
PX_SIDE static void u32(buf_t* w, uint32_t v) { u16(w, v >> 16); u16(w, v); }
PX_SIDE static void bytes(buf_t* w, const uint8_t* p, uint32_t n) { memcpy(w->b + w->n, p, n); w->n += n; }
PX_SIDE static void b2(buf_t* w, const uint8_t* p, uint32_t n) { u16(w, n); if (n) bytes(w, p, n); }   // TPM2B
PX_SIDE static void start(buf_t* w, uint32_t tag, uint32_t cc) { w->n = 0; u16(w, tag); u32(w, 0); u32(w, cc); }
PX_SIDE static void finish(buf_t* w) {
    w->b[2] = (uint8_t)(w->n >> 24); w->b[3] = (uint8_t)(w->n >> 16);
    w->b[4] = (uint8_t)(w->n >> 8);  w->b[5] = (uint8_t)w->n;
}
// An authorization area with one session: the empty password, or a policy session
PX_SIDE static void auth(buf_t* w, uint32_t session) {
    u32(w, 9);
    u32(w, session);
    u16(w, 0);        // nonceCaller
    u8(w, 0);         // attributes (the session ends with the command)
    u16(w, 0);        // hmac / password: empty
}
PX_SIDE static uint32_t rd32(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
PX_SIDE static uint32_t rd16(const uint8_t* p) { return ((uint32_t)p[0] << 8) | p[1]; }

// PCR 4 and PCR 8 of the SHA-256 bank
PX_SIDE static void pcr_sel(buf_t* w) {
    u32(w, 1);
    u16(w, ALG_SHA256);
    u8(w, 3);
    u8(w, 0x10); u8(w, 0x01); u8(w, 0x00);
}

#define BUFN 1024
typedef struct { uint8_t c[BUFN], r[BUFN]; } io_t;

PX_SIDE static void flush(io_t* io, uint32_t h) {
    buf_t w = { io->c, 0 };
    start(&w, ST_NO_SESSIONS, CC_FlushContext);
    u32(&w, h);
    finish(&w);
    tpm_cmd(io->c, io->r, BUFN);
}

// The storage primary key under the owner hierarchy: its handle, or 0
PX_SIDE static uint32_t primary(io_t* io) {
    buf_t w = { io->c, 0 };
    start(&w, ST_SESSIONS, CC_CreatePrimary);
    u32(&w, RH_OWNER);
    auth(&w, RS_PW);
    u16(&w, 4); u16(&w, 0); u16(&w, 0);           // inSensitive: no auth, no data
    uint32_t at = w.n;
    u16(&w, 0);                                   // inPublic size, filled in below
    u16(&w, ALG_ECC);
    u16(&w, ALG_SHA256);
    u32(&w, 0x00030472);                          // fixedTPM fixedParent sensitiveDataOrigin userWithAuth noDA restricted decrypt
    u16(&w, 0);                                   // authPolicy
    u16(&w, ALG_AES); u16(&w, 128); u16(&w, ALG_CFB);
    u16(&w, ALG_NULL);                            // scheme
    u16(&w, ECC_P256);
    u16(&w, ALG_NULL);                            // kdf
    u16(&w, 0); u16(&w, 0);                       // unique x, y
    uint32_t len = w.n - at - 2;
    w.b[at] = (uint8_t)(len >> 8); w.b[at + 1] = (uint8_t)len;
    u16(&w, 0);                                   // outsideInfo
    u32(&w, 0);                                   // creationPCR
    finish(&w);
    if (tpm_cmd(io->c, io->r, BUFN) != 0) return 0;
    return rd32(io->r + 10);
}

// A policy session (or a trial one) that has run PolicyPCR(4, 8): its handle, or 0
PX_SIDE static uint32_t pcr_session(io_t* io, int trial) {
    buf_t w = { io->c, 0 };
    start(&w, ST_NO_SESSIONS, CC_StartAuthSession);
    u32(&w, RH_NULL);                             // tpmKey
    u32(&w, RH_NULL);                             // bind
    uint8_t nonce[16];
    random_bytes(nonce, sizeof nonce);
    b2(&w, nonce, sizeof nonce);
    u16(&w, 0);                                   // encryptedSalt
    u8(&w, trial ? SE_TRIAL : SE_POLICY);
    u16(&w, ALG_NULL);                            // symmetric
    u16(&w, ALG_SHA256);                          // authHash
    finish(&w);
    if (tpm_cmd(io->c, io->r, BUFN) != 0) return 0;
    uint32_t s = rd32(io->r + 10);
    start(&w, ST_NO_SESSIONS, CC_PolicyPCR);
    u32(&w, s);
    u16(&w, 0);                                   // pcrDigest: the PCRs as they are now
    pcr_sel(&w);
    finish(&w);
    if (tpm_cmd(io->c, io->r, BUFN) != 0) { flush(io, s); return 0; }
    return s;
}

PX_SIDE int tpm_seal(const uint8_t key[32], uint8_t* blob, uint32_t room, uint32_t* len) {
    if (!tpm_ready()) return -1;
    io_t* io = (io_t*)kmalloc(sizeof *io);
    if (!io) return -1;
    int ret = -1;
    uint8_t policy[32];
    uint32_t s = pcr_session(io, 1), p = 0;
    if (s) {
        buf_t w = { io->c, 0 };
        start(&w, ST_NO_SESSIONS, CC_PolicyGetDigest);
        u32(&w, s);
        finish(&w);
        long rc = tpm_cmd(io->c, io->r, BUFN);
        flush(io, s);
        if (rc == 0 && rd16(io->r + 10) == 32) { memcpy(policy, io->r + 12, 32); p = primary(io); }
    }
    if (p) {
        buf_t w = { io->c, 0 };
        start(&w, ST_SESSIONS, CC_Create);
        u32(&w, p);
        auth(&w, RS_PW);
        u16(&w, 2 + 2 + 32); u16(&w, 0); b2(&w, key, 32);   // inSensitive: the key as data
        uint32_t at = w.n;
        u16(&w, 0);
        u16(&w, ALG_KEYEDHASH);
        u16(&w, ALG_SHA256);
        u32(&w, 0x00000412);                      // fixedTPM fixedParent noDA: only the policy opens it
        b2(&w, policy, 32);
        u16(&w, ALG_NULL);                        // keyedHash scheme
        u16(&w, 0);                               // unique
        uint32_t ln = w.n - at - 2;
        w.b[at] = (uint8_t)(ln >> 8); w.b[at + 1] = (uint8_t)ln;
        u16(&w, 0);
        u32(&w, 0);
        finish(&w);
        if (tpm_cmd(io->c, io->r, BUFN) == 0) {
            // parameterSize, outPrivate (TPM2B), outPublic (TPM2B), ...
            const uint8_t* q = io->r + 14;
            uint32_t a = rd16(q) + 2, b = rd16(q + a) + 2;
            if (a + b <= room) { memcpy(blob, q, a + b); *len = a + b; ret = 0; }
        }
        flush(io, p);
    }
    crypto_wipe(io, sizeof *io);
    kfree(io);
    return ret;
}

PX_SIDE int tpm_unseal(const uint8_t* blob, uint32_t len, uint8_t key[32]) {
    if (!tpm_ready() || len < 4) return -1;
    uint32_t a = rd16(blob) + 2;
    if (a + 2 > len || a + rd16(blob + a) + 2 != len) return -1;
    io_t* io = (io_t*)kmalloc(sizeof *io);
    if (!io) return -1;
    int ret = -1;
    uint32_t p = primary(io), obj = 0;
    if (p) {
        buf_t w = { io->c, 0 };
        start(&w, ST_SESSIONS, CC_Load);
        u32(&w, p);
        auth(&w, RS_PW);
        bytes(&w, blob, len);                     // inPrivate, inPublic
        finish(&w);
        if (tpm_cmd(io->c, io->r, BUFN) == 0) obj = rd32(io->r + 10);
        flush(io, p);
    }
    uint32_t s = obj ? pcr_session(io, 0) : 0;
    if (s) {
        buf_t w = { io->c, 0 };
        start(&w, ST_SESSIONS, CC_Unseal);
        u32(&w, obj);
        auth(&w, s);                              // the session ends with this command
        finish(&w);
        long rc = tpm_cmd(io->c, io->r, BUFN);
        if (rc == 0 && rd16(io->r + 14) == 32) { memcpy(key, io->r + 16, 32); ret = 0; }
        else {
            flush(io, s);
            write_serial(PX_STR("[TPM] unseal refused: the boot chain is not the one the key was sealed to\n"));
        }
    }
    if (obj) flush(io, obj);
    crypto_wipe(io, sizeof *io);
    kfree(io);
    return ret;
}

PX_SIDE void tpm_cap(void) {
    if (!tpm_ready()) return;
    io_t* io = (io_t*)kmalloc(sizeof *io);
    if (!io) return;
    buf_t w = { io->c, 0 };
    start(&w, ST_SESSIONS, CC_PCR_Extend);
    u32(&w, 8);
    auth(&w, RS_PW);
    u32(&w, 1);
    u16(&w, ALG_SHA256);
    for (int i = 0; i < 32; i++) u8(&w, (uint32_t)PX_STR("proxima: machine key released...")[i]);
    finish(&w);
    tpm_cmd(io->c, io->r, BUFN);
    kfree(io);
}

// --- Stage 62: a counter in the TPM's NV memory ------------------------------------
//
// One monotonic counter (TPM_NT_COUNTER) at PX_NV_INDEX: it only ever goes
// up, survives power cuts and disk swaps, and the TPM never lets it go back.
// Writing and reading it takes its auth value (the caller makes it from the
// machine key), so nothing else on this machine can push it on. NO_DA: a
// wrong value never locks the TPM.
#define TPMA_NV_COUNTER_ATTRS 0x02040014u   // NO_DA, AUTHREAD, TPM_NT_COUNTER, AUTHWRITE

// The password session with the index's auth value
PX_LATE2 static void auth_pw(buf_t* w, const uint8_t pw[32]) {
    u32(w, 9 + 32);
    u32(w, RS_PW);
    u16(w, 0);
    u8(w, 0);
    b2(w, pw, 32);
}

// 1: the index is there, 0: not, -1: the TPM did not answer
PX_LATE2 static int nv_there(io_t* io) {
    buf_t w = { io->c, 0 };
    start(&w, ST_NO_SESSIONS, CC_NV_ReadPublic);
    u32(&w, PX_NV_INDEX);
    finish(&w);
    long rc = tpm_cmd(io->c, io->r, BUFN);
    if (rc == 0) return 1;
    if (rc > 0 && (rc & 0x80) && (rc & 0x3F) == 0x0B) return 0;   // TPM_RC_HANDLE: no such index
    return -1;
}

PX_LATE2 static int nv_increment(io_t* io, const uint8_t pw[32]) {
    buf_t w = { io->c, 0 };
    start(&w, ST_SESSIONS, CC_NV_Increment);
    u32(&w, PX_NV_INDEX);
    u32(&w, PX_NV_INDEX);
    auth_pw(&w, pw);
    finish(&w);
    return tpm_cmd(io->c, io->r, BUFN) == 0 ? 0 : -1;
}

// The counter: 0, 1 not counted yet, -1 refused or no answer
PX_LATE2 static int nv_read(io_t* io, const uint8_t pw[32], uint64_t* v) {
    buf_t w = { io->c, 0 };
    start(&w, ST_SESSIONS, CC_NV_Read);
    u32(&w, PX_NV_INDEX);
    u32(&w, PX_NV_INDEX);
    auth_pw(&w, pw);
    u16(&w, 8);
    u16(&w, 0);
    finish(&w);
    long rc = tpm_cmd(io->c, io->r, BUFN);
    if (rc != 0) return (rc & 0xFFF) == RC_NV_UNINIT ? 1 : -1;
    if (rd16(io->r + 14) != 8) return -1;
    uint64_t x = 0;
    for (int i = 0; i < 8; i++) x = (x << 8) | io->r[16 + i];
    *v = x;
    return 0;
}

PX_LATE2 int tpm_counter(const uint8_t pw[32], int op, uint64_t* value) {
    if (!tpm_ready()) return TPMC_NONE;
    io_t* io = (io_t*)kmalloc(sizeof *io);
    if (!io) return TPMC_ERROR;
    int ret = TPMC_ERROR;
    int there = nv_there(io);
    if (there < 0) {
        ret = TPMC_ERROR;
    } else if (!there && op != TPMC_MAKE) {
        ret = TPMC_MISSING;
    } else {
        int ok = 1;
        if (!there) {             // TPMC_MAKE: define it (owner hierarchy, empty password) and count once
            buf_t w = { io->c, 0 };
            start(&w, ST_SESSIONS, CC_NV_DefineSpace);
            u32(&w, RH_OWNER);
            auth(&w, RS_PW);
            b2(&w, pw, 32);                       // the index's auth value
            u16(&w, 4 + 2 + 4 + 2 + 2);           // publicInfo
            u32(&w, PX_NV_INDEX);
            u16(&w, ALG_SHA256);
            u32(&w, TPMA_NV_COUNTER_ATTRS);
            u16(&w, 0);                           // authPolicy
            u16(&w, 8);                           // dataSize
            finish(&w);
            long rc = tpm_cmd(io->c, io->r, BUFN);
            if (rc != 0) {
                write_serial(PX_STRL2("[TPM] counter not made: "));
                write_serial_hex((uint64_t)rc);
                write_serial(PX_STRL2("\n"));
                ok = 0;
            } else if (nv_increment(io, pw)) {
                ok = 0;
            }
        } else if (op == TPMC_BUMP && nv_increment(io, pw)) {
            ok = 0;
        }
        if (ok) {
            int r = nv_read(io, pw, value);
            if (r == 1 && nv_increment(io, pw) == 0) r = nv_read(io, pw, value);   // never counted yet
            ret = r == 0 ? TPMC_OK : TPMC_ERROR;
        }
    }
    crypto_wipe(io, sizeof *io);
    kfree(io);
    return ret;
}

