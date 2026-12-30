// Proxima (stage 67, stage 69): std::exception_ptr's exports for Proxima's
// msvcp140, in place of the Microsoft STL's excptptr.cpp (which reads the
// Visual C++ runtime's private per-thread exception state). Stage 69: our
// MSVCRT.DLL delivers exceptions (win/eh.c), so current_exception keeps a copy
// of the object being handled, and rethrow_exception throws a fresh copy of it.
// The layout (a shared_ptr, 16 bytes) is the one MSVC programs expect.
#include <memory>
#include <cstdlib>
#include <cstdio>

extern "C" __declspec(dllimport) void* PxCxxCopyObject(const void* obj, const void* info, unsigned long long base);
extern "C" __declspec(dllimport) void PxCxxFreeObject(void* obj, const void* info, unsigned long long base);
extern "C" [[noreturn]] __declspec(dllimport) void PxCxxThrowCopy(void* obj, const void* info);
extern "C" __declspec(dllimport) void** __current_exception(void);
extern "C" __declspec(dllimport) void __stdcall RaiseException(unsigned long, unsigned long, unsigned long, const unsigned long long*);

namespace {
struct _Px_record {
    unsigned long code = 0;
    void* obj = nullptr;            // our copy of the thrown object (C++ exceptions)
    const void* info = nullptr;     // its ThrowInfo
    unsigned long long base = 0;    // the module ThrowInfo's numbers count from
    _Px_record() = default;
    _Px_record(const _Px_record&) = delete;
    ~_Px_record() { if (obj) PxCxxFreeObject(obj, info, base); }
};
using _Ptr = std::shared_ptr<const _Px_record>;
static_assert(sizeof(_Ptr) == 16, "exception_ptr is 16 bytes");

// EXCEPTION_RECORD: code, flags, next, address, count, then the parameters at 32
struct _Px_erec { unsigned long code, flags; void* next; void* addr; unsigned long n, pad; unsigned long long info[15]; };
constexpr unsigned long _Cxx = 0xE06D7363;

_Ptr _Make(unsigned long code, const void* obj, const void* info, unsigned long long base) {
    auto r = std::make_shared<_Px_record>();
    r->code = code;
    if (code == _Cxx && obj && info) {
        r->obj = PxCxxCopyObject(obj, info, base);
        r->info = info;
        r->base = base;
    }
    return r;
}
}

_CRTIMP2_PURE void __CLRCALL_PURE_OR_CDECL __ExceptionPtrCreate(void* _Ptr_) noexcept { ::new (_Ptr_) _Ptr(); }
_CRTIMP2_PURE void __CLRCALL_PURE_OR_CDECL __ExceptionPtrDestroy(void* _Ptr_) noexcept { static_cast<_Ptr*>(_Ptr_)->~_Ptr(); }
_CRTIMP2_PURE void __CLRCALL_PURE_OR_CDECL __ExceptionPtrCopy(void* _Dst, const void* _Src) noexcept {
    ::new (_Dst) _Ptr(*static_cast<const _Ptr*>(_Src));
}
_CRTIMP2_PURE void __CLRCALL_PURE_OR_CDECL __ExceptionPtrAssign(void* _Dst, const void* _Src) noexcept {
    *static_cast<_Ptr*>(_Dst) = *static_cast<const _Ptr*>(_Src);
}
_CRTIMP2_PURE bool __CLRCALL_PURE_OR_CDECL __ExceptionPtrCompare(const void* _A, const void* _B) noexcept {
    return *static_cast<const _Ptr*>(_A) == *static_cast<const _Ptr*>(_B);
}
_CRTIMP2_PURE bool __CLRCALL_PURE_OR_CDECL __ExceptionPtrToBool(const void* _P) noexcept { return static_cast<bool>(*static_cast<const _Ptr*>(_P)); }
_CRTIMP2_PURE void __CLRCALL_PURE_OR_CDECL __ExceptionPtrSwap(void* _A, void* _B) noexcept {
    static_cast<_Ptr*>(_A)->swap(*static_cast<_Ptr*>(_B));
}
// std::current_exception(): a copy of what the running catch block handles
_CRTIMP2_PURE void __CLRCALL_PURE_OR_CDECL __ExceptionPtrCurrentException(void* _Ptr_) noexcept {
    const _Px_erec* r = static_cast<const _Px_erec*>(*__current_exception());
    if (!r) { ::new (_Ptr_) _Ptr(); return; }
    if (r->code == _Cxx && r->n >= 3) ::new (_Ptr_) _Ptr(_Make(r->code, (const void*)r->info[1], (const void*)r->info[2], r->n >= 4 ? r->info[3] : 0));
    else ::new (_Ptr_) _Ptr(_Make(r->code, nullptr, nullptr, 0));
}
// std::make_exception_ptr(e)
_CRTIMP2_PURE void __CLRCALL_PURE_OR_CDECL __ExceptionPtrCopyException(void* _Ptr_, const void* _Obj, const void* _Info) noexcept {
    ::new (_Ptr_) _Ptr(_Make(_Cxx, _Obj, _Info, 0));
}
// std::rethrow_exception(p): a fresh copy, which the catch that takes it destroys
[[noreturn]] _CRTIMP2_PURE void __CLRCALL_PURE_OR_CDECL __ExceptionPtrRethrow(const void* _P) {
    const _Ptr& p = *static_cast<const _Ptr*>(_P);
    if (!p) {
        fputs("\nThis Windows program rethrew an empty exception_ptr.\n", stderr);
        std::abort();
    }
    if (p->code == _Cxx && p->obj) PxCxxThrowCopy(PxCxxCopyObject(p->obj, p->info, p->base), p->info);
    RaiseException(p->code, 1, 0, nullptr);
    std::abort();
}
