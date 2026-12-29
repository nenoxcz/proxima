// Proxima (stage 67): the few Visual C++ runtime internals the Microsoft STL's
// sources use (its own heap wrappers and small helpers), for building
// msvcp140.dll with clang. Written for Proxima; see vcruntime.h.
#pragma once
#include <vcruntime.h>
#include <stdlib.h>
#include <malloc.h>
#include <intrin.h>
#include <windows.h>

#define _malloc_crt(n) malloc(n)
#define _calloc_crt(c, n) calloc((c), (n))
#define _realloc_crt(p, n) realloc((p), (n))
#define _recalloc_crt(p, c, n) _recalloc((p), (c), (n))
#define _free_crt(p) free(p)
#define _malloc_crt_t(t, n) (__crt_unique_heap_ptr<t>(static_cast<t*>(malloc(sizeof(t) * (n)))))
#define _calloc_crt_t(t, n) (__crt_unique_heap_ptr<t>(static_cast<t*>(calloc((n), sizeof(t)))))
#define _malloca_crt(n) malloc(n)
#define _malloca_crt_t(t, n) (static_cast<t*>(malloc(sizeof(t) * (n))))
#define _freea_crt(p) free(p)

#ifdef __cplusplus
extern "C++" {
// Owns a block from the heap (freed when it goes)
template <typename T>
class __crt_unique_heap_ptr {
public:
    explicit __crt_unique_heap_ptr(T* p = nullptr) noexcept : _p(p) {}
    __crt_unique_heap_ptr(__crt_unique_heap_ptr&& o) noexcept : _p(o.detach()) {}
    ~__crt_unique_heap_ptr() noexcept { free(_p); }
    __crt_unique_heap_ptr& operator=(__crt_unique_heap_ptr&& o) noexcept { attach(o.detach()); return *this; }
    __crt_unique_heap_ptr& operator=(T* p) noexcept { attach(p); return *this; }
    __crt_unique_heap_ptr(const __crt_unique_heap_ptr&) = delete;
    __crt_unique_heap_ptr& operator=(const __crt_unique_heap_ptr&) = delete;
    void attach(T* p) noexcept { free(_p); _p = p; }
    T* detach() noexcept { T* p = _p; _p = nullptr; return p; }
    T* get() const noexcept { return _p; }
    T** get_address_of() noexcept { return &_p; }
    T* release() noexcept { return detach(); }
    bool is_valid() const noexcept { return _p != nullptr; }
    explicit operator bool() const noexcept { return _p != nullptr; }
    T& operator[](size_t i) const noexcept { return _p[i]; }
private:
    T* _p;
};
// _malloca's partner: here always the heap
template <typename T>
class __crt_scoped_stack_ptr {
public:
    explicit __crt_scoped_stack_ptr(T* p) noexcept : _p(p) {}
    ~__crt_scoped_stack_ptr() noexcept { free(_p); }
    __crt_scoped_stack_ptr(const __crt_scoped_stack_ptr&) = delete;
    __crt_scoped_stack_ptr& operator=(const __crt_scoped_stack_ptr&) = delete;
    T* get() const noexcept { return _p; }
    bool valid() const noexcept { return _p != nullptr; }
    explicit operator bool() const noexcept { return _p != nullptr; }
private:
    T* _p;
};
template <typename T>
T* __crt_interlocked_read_pointer(T* const volatile* p) noexcept { return __atomic_load_n(p, __ATOMIC_SEQ_CST); }
template <typename T, typename V>
T* __crt_interlocked_exchange_pointer(T* volatile* p, V v) noexcept { return __atomic_exchange_n(p, static_cast<T*>(v), __ATOMIC_SEQ_CST); }
template <typename T>
T* __crt_interlocked_compare_exchange_pointer(T* volatile* p, T* v, T* cmp) noexcept {
    __atomic_compare_exchange_n(p, &cmp, v, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return cmp;
}
}
#endif
#ifndef _CRT_UNUSED
#define _CRT_UNUSED(x) (void)(x)
#endif
#ifndef _ASSERTE
#define _ASSERTE(x) ((void)0)
#endif
#ifndef _ASSERT
#define _ASSERT(x) ((void)0)
#endif
#ifndef _ASSERT_EXPR
#define _ASSERT_EXPR(x, m) ((void)0)
#endif
typedef int (__cdecl* _PIFV)(void);
typedef void (__cdecl* _PVFV)(void);
#ifdef __cplusplus
extern "C++" {
inline size_t __strncnt(const char* s, size_t n) noexcept { size_t i = 0; while (i < n && s[i]) i++; return i; }
inline size_t __wcsncnt(const wchar_t* s, size_t n) noexcept { size_t i = 0; while (i < n && s[i]) i++; return i; }
}
#endif
