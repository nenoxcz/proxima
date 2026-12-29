// Proxima (stage 67): the Visual C++ runtime's eh.h (terminate handlers), for
// building the Microsoft STL with clang. See vcruntime.h.
#pragma once
#include <vcruntime.h>
#ifdef __cplusplus
extern "C" {
typedef void (__cdecl* terminate_handler)();
typedef void (__cdecl* terminate_function)();
_VCRTIMP terminate_handler __cdecl set_terminate(terminate_handler _NewTerminateHandler) noexcept;
_VCRTIMP terminate_handler __cdecl _get_terminate();
[[noreturn]] _VCRTIMP void __cdecl terminate() noexcept;
typedef void (__cdecl* unexpected_handler)();
typedef void (__cdecl* unexpected_function)();
_VCRTIMP unexpected_handler __cdecl set_unexpected(unexpected_handler) noexcept;
_VCRTIMP unexpected_handler __cdecl _get_unexpected();
_VCRTIMP void __cdecl unexpected() noexcept(false);
struct _EXCEPTION_POINTERS;
typedef void (__cdecl* _se_translator_function)(unsigned int, struct _EXCEPTION_POINTERS*);
_VCRTIMP _se_translator_function __cdecl _set_se_translator(_se_translator_function _NewSETranslator);
class type_info;
_VCRTIMP int __cdecl _is_exception_typeof(type_info const& _Type, struct _EXCEPTION_POINTERS* _ExceptionPtr);
_VCRTIMP bool __cdecl __uncaught_exception();
_VCRTIMP int __cdecl __uncaught_exceptions();
}
#endif
