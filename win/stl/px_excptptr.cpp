// Proxima (stage 67): std::exception_ptr's exports for Proxima's msvcp140, in
// place of the Microsoft STL's excptptr.cpp (which reads the Visual C++
// runtime's private per-thread exception state). Proxima does not unwind C++
// exceptions yet, so there is never a current exception to capture: an
// exception_ptr made here is empty, and rethrowing one ends the program with
// a message. The layout (a shared_ptr<const EXCEPTION_RECORD>, 16 bytes) is
// the one MSVC programs expect.
#include <memory>
#include <cstdlib>
#include <cstdio>

namespace {
struct _Px_record { unsigned long code; };
using _Ptr = std::shared_ptr<const _Px_record>;
static_assert(sizeof(_Ptr) == 16, "exception_ptr is 16 bytes");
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
_CRTIMP2_PURE void __CLRCALL_PURE_OR_CDECL __ExceptionPtrCurrentException(void* _Ptr_) noexcept { ::new (_Ptr_) _Ptr(); }
_CRTIMP2_PURE void __CLRCALL_PURE_OR_CDECL __ExceptionPtrCopyException(void* _Ptr_, const void*, const void*) noexcept {
    ::new (_Ptr_) _Ptr(std::make_shared<_Px_record>(_Px_record{0xE06D7363}));
}
[[noreturn]] _CRTIMP2_PURE void __CLRCALL_PURE_OR_CDECL __ExceptionPtrRethrow(const void*) {
    fputs("\nThis Windows program rethrew a stored C++ exception, which Proxima cannot unwind yet.\n", stderr);
    std::_Exit(3);
}
