// Stage 69 (Throw Hop): x64 stack unwinding and exception dispatch for the
// Windows layer, written for Proxima from the documented formats (Microsoft's
// "x64 exception handling" pages: RUNTIME_FUNCTION, UNWIND_INFO, UNWIND_CODE,
// the language handler and DISPATCHER_CONTEXT conventions). Included by
// kernel32.c.
//
// Our own DLLs are built without unwind tables, so every walk starts from the
// caller of the function that raises (an asm entry saves the caller's
// registers) and stops at the first frame that has no table: the C runtime's
// start code, a thread's start. msvcrt registers one hook: the return address
// of its catch-block call, where a walk jumps from a running catch block to
// the function the catch belongs to (see eh.c).

#include "pxeh.h"

// the compiler copies contexts with these (kernel32 has no C library)
void* memcpy(void* d, const void* s, size_t n) { pxw_memcpy(d, s, n); return d; }
void* memset(void* d, int c, size_t n) { pxw_memset(d, c, n); return d; }

// --- Saving and restoring all registers ------------------------------------------------
// RtlCaptureContext(ctx): the caller's registers, Rip = where it returns
__asm__(
    ".text\n.globl RtlCaptureContext\nRtlCaptureContext:\n"
    "pushfq\n"
    "movq %rax, 0x78(%rcx)\n movq %rcx, 0x80(%rcx)\n movq %rdx, 0x88(%rcx)\n movq %rbx, 0x90(%rcx)\n"
    "leaq 16(%rsp), %rax\n movq %rax, 0x98(%rcx)\n"
    "movq %rbp, 0xA0(%rcx)\n movq %rsi, 0xA8(%rcx)\n movq %rdi, 0xB0(%rcx)\n"
    "movq %r8, 0xB8(%rcx)\n movq %r9, 0xC0(%rcx)\n movq %r10, 0xC8(%rcx)\n movq %r11, 0xD0(%rcx)\n"
    "movq %r12, 0xD8(%rcx)\n movq %r13, 0xE0(%rcx)\n movq %r14, 0xE8(%rcx)\n movq %r15, 0xF0(%rcx)\n"
    "movq 8(%rsp), %rax\n movq %rax, 0xF8(%rcx)\n"
    "popq %rax\n movl %eax, 0x44(%rcx)\n"
    "movw %cs, 0x38(%rcx)\n movw %ds, 0x3A(%rcx)\n movw %es, 0x3C(%rcx)\n movw %fs, 0x3E(%rcx)\n"
    "movw %gs, 0x40(%rcx)\n movw %ss, 0x42(%rcx)\n"
    "stmxcsr 0x34(%rcx)\n stmxcsr 0x118(%rcx)\n fnstcw 0x100(%rcx)\n"
    "movdqu %xmm0, 0x1A0(%rcx)\n movdqu %xmm1, 0x1B0(%rcx)\n movdqu %xmm2, 0x1C0(%rcx)\n movdqu %xmm3, 0x1D0(%rcx)\n"
    "movdqu %xmm4, 0x1E0(%rcx)\n movdqu %xmm5, 0x1F0(%rcx)\n movdqu %xmm6, 0x200(%rcx)\n movdqu %xmm7, 0x210(%rcx)\n"
    "movdqu %xmm8, 0x220(%rcx)\n movdqu %xmm9, 0x230(%rcx)\n movdqu %xmm10, 0x240(%rcx)\n movdqu %xmm11, 0x250(%rcx)\n"
    "movdqu %xmm12, 0x260(%rcx)\n movdqu %xmm13, 0x270(%rcx)\n movdqu %xmm14, 0x280(%rcx)\n movdqu %xmm15, 0x290(%rcx)\n"
    "movl $0x10000F, 0x30(%rcx)\n"
    "movq 0x78(%rcx), %rax\n"
    "ret\n");
EXPORT void RtlCaptureContext(void* ctx);

// RtlRestoreContext(ctx, rec): go on there (does not return). The new Rip,
// flags and R11 go just below the new stack top, then everything is loaded.
__asm__(
    ".text\n.globl RtlRestoreContext\nRtlRestoreContext:\n"
    "movq %rcx, %r11\n"
    "ldmxcsr 0x34(%r11)\n"
    "movdqu 0x1A0(%r11), %xmm0\n movdqu 0x1B0(%r11), %xmm1\n movdqu 0x1C0(%r11), %xmm2\n movdqu 0x1D0(%r11), %xmm3\n"
    "movdqu 0x1E0(%r11), %xmm4\n movdqu 0x1F0(%r11), %xmm5\n movdqu 0x200(%r11), %xmm6\n movdqu 0x210(%r11), %xmm7\n"
    "movdqu 0x220(%r11), %xmm8\n movdqu 0x230(%r11), %xmm9\n movdqu 0x240(%r11), %xmm10\n movdqu 0x250(%r11), %xmm11\n"
    "movdqu 0x260(%r11), %xmm12\n movdqu 0x270(%r11), %xmm13\n movdqu 0x280(%r11), %xmm14\n movdqu 0x290(%r11), %xmm15\n"
    "movq 0x98(%r11), %rax\n subq $24, %rax\n"
    "movq 0xF8(%r11), %rdx\n movq %rdx, 16(%rax)\n"
    "movl 0x44(%r11), %edx\n andl $0xFFFFFBFF, %edx\n movq %rdx, 8(%rax)\n"      // DF clear
    "movq 0xD0(%r11), %rdx\n movq %rdx, (%rax)\n"
    "movq %rax, %rsp\n"
    "movq 0x78(%r11), %rax\n movq 0x80(%r11), %rcx\n movq 0x88(%r11), %rdx\n movq 0x90(%r11), %rbx\n"
    "movq 0xA0(%r11), %rbp\n movq 0xA8(%r11), %rsi\n movq 0xB0(%r11), %rdi\n"
    "movq 0xB8(%r11), %r8\n movq 0xC0(%r11), %r9\n movq 0xC8(%r11), %r10\n"
    "movq 0xD8(%r11), %r12\n movq 0xE0(%r11), %r13\n movq 0xE8(%r11), %r14\n movq 0xF0(%r11), %r15\n"
    "popq %r11\n popfq\n ret\n");
EXPORT __attribute__((noreturn)) void RtlRestoreContext(void* ctx, void* rec);

// --- Function tables -------------------------------------------------------------------
static const pxwin_mod_t* mod_at(uint64_t a);
typedef struct { uint64_t base, len; px_rf_t* tab; DWORD n; } px_dyntab_t;
static px_dyntab_t dyntab[32];
static volatile int32_t dyn_lock;

static const uint8_t* pe_dir(uint64_t base, int idx, uint32_t* size) {
    const uint8_t* b = (const uint8_t*)base;
    if (b[0] != 'M' || b[1] != 'Z') return NULL;
    const uint8_t* opt = b + *(const uint32_t*)(b + 0x3C) + 24;
    if (*(const uint16_t*)opt != 0x20B) return NULL;                  // PE32+
    if ((uint32_t)idx >= *(const uint32_t*)(opt + 108)) return NULL;
    uint32_t rva = *(const uint32_t*)(opt + 112 + 8 * idx);
    *size = *(const uint32_t*)(opt + 116 + 8 * idx);
    return rva && *size ? b + rva : NULL;
}
static px_rf_t* rf_search(px_rf_t* t, DWORD n, uint32_t rva) {
    DWORD lo = 0, hi = n;
    while (lo < hi) {
        DWORD mid = (lo + hi) / 2;
        if (rva < t[mid].Begin) hi = mid;
        else if (rva >= t[mid].End) lo = mid + 1;
        else return &t[mid];
    }
    return NULL;
}
// 0: no module with a table here (the end of what can be walked), 1: found or a leaf
static int rf_find(uint64_t pc, uint64_t* base, px_rf_t** out) {
    *out = NULL;
    const pxwin_mod_t* m = mod_at(pc);
    if (m) {
        uint32_t sz;
        px_rf_t* t = (px_rf_t*)pe_dir(m->base, 3, &sz);
        *base = m->base;
        if (!t) return 0;
        px_rf_t* f = rf_search(t, sz / sizeof(px_rf_t), (uint32_t)(pc - m->base));
        if (f && (f->Unwind & 1)) f = (px_rf_t*)(m->base + (f->Unwind & ~1u));   // an indirect entry
        *out = f;
        return 1;
    }
    for (int i = 0; i < 32; i++) {
        px_dyntab_t* d = &dyntab[i];
        if (d->tab && pc >= d->base && pc - d->base < d->len) {
            *base = d->base;
            *out = rf_search(d->tab, d->n, (uint32_t)(pc - d->base));
            return 1;
        }
    }
    *base = 0;
    return 0;
}
EXPORT void* RtlLookupFunctionEntry(ULONG64 pc, ULONG64* base, void* hist) {
    (void)hist;
    px_rf_t* f; uint64_t b;
    rf_find(pc, &b, &f);
    if (base) *base = f ? b : 0;
    return f;
}
// Tables a program made for code it wrote (a JIT). The table is sorted, as Windows asks.
EXPORT BOOL RtlAddFunctionTable(void* tab, DWORD n, ULONG64 base) {
    if (!tab || !n) return FALSE;
    px_rf_t* t = (px_rf_t*)tab;
    uint64_t len = 0;
    for (DWORD i = 0; i < n; i++) if (t[i].End > len) len = t[i].End;
    while (__atomic_exchange_n(&dyn_lock, 1, __ATOMIC_ACQUIRE)) q0(PX_YIELD);
    BOOL ok = FALSE;
    for (int i = 0; i < 32 && !ok; i++)
        if (!dyntab[i].tab) { dyntab[i] = (px_dyntab_t){ base, len, t, n }; ok = TRUE; }
    __atomic_store_n(&dyn_lock, 0, __ATOMIC_RELEASE);
    return ok;
}
EXPORT BOOL RtlDeleteFunctionTable(void* tab) {
    while (__atomic_exchange_n(&dyn_lock, 1, __ATOMIC_ACQUIRE)) q0(PX_YIELD);
    BOOL ok = FALSE;
    for (int i = 0; i < 32; i++) if (dyntab[i].tab == tab) { dyntab[i].tab = NULL; ok = TRUE; }
    __atomic_store_n(&dyn_lock, 0, __ATOMIC_RELEASE);
    return ok;
}

// --- One frame back ---------------------------------------------------------------------
// The registers as the caller had them, from the function's unwind codes. Returns
// its language handler (if HandlerType asks for that kind and pc is past the prolog).
static uint64_t rd64(uint64_t a) { return *(const uint64_t*)a; }
EXPORT void* RtlVirtualUnwind(ULONG ht, ULONG64 base, ULONG64 pc, void* fe_, void* ctx_, void** hdata, ULONG64* frame, void* ptrs) {
    (void)ptrs;
    px_ctx_t* c = (px_ctx_t*)ctx_;
    px_rf_t* fe = (px_rf_t*)fe_;
    if (hdata) *hdata = NULL;
    if (!fe) {                                                  // a leaf: only the return address
        if (frame) *frame = c->CX_RSP;
        c->Rip = rd64(c->CX_RSP);
        c->CX_RSP += 8;
        return NULL;
    }
    uint64_t off = pc - base - fe->Begin;
    void* handler = NULL;
    int first = 1, machframe = 0;
    for (int chain = 0; chain < 32; chain++) {
        const uint8_t* ui = (const uint8_t*)(base + fe->Unwind);
        int ver = ui[0] & 7, flags = ui[0] >> 3, prolog = ui[1], ncodes = ui[2];
        int freg = ui[3] & 15, foff = ui[3] >> 4;
        const uint16_t* code = (const uint16_t*)(ui + 4);
        int in_prolog = first && off < (uint64_t)prolog;
        if (first) {
            // the establisher frame: the frame register once it is set, else the stack pointer
            uint64_t est = c->CX_RSP;
            if (freg) {
                int fp_set = !in_prolog;
                for (int i = 0; i < ncodes && !fp_set; i++) {
                    int op = (code[i] >> 8) & 15;
                    if (op == 3 && (code[i] & 0xFF) <= off) fp_set = 1;
                }
                if (fp_set) est = c->Gpr[freg] - 16 * (uint64_t)foff;
            }
            if (frame) *frame = est;
            if (freg && est != c->CX_RSP && !in_prolog) c->CX_RSP = est;   // locals past an alloca
            if (!in_prolog && (flags & ht & (UNW_EHANDLER | UNW_UHANDLER)) && !(flags & UNW_CHAININFO)) {
                const uint32_t* h = (const uint32_t*)(code + ((ncodes + 1) & ~1));
                handler = (void*)(base + h[0]);
                if (hdata) *hdata = (void*)(h + 1);
            }
        }
        for (int i = 0; i < ncodes; ) {
            int at = code[i] & 0xFF, op = (code[i] >> 8) & 15, info = code[i] >> 12;
            int slots = 1;
            switch (op) {
            case 1: slots = info ? 3 : 2; break;
            case 4: slots = 2; break;
            case 5: slots = 3; break;
            case 6: slots = ver >= 2 ? 1 : 2; break;
            case 7: slots = 3; break;
            case 8: slots = 2; break;
            case 9: slots = 3; break;
            }
            if (ver >= 2 && op == 6) { i += slots; continue; }      // an epilog description
            if (first && in_prolog && (uint64_t)at > off) { i += slots; continue; }   // not done yet
            switch (op) {
            case 0: c->Gpr[info] = rd64(c->CX_RSP); c->CX_RSP += 8; break;   // push
            case 1: c->CX_RSP += info ? *(const uint32_t*)&code[i + 1] : 8u * code[i + 1]; break;
            case 2: c->CX_RSP += 8u * info + 8; break;
            case 3: if (!freg) break;                             // the frame register (first: done above)
                    if (!first || in_prolog) c->CX_RSP = c->Gpr[freg] - 16 * (uint64_t)foff;
                    break;
            case 4: c->Gpr[info] = rd64(c->CX_RSP + 8u * code[i + 1]); break;
            case 5: c->Gpr[info] = rd64(c->CX_RSP + *(const uint32_t*)&code[i + 1]); break;
            case 8: *CX_XMM(c, info) = *(const px_m128_t*)(c->CX_RSP + 16u * code[i + 1]); break;
            case 9: *CX_XMM(c, info) = *(const px_m128_t*)(c->CX_RSP + *(const uint32_t*)&code[i + 1]); break;
            case 10:                                               // a machine frame (interrupts)
                if (info) c->CX_RSP += 8;
                c->Rip = rd64(c->CX_RSP);
                c->CX_RSP = rd64(c->CX_RSP + 24);
                machframe = 1;
                break;
            }
            i += slots;
        }
        if (!(flags & UNW_CHAININFO)) break;
        fe = (px_rf_t*)(code + ((ncodes + 1) & ~1));
        first = 0;
    }
    if (!machframe) { c->Rip = rd64(c->CX_RSP); c->CX_RSP += 8; }
    return handler;
}

// --- Walking ---------------------------------------------------------------------------
// msvcrt's hook for its catch-block calls (eh.c): phase 1 = searching, 2 = unwinding
typedef int (*px_ehhook_t)(int phase, px_ctx_t* c);
static uint64_t eh_hook_pc;
static px_ehhook_t eh_hook;
typedef void (*px_ehsay_t)(px_erec_t*);
static px_ehsay_t eh_say;
EXPORT void PxSetEhHook(uint64_t pc, void* hook, void* say) { eh_hook_pc = pc; eh_hook = (px_ehhook_t)hook; eh_say = (px_ehsay_t)say; }

static int on_stack(uint64_t sp) {
    uint8_t* t = pxw_teb();
    uint64_t hi = *(uint64_t*)(t + TEB_STACK_BASE), lo = *(uint64_t*)(t + TEB_STACK_LIMIT);
    (void)lo;
    return sp != 0 && !(sp & 7) && (!hi || sp <= hi);
}

// One step: c moves to its caller. 1: done a step (the handler, if any, in s->h);
// 0: the end of the walk. s describes the frame stepped out of, and *prev (if given)
// gets its registers as they were inside it.
typedef struct { uint64_t pc, base, frame; px_rf_t* fe; void* hdata; px_lang_t h; } px_step_t;
static int disp_redirect(px_ctx_t* c);
static int walk_step(px_ctx_t* c, int phase, ULONG ht, px_step_t* s, px_ctx_t* prev) {
    for (int guard = 0; guard < 4; guard++) {
        if (eh_hook && c->Rip == eh_hook_pc && eh_hook(phase, c)) continue;   // out of a catch block
        if (disp_redirect(c)) continue;                  // out of kernel32's own dispatching
        break;
    }
    if (prev) *prev = *c;
    if (!c->Rip || !on_stack(c->CX_RSP)) return 0;
    s->pc = c->Rip; s->h = NULL; s->hdata = NULL;
    if (!rf_find(c->Rip, &s->base, &s->fe)) return 0;
    s->h = (px_lang_t)RtlVirtualUnwind(ht, s->base, s->pc, s->fe, c, &s->hdata, &s->frame, NULL);
    return 1;
}

static __attribute__((noreturn)) void unhandled(px_erec_t* rec, px_ctx_t* ctx) {
    if (top_filter) {
        void* ep[2] = { rec, ctx };
        long r = top_filter(ep);
        if (r == -1) RtlRestoreContext(ctx, rec);            // EXCEPTION_CONTINUE_EXECUTION
        if (r == 1) PxExit(rec->ExceptionCode);              // EXCEPTION_EXECUTE_HANDLER
    }
    if (rec->ExceptionCode == 0xE06D7363 && eh_say) { eh_say(rec); PxExit(3); }
    PxSay("\nThis Windows program raised exception ");
    say_hex(rec->ExceptionCode);
    PxSay(", which nothing handled.\n");
    PxExit(rec->ExceptionCode);
}

// Search phase: every frame's exception handler, from ctx (the raiser's caller) out
// Stage 75: exceptions being dispatched, by their original registers. GCC's handler
// (mingw programs: DXVK) unwinds with RtlUnwindEx from inside the handler, passing those
// registers; kernel32's own frames between it and the exception carry no unwind tables,
// so RtlUnwindEx starts its walk from the registers the exception was raised with,
// which reaches the same frames Windows' walk from the dispatcher would.
#define DISP_N 64
// an entry: the registers, and the thread (its TEB) whose stack holds them
static px_ctx_t* volatile disp_ctx[DISP_N];
static uint8_t* volatile disp_teb[DISP_N];
static volatile uint32_t disp_lock;
static void dl_lock(void) { while (__atomic_exchange_n(&disp_lock, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause(); }
static void dl_unlock(void) { __atomic_store_n(&disp_lock, 0, __ATOMIC_RELEASE); }
static void disp_add(px_ctx_t* c) {
    uint8_t* me = pxw_teb();
    uint64_t sp = (uint64_t)__builtin_frame_address(0);
    dl_lock();
    int slot = -1;
    for (int i = 0; i < DISP_N; i++) {
        // entries of this thread below this frame belong to frames that are gone (a handler
        // that left by unwinding never came back to take its own)
        if (disp_ctx[i] && disp_teb[i] == me && ((uint64_t)disp_ctx[i] < sp || disp_ctx[i] == c)) disp_ctx[i] = NULL;
        if (!disp_ctx[i] && slot < 0) slot = i;
    }
    if (slot >= 0) { disp_ctx[slot] = c; disp_teb[slot] = me; }
    dl_unlock();
}
static int disp_take(px_ctx_t* c) {
    if (!c) return 0;
    uint8_t* me = pxw_teb();
    int found = 0;
    dl_lock();
    for (int i = 0; i < DISP_N; i++)
        if (disp_ctx[i] == c && disp_teb[i] == me) { disp_ctx[i] = NULL; found = 1; }
    dl_unlock();
    return found;
}

// A walk that reaches kernel32's own code (no unwind tables) came out of a handler that
// an exception dispatch or an unwind called: it goes on in the frame that dispatch or
// unwind was at, the nearest registered registers above this point of the stack. That is
// what Windows' dispatcher frames do for a nested exception or unwind (a collided unwind).
extern char __ImageBase;
static int disp_redirect(px_ctx_t* c) {
    uint64_t lo = (uint64_t)&__ImageBase;
    uint64_t hi = lo + *(uint32_t*)(lo + *(uint32_t*)(lo + 0x3C) + 0x50);   // SizeOfImage
    if (c->Rip < lo || c->Rip >= hi) return 0;
    uint8_t* me = pxw_teb();
    px_ctx_t* best = NULL;
    dl_lock();
    for (int i = 0; i < DISP_N; i++) {
        px_ctx_t* x = disp_ctx[i];
        if (x && disp_teb[i] == me && (uint64_t)x > c->CX_RSP && (!best || x < best)) best = x;
    }
    if (best) *c = *best;
    dl_unlock();
    return best != NULL;
}

EXPORT __attribute__((noreturn)) void PxDispatchException(px_erec_t* rec, px_ctx_t* orig) {
    disp_take(orig);                                         // a stale entry at this address
    disp_add(orig);
    px_ctx_t c = *orig;
    px_step_t s;
    for (int n = 0; n < 100000; n++) {
        if (!walk_step(&c, 1, UNW_EHANDLER, &s, NULL)) break;
        if (!s.h) continue;
        px_dc_t dc = { s.pc, s.base, s.fe, s.frame, 0, &c, (void*)s.h, s.hdata, NULL, 0, 0 };
        int r = s.h(rec, s.frame, orig, &dc);
        if (r == 0) {                                        // ExceptionContinueExecution
            if (rec->ExceptionFlags & EXC_NONCONTINUABLE) {
                PxSay("\n[kernel32] a handler tried to go on after an exception that cannot be continued\n");
                PxExit(0xC0000025);
            }
            disp_take(orig);
            RtlRestoreContext(orig, rec);
        }
    }
    unhandled(rec, orig);
}

// RaiseException(code, flags, n, args), from its caller's registers
PX_CALLER_ENTRY(RaiseException);
EXPORT void RaiseException(DWORD code, DWORD flags, DWORD n, const ULONG_PTR* args);
__attribute__((used)) void RaiseException_body(px_ctx_t* c) {
    px_erec_t rec;
    pxw_memset(&rec, 0, sizeof rec);
    rec.ExceptionCode = (DWORD)c->Gpr[1];
    rec.ExceptionFlags = (DWORD)c->Gpr[2] & EXC_NONCONTINUABLE;
    rec.ExceptionAddress = (void*)c->Rip;
    DWORD n = (DWORD)c->Gpr[8];
    const ULONG_PTR* a = (const ULONG_PTR*)c->Gpr[9];
    if (n > 15) n = 15;
    if (!a) n = 0;
    rec.NumberParameters = n;
    for (DWORD i = 0; i < n; i++) rec.ExceptionInformation[i] = a[i];
    PxDispatchException(&rec, c);
}

// The unwind phase: every frame's termination handler from ctx out to target_frame
// (0: all of them). Stops with ctx = the target frame's own registers.
// Returns 1 when the target was reached.
EXPORT int PxUnwindWalk(px_erec_t* rec, uint64_t target_frame, uint64_t target_ip, px_ctx_t* c) {
    px_step_t s;
    for (int n = 0; n < 100000; n++) {
        px_ctx_t prev;
        if (!walk_step(c, 2, UNW_UHANDLER, &s, &prev)) { *c = prev; return 0; }
        int target = target_frame && s.frame == target_frame;
        rec->ExceptionFlags |= EXC_UNWINDING;
        if (target) rec->ExceptionFlags |= EXC_TARGET_UNWIND;
        if (s.h) {
            // the target frame's handler may set registers for where it goes on (GCC's puts
            // the catch's selector in Rdx) in either context it is given: both are prev then
            px_dc_t dc = { s.pc, s.base, s.fe, s.frame, target_ip, target ? &prev : c, (void*)s.h, s.hdata, NULL, 0, 0 };
            disp_add(&prev);                                 // a handler that unwinds again starts here
            s.h(rec, s.frame, &prev, &dc);
            disp_take(&prev);
        }
        rec->ExceptionFlags &= ~EXC_TARGET_UNWIND;
        if (target) {
            // the registers inside the target frame: as they were before stepping out of it
            *c = prev;
            return 1;
        }
    }
    return 0;
}

// RtlUnwindEx(frame, target_ip, rec, ret, ctx, hist): unwind to the frame and go on
// at target_ip there with Rax = ret
PX_CALLER_ENTRY(RtlUnwindEx);
EXPORT __attribute__((noreturn)) void RtlUnwindEx(void* frame, void* target, void* rec, void* ret, void* ctx, void* hist);
__attribute__((used, noreturn)) void RtlUnwindEx_body(px_ctx_t* c) {
    uint64_t frame = c->Gpr[1], ip = c->Gpr[2], ret = c->Gpr[9];
    px_erec_t own, *rec = (px_erec_t*)c->Gpr[8];
    px_ctx_t* out = (px_ctx_t*)rd64(c->CX_RSP + 0x20);
    if (!rec) {
        pxw_memset(&own, 0, sizeof own);
        own.ExceptionCode = 0xC0000027;                       // STATUS_UNWIND
        own.ExceptionAddress = (void*)c->Rip;
        rec = &own;
    }
    if (!frame) rec->ExceptionFlags |= EXC_EXIT_UNWIND;
    px_ctx_t w = *c;
    px_ctx_t* from = (px_ctx_t*)rd64(c->CX_RSP + 0x20);      // the handler's ContextRecord
    if (frame && disp_take(from)) w = *from;                  // start where the exception was raised
    if (!PxUnwindWalk(rec, frame, ip, &w)) {
        if (!frame) PxExit(rec->ExceptionCode);
        PxSay("\n[kernel32] RtlUnwindEx did not find its target frame\n");
        PxExit(0xC0000027);
    }
    w.Rip = ip;
    w.CX_RAX = ret;
    if (out) pxw_memcpy(out, &w, sizeof w);
    RtlRestoreContext(&w, rec);
}
EXPORT __attribute__((noreturn)) void RtlUnwind(void* frame, void* target, void* rec, void* ret) {
    RtlUnwindEx(frame, target, rec, ret, NULL, NULL);
}
PX_CALLER_ENTRY(RtlRaiseException);
EXPORT void RtlRaiseException(px_erec_t* rec);
__attribute__((used)) void RtlRaiseException_body(px_ctx_t* c) {
    px_erec_t* rec = (px_erec_t*)c->Gpr[1];
    rec->ExceptionAddress = (void*)c->Rip;
    PxDispatchException(rec, c);
}

// A stack trace: return addresses from the caller out
EXPORT USHORT_T RtlCaptureStackBackTrace(ULONG skip, ULONG n, void** out, ULONG* hash);
PX_CALLER_ENTRY(RtlCaptureStackBackTrace);
__attribute__((used)) USHORT_T RtlCaptureStackBackTrace_body(px_ctx_t* c) {
    ULONG skip = (ULONG)c->Gpr[1], n = (ULONG)c->Gpr[2];
    void** out = (void**)c->Gpr[8];
    ULONG* hash = (ULONG*)c->Gpr[9];
    px_ctx_t w = *c;
    px_step_t s;
    ULONG got = 0, h = 0;
    uint64_t pc = w.Rip;
    for (ULONG i = 0; got < n && i < 1024; i++) {
        if (i >= skip) { out[got++] = (void*)pc; h += (ULONG)pc; }
        if (!walk_step(&w, 0, 0, &s, NULL)) break;
        pc = w.Rip;
    }
    if (hash) *hash = h;
    c->CX_RAX = got;                                          // the entry returns Rax
    return (USHORT_T)got;
}
