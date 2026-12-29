// Proxima (stage 67): the part of the Visual C++ runtime's base header that the
// Microsoft STL (third_party/msstl, Apache-2.0 WITH LLVM-exception) needs to
// build msvcp140.dll with clang. Written for Proxima from the documented
// MSVC x64 ABI; the C library underneath is mingw-w64's headers.
#pragma once
#define _VCRUNTIME_H
#include <sal.h>
#include <vadefs.h>

#pragma pack(push, 8)

#ifndef _VCRT_COMPILER_PREPROCESSOR
#define _VCRT_COMPILER_PREPROCESSOR 1
#endif
#define _CRT_PACKING 8
#define _VCRTIMP __declspec(dllimport)
#ifndef _CRTIMP
#define _CRTIMP __declspec(dllimport)
#endif
#define _VCRT_NOALIAS __declspec(noalias)
#define _VCRT_RESTRICT __declspec(restrict)
#define _VCRT_ALLOCATOR __declspec(allocator)
#define _CRT_STRINGIZE_(x) #x
#define _CRT_STRINGIZE(x) _CRT_STRINGIZE_(x)
#define _CRT_WIDE_(s) L ## s
#define _CRT_WIDE(s) _CRT_WIDE_(s)
#define _CRT_CONCATENATE_(a, b) a ## b
#define _CRT_CONCATENATE(a, b) _CRT_CONCATENATE_(a, b)
#define _CRT_UNPARENTHESIZE_(...) __VA_ARGS__
#define _CRT_UNPARENTHESIZE(...) _CRT_UNPARENTHESIZE_ __VA_ARGS__
#define _VCRT_DECLARE_ALTERNATE_NAME(a, b)
#define __CRTDECL __cdecl
#define __CLRCALL_PURE_OR_CDECL __cdecl
#define __CLRCALL_OR_CDECL __cdecl
#define __CLR_OR_THIS_CALL
#define __CLRCALL_PURE_OR_STDCALL __stdcall
#define _CRT_DEPRECATE_TEXT(t) __declspec(deprecated(t))
#define _CRT_INSECURE_DEPRECATE(r)
#define _CRT_INSECURE_DEPRECATE_MEMORY(r)
#define _CRT_INSECURE_DEPRECATE_GLOBALS(r)
#define _CRT_OBSOLETE(r)
#define _UNALIGNED __unaligned
#define _VCRT_ALIGN(x) __declspec(align(x))
#define _CRT_ALIGN(x) __declspec(align(x))
#ifndef _HAS_EXCEPTIONS
#define _HAS_EXCEPTIONS 1
#endif
#define _CRTALLOC(x) __declspec(allocate(x))
#define _CRT_HAS_CXX17 1
#define _CRT_INTERNAL_NONSTDC_NAMES 1
#ifdef __cplusplus
#define _CRT_BEGIN_C_HEADER __pragma(pack(push, 8)) extern "C" {
#define _CRT_END_C_HEADER } __pragma(pack(pop))
#define _VCRT_EXTERN_C extern "C"
#else
#define _CRT_BEGIN_C_HEADER __pragma(pack(push, 8))
#define _CRT_END_C_HEADER __pragma(pack(pop))
#define _VCRT_EXTERN_C
#endif
#define _CRT_SUPPRESS_RESTRICT
#define _NODISCARD_VCRT [[nodiscard]]
#define _CRT_SECURE_CPP_NOTHROW throw()
#define _VCRUNTIME_DISABLED_WARNINGS
#ifndef _SIZE_T_DEFINED
#define _SIZE_T_DEFINED
typedef unsigned __int64 size_t;
#endif
#ifndef _PTRDIFF_T_DEFINED
#define _PTRDIFF_T_DEFINED
typedef __int64 ptrdiff_t;
#endif
#ifndef _INTPTR_T_DEFINED
#define _INTPTR_T_DEFINED
typedef __int64 intptr_t;
#endif
#ifndef _UINTPTR_T_DEFINED
#define _UINTPTR_T_DEFINED
typedef unsigned __int64 uintptr_t;
#endif
#if defined(__cplusplus) == 0
#ifndef _WCHAR_T_DEFINED
#define _WCHAR_T_DEFINED
typedef unsigned short wchar_t;
#endif
#endif
#ifdef __cplusplus
typedef bool __vcrt_bool;
#else
typedef _Bool __vcrt_bool;
#endif
#ifdef __cplusplus
extern "C++" {
    template <typename _CountofType, size_t _SizeOfArray>
    char (*__countof_helper(_UNALIGNED _CountofType (&_Array)[_SizeOfArray]))[_SizeOfArray];
}
#define __crt_countof(_Array) (sizeof(*__countof_helper(_Array)) + 0)
#else
#define __crt_countof(_Array) (sizeof(_Array) / sizeof(_Array[0]))
#endif
#define _CRT_FUNCTIONS_REQUIRED 1
#define _CRT_SECURE_NO_WARNINGS 1
#ifdef __cplusplus
extern "C" {
#endif
void __cdecl __security_init_cookie(void);
void __cdecl __security_check_cookie(uintptr_t);
extern uintptr_t __security_cookie;
#ifdef __cplusplus
}
#endif
#pragma pack(pop)
#ifndef _NODISCARD
#define _NODISCARD [[nodiscard]]
#endif
#ifndef _NODISCARD_CTOR
#define _NODISCARD_CTOR [[nodiscard]]
#endif
#ifndef _CRT_GUARDOVERFLOW
#define _CRT_GUARDOVERFLOW
#endif
#ifndef _ACRTIMP
#define _ACRTIMP __declspec(dllimport)
#endif
#ifndef _ACRTIMP_ALT
#define _ACRTIMP_ALT __declspec(dllimport)
#endif
#ifndef _DCRTIMP
#define _DCRTIMP __declspec(dllimport)
#endif
// The satellite DLLs (msvcp140_1, _2, _atomic_wait, _codecvt_ids): exported
// when building that one, imported from it otherwise
#ifdef _BUILDING_SATELLITE_CODECVT_IDS
#define _CRT_SATELLITE_CODECVT_IDS __declspec(dllexport)
#define _CRT_SATELLITE_CODECVT_IDS_NOIMPORT __declspec(dllexport)
#else
#define _CRT_SATELLITE_CODECVT_IDS __declspec(dllimport)
#define _CRT_SATELLITE_CODECVT_IDS_NOIMPORT
#endif
#ifdef _BUILDING_SATELLITE_1
#define _CRT_SATELLITE_1 __declspec(dllexport)
#else
#define _CRT_SATELLITE_1 __declspec(dllimport)
#endif
#ifdef _BUILDING_SATELLITE_2
#define _CRT_SATELLITE_2 __declspec(dllexport)
#else
#define _CRT_SATELLITE_2 __declspec(dllimport)
#endif
#ifndef _MSVC_CONSTEXPR
#define _MSVC_CONSTEXPR
#endif
#ifdef _MSVC_LANG
#define _PX_LANG _MSVC_LANG
#else
#define _PX_LANG __cplusplus
#endif
#ifndef _HAS_CXX17
#if defined(__cplusplus) && _PX_LANG > 201402L
#define _HAS_CXX17 1
#else
#define _HAS_CXX17 0
#endif
#endif
#ifndef _HAS_CXX20
#if defined(__cplusplus) && _PX_LANG > 201703L
#define _HAS_CXX20 1
#else
#define _HAS_CXX20 0
#endif
#endif
#ifndef _HAS_CXX23
#if defined(__cplusplus) && _PX_LANG > 202002L
#define _HAS_CXX23 1
#else
#define _HAS_CXX23 0
#endif
#endif
#ifndef _HAS_NODISCARD
#define _HAS_NODISCARD 1
#endif
// Exported by msvcp140 itself while it is built (CRTDLL2), nothing otherwise
// (mingw-w64's _mingw.h defines it as an import: replaced)
#undef _CRTIMP2
#if defined(CRTDLL2) && defined(_CRTBLD)
#define _CRTIMP2 __declspec(dllexport)
#else
#define _CRTIMP2
#endif
#undef _MRTIMP2
#define _MRTIMP2 _CRTIMP2
