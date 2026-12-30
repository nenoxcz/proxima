// Stage 69 (Throw Hop): what kernel32 (unwind.c) and msvcrt (eh.c) share for
// exceptions: the x64 CONTEXT, EXCEPTION_RECORD and DISPATCHER_CONTEXT layouts
// as Windows defines them, and an asm entry that saves its caller's registers.
#ifndef PXEH_H
#define PXEH_H
typedef struct { uint32_t Begin, End, Unwind; } px_rf_t;
typedef struct { uint64_t lo, hi; } px_m128_t;
typedef struct __attribute__((aligned(16))) {
    uint64_t P1Home, P2Home, P3Home, P4Home, P5Home, P6Home;   // 0x00
    uint32_t ContextFlags, MxCsr;                              // 0x30
    uint16_t SegCs, SegDs, SegEs, SegFs, SegGs, SegSs;         // 0x38
    uint32_t EFlags;                                           // 0x44
    uint64_t Dr0, Dr1, Dr2, Dr3, Dr6, Dr7;                     // 0x48
    uint64_t Gpr[16];                                          // 0x78: Rax Rcx Rdx Rbx Rsp Rbp Rsi Rdi R8..R15
    uint64_t Rip;                                              // 0xF8
    uint8_t FltSave[512];                                      // 0x100 (Xmm0 at +0xA0)
    px_m128_t VectorRegister[26];                              // 0x300
    uint64_t VectorControl, DebugControl, LastBranchToRip, LastBranchFromRip;
    uint64_t LastExceptionToRip, LastExceptionFromRip;         // to 0x4D0
} px_ctx_t;
_Static_assert(sizeof(px_ctx_t) == 0x4D0, "CONTEXT is 1232 bytes");
#define CX_RSP Gpr[4]
#define CX_RAX Gpr[0]
#define CX_XMM(c, i) ((px_m128_t*)((c)->FltSave + 0xA0 + 16 * (i)))

typedef struct px_erec {
    DWORD ExceptionCode, ExceptionFlags;
    struct px_erec* ExceptionRecord;
    void* ExceptionAddress;
    DWORD NumberParameters, pad;
    ULONG_PTR ExceptionInformation[15];
} px_erec_t;
typedef struct {
    uint64_t ControlPc, ImageBase;
    px_rf_t* FunctionEntry;
    uint64_t EstablisherFrame, TargetIp;
    px_ctx_t* ContextRecord;
    void* LanguageHandler;
    void* HandlerData;
    void* HistoryTable;
    DWORD ScopeIndex, Fill0;
} px_dc_t;
typedef int (*px_lang_t)(px_erec_t*, uint64_t, px_ctx_t*, px_dc_t*);

#define EXC_NONCONTINUABLE  0x1
#define EXC_UNWINDING       0x2
#define EXC_EXIT_UNWIND     0x4
#define EXC_TARGET_UNWIND   0x20
#define UNW_EHANDLER 1
#define UNW_UHANDLER 2
#define UNW_CHAININFO 4

// An entry that saves its caller's registers in a context on the stack and calls
// NAME_body(ctx): the context is the caller's, just after the call returned
#define PX_CALLER_ENTRY(NAME) __asm__( \
    ".text\n.globl " #NAME "\n" #NAME ":\n" \
    "subq $0x4F8, %rsp\n" \
    "movq %rax, 0x98(%rsp)\n movq %rcx, 0xA0(%rsp)\n movq %rdx, 0xA8(%rsp)\n movq %rbx, 0xB0(%rsp)\n" \
    "movq %rbp, 0xC0(%rsp)\n movq %rsi, 0xC8(%rsp)\n movq %rdi, 0xD0(%rsp)\n" \
    "movq %r8, 0xD8(%rsp)\n movq %r9, 0xE0(%rsp)\n movq %r10, 0xE8(%rsp)\n movq %r11, 0xF0(%rsp)\n" \
    "movq %r12, 0xF8(%rsp)\n movq %r13, 0x100(%rsp)\n movq %r14, 0x108(%rsp)\n movq %r15, 0x110(%rsp)\n" \
    "leaq 0x500(%rsp), %rax\n movq %rax, 0xB8(%rsp)\n" \
    "movq 0x4F8(%rsp), %rax\n movq %rax, 0x118(%rsp)\n" \
    "pushfq\n popq %rax\n movl %eax, 0x64(%rsp)\n" \
    "stmxcsr 0x54(%rsp)\n movl $0x10000F, 0x50(%rsp)\n" \
    "movdqu %xmm0, 0x1C0(%rsp)\n movdqu %xmm1, 0x1D0(%rsp)\n movdqu %xmm2, 0x1E0(%rsp)\n movdqu %xmm3, 0x1F0(%rsp)\n" \
    "movdqu %xmm4, 0x200(%rsp)\n movdqu %xmm5, 0x210(%rsp)\n movdqu %xmm6, 0x220(%rsp)\n movdqu %xmm7, 0x230(%rsp)\n" \
    "movdqu %xmm8, 0x240(%rsp)\n movdqu %xmm9, 0x250(%rsp)\n movdqu %xmm10, 0x260(%rsp)\n movdqu %xmm11, 0x270(%rsp)\n" \
    "movdqu %xmm12, 0x280(%rsp)\n movdqu %xmm13, 0x290(%rsp)\n movdqu %xmm14, 0x2A0(%rsp)\n movdqu %xmm15, 0x2B0(%rsp)\n" \
    "leaq 0x20(%rsp), %rcx\n" \
    "call " #NAME "_body\n" \
    "movq 0x98(%rsp), %rax\n" \
    "addq $0x4F8, %rsp\n ret\n")


#ifdef PXW_KERNEL32
#define K32EH EXPORT
#else
#define K32EH __declspec(dllimport)
#endif
K32EH __attribute__((noreturn)) void PxDispatchException(px_erec_t* rec, px_ctx_t* ctx);
K32EH int PxUnwindWalk(px_erec_t* rec, uint64_t target_frame, uint64_t target_ip, px_ctx_t* c);
K32EH void PxSetEhHook(uint64_t pc, void* hook, void* say);
K32EH void* RtlLookupFunctionEntry(uint64_t pc, uint64_t* base, void* hist);
K32EH __attribute__((noreturn)) void RtlRestoreContext(void* ctx, void* rec);
#endif
