// Stage 67: the Visual C++ runtime's C++ side (vcruntime140.dll's names), in
// Proxima's msvcrt.dll: operator new and delete, type_info, dynamic_cast and
// typeid over MSVC's RTTI tables (image-relative, x64), std::exception's
// copy helpers and terminate handlers. Written for Proxima from the
// documented MSVC x64 ABI. C++ exceptions themselves are not unwound yet
// (see _CxxThrowException in msvcrt.c).
#include <stddef.h>
#include <stdint.h>

extern "C" {
void* malloc(size_t);
void* calloc(size_t, size_t);
void free(void*);
size_t strlen(const char*);
int strcmp(const char*, const char*);
void* memcpy(void*, const void*, size_t);
void* _aligned_malloc(size_t, size_t);
void _aligned_free(void*);
int fputs(const char*, void*);
void* __acrt_iob_func(unsigned);
[[noreturn]] void abort(void);
[[noreturn]] void _exit(int);
}
#define EXPORT __declspec(dllexport)

static void say(const char* s) { fputs(s, __acrt_iob_func(2)); }
[[noreturn]] static void no_throw(const char* what) {
    say("\nThis Windows program needed to throw ");
    say(what);
    say(", and Proxima does not deliver C++ exceptions yet.\n");
    _exit(3);
}

// --- operator new and delete -------------------------------------------------------
namespace std {
enum class align_val_t : size_t {};
struct nothrow_t { explicit nothrow_t() = default; };
}
EXPORT void* operator new(size_t n) { void* p = malloc(n ? n : 1); if (!p) no_throw("std::bad_alloc"); return p; }
EXPORT void* operator new[](size_t n) { return operator new(n); }
EXPORT void* operator new(size_t n, const std::nothrow_t&) noexcept { return malloc(n ? n : 1); }
EXPORT void* operator new[](size_t n, const std::nothrow_t&) noexcept { return malloc(n ? n : 1); }
EXPORT void operator delete(void* p) noexcept { free(p); }
EXPORT void operator delete[](void* p) noexcept { free(p); }
EXPORT void operator delete(void* p, size_t) noexcept { free(p); }
EXPORT void operator delete[](void* p, size_t) noexcept { free(p); }
EXPORT void operator delete(void* p, const std::nothrow_t&) noexcept { free(p); }
EXPORT void operator delete[](void* p, const std::nothrow_t&) noexcept { free(p); }
EXPORT void* operator new(size_t n, std::align_val_t a) {
    void* p = _aligned_malloc(n ? n : 1, (size_t)a);
    if (!p) no_throw("std::bad_alloc");
    return p;
}
EXPORT void* operator new[](size_t n, std::align_val_t a) { return operator new(n, a); }
EXPORT void* operator new(size_t n, std::align_val_t a, const std::nothrow_t&) noexcept { return _aligned_malloc(n ? n : 1, (size_t)a); }
EXPORT void* operator new[](size_t n, std::align_val_t a, const std::nothrow_t&) noexcept { return _aligned_malloc(n ? n : 1, (size_t)a); }
EXPORT void operator delete(void* p, std::align_val_t) noexcept { _aligned_free(p); }
EXPORT void operator delete[](void* p, std::align_val_t) noexcept { _aligned_free(p); }
EXPORT void operator delete(void* p, size_t, std::align_val_t) noexcept { _aligned_free(p); }
EXPORT void operator delete[](void* p, size_t, std::align_val_t) noexcept { _aligned_free(p); }
EXPORT void operator delete(void* p, std::align_val_t, const std::nothrow_t&) noexcept { _aligned_free(p); }
EXPORT void operator delete[](void* p, std::align_val_t, const std::nothrow_t&) noexcept { _aligned_free(p); }

// --- type_info ----------------------------------------------------------------------
// MSVC's layout: the vftable, then __std_type_info_data { undecorated name (made on
// first use), decorated name ".?AV...@@" }
struct __std_type_info_data { const char* _UndecoratedName; const char _DecoratedName[1]; };
struct __type_info_node { void* _Next; };
extern "C" EXPORT __type_info_node __type_info_root_node = {nullptr};

class EXPORT type_info {
public:
    virtual ~type_info() noexcept;
    __std_type_info_data _Data;
};
type_info::~type_info() noexcept {}

extern "C" EXPORT int __cdecl __std_type_info_compare(const __std_type_info_data* a, const __std_type_info_data* b) {
    if (a == b) return 0;
    return strcmp(a->_DecoratedName + 1, b->_DecoratedName + 1);
}
extern "C" EXPORT size_t __cdecl __std_type_info_hash(const __std_type_info_data* d) {
    uint64_t h = 14695981039346656037ULL;                 // FNV-1a over the decorated name
    for (const unsigned char* s = (const unsigned char*)d->_DecoratedName + 1; *s; s++) h = (h ^ *s) * 1099511628211ULL;
    return (size_t)h;
}
// ".?AVname@ns@@" -> "class ns::name" (simple names; anything else is kept as it is)
extern "C" EXPORT const char* __cdecl __std_type_info_name(__std_type_info_data* d, __type_info_node*) {
    const char* have = __atomic_load_n(&d->_UndecoratedName, __ATOMIC_ACQUIRE);
    if (have) return have;
    const char* m = d->_DecoratedName;
    size_t n = strlen(m);
    char* out = (char*)malloc(n + 16);
    if (!out) return m;
    size_t k = 0;
    const char* kind = nullptr;
    if (m[0] == '.' && m[1] == '?' && m[2] == 'A' && (m[3] == 'V' || m[3] == 'U' || m[3] == 'W')) {
        kind = m[3] == 'V' ? "class " : m[3] == 'U' ? "struct " : "enum ";
        const char* p = m + 4;
        if (m[3] == 'W' && *p) p++;                       // enum's underlying type
        const char* seg[16];
        size_t len[16];
        int ns = 0;
        int simple = 1;
        while (*p && !(p[0] == '@' && (p[1] == '@' || !p[1]))) {
            const char* q = p;
            while (*q && *q != '@') q++;
            if (*p == '?' || *p == '$' || ns >= 16) { simple = 0; break; }
            seg[ns] = p; len[ns] = (size_t)(q - p); ns++;
            p = *q ? q + 1 : q;
        }
        if (simple && ns) {
            for (const char* s = kind; *s; s++) out[k++] = *s;
            for (int i = ns - 1; i >= 0; i--) {
                memcpy(out + k, seg[i], len[i]); k += len[i];
                if (i) { out[k++] = ':'; out[k++] = ':'; }
            }
            out[k] = 0;
        } else kind = nullptr;
    }
    if (!kind) { memcpy(out, m, n + 1); }
    const char* expected = nullptr;
    if (!__atomic_compare_exchange_n(&d->_UndecoratedName, &expected, (const char*)out, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        free(out);
        return expected;
    }
    return out;
}
extern "C" EXPORT void __cdecl __std_type_info_destroy_list(__type_info_node*) {}

// --- RTTI: typeid and dynamic_cast -------------------------------------------------
struct col_t { uint32_t signature, offset, cd_offset, type_rva, class_rva, self_rva; };
struct chd_t { uint32_t signature, attributes, nbases, bases_rva; };
struct bcd_t { uint32_t type_rva, ncontained; int32_t mdisp, pdisp, vdisp; uint32_t attributes, class_rva; };
struct td_t { const void* vft; void* spare; char name[1]; };

static const col_t* col_of(const void* obj) { return (*(const col_t* const* const*)obj)[-1]; }
static uintptr_t base_of(const col_t* c) { return c->signature == 0 ? 0 : (uintptr_t)c - c->self_rva; }
static const char* complete_object(const void* obj, const col_t* c) {
    const char* p = (const char*)obj - c->offset;
    if (c->cd_offset) p -= *(const int32_t*)((const char*)obj - c->cd_offset);
    return p;
}
static int same_type(const td_t* a, const td_t* b) { return a == b || !strcmp(a->name + 1, b->name + 1); }

extern "C" EXPORT void* __cdecl __RTtypeid(void* obj) {
    if (!obj) no_throw("std::bad_typeid");
    const col_t* c = col_of(obj);
    return (void*)(base_of(c) + c->type_rva);
}

extern "C" EXPORT void* __cdecl __RTDynamicCast(void* in, long vfdelta, void* src_type, void* target_type, int is_ref) {
    (void)src_type;
    if (!in) return nullptr;
    const void* obj = (const char*)in + vfdelta;
    const col_t* c = col_of(obj);
    uintptr_t ib = base_of(c);
    const char* complete = complete_object(obj, c);
    const chd_t* h = (const chd_t*)(ib + c->class_rva);
    const uint32_t* bases = (const uint32_t*)(ib + h->bases_rva);
    for (uint32_t i = 0; i < h->nbases; i++) {
        const bcd_t* b = (const bcd_t*)(ib + bases[i]);
        if (!same_type((const td_t*)(ib + b->type_rva), (const td_t*)target_type)) continue;
        const char* at = complete;
        if (b->pdisp >= 0) {                         // through a virtual base table
            const int32_t* vbt = *(const int32_t* const*)(complete + b->pdisp);
            at = complete + b->pdisp + *(const int32_t*)((const char*)vbt + b->vdisp);
        }
        return (void*)(at + b->mdisp);
    }
    if (is_ref) no_throw("std::bad_cast");
    return nullptr;
}
extern "C" EXPORT void* __cdecl __RTCastToVoid(void* obj) {
    if (!obj) return nullptr;
    return (void*)complete_object(obj, col_of(obj));
}

// --- std::exception's helpers, terminate ----------------------------------------------
struct __std_exception_data { const char* _What; bool _DoFree; };
extern "C" EXPORT void __cdecl __std_exception_copy(const __std_exception_data* from, __std_exception_data* to) {
    if (from->_DoFree && from->_What) {
        size_t n = strlen(from->_What) + 1;
        char* s = (char*)malloc(n);
        if (s) { memcpy(s, from->_What, n); to->_What = s; to->_DoFree = true; return; }
        to->_What = nullptr; to->_DoFree = false; return;
    }
    to->_What = from->_What;
    to->_DoFree = false;
}
extern "C" EXPORT void __cdecl __std_exception_destroy(__std_exception_data* d) {
    if (d->_DoFree) free((void*)d->_What);
    d->_What = nullptr;
    d->_DoFree = false;
}

typedef void (__cdecl* terminate_handler)();
static terminate_handler term_fn;
extern "C" EXPORT terminate_handler __cdecl set_terminate(terminate_handler f) noexcept { return __atomic_exchange_n(&term_fn, f, __ATOMIC_ACQ_REL); }
extern "C" EXPORT terminate_handler __cdecl _get_terminate(void) { return __atomic_load_n(&term_fn, __ATOMIC_ACQUIRE); }
extern "C" [[noreturn]] EXPORT void __cdecl terminate(void) {
    terminate_handler f = __atomic_load_n(&term_fn, __ATOMIC_ACQUIRE);
    if (f) f();
    abort();
}
extern "C" [[noreturn]] EXPORT void __cdecl __std_terminate(void) { terminate(); }
// No exception is ever in flight (none are delivered yet)
static void* no_exception;
extern "C" EXPORT void** __cdecl __current_exception(void) { no_exception = nullptr; return &no_exception; }
extern "C" EXPORT void** __cdecl __current_exception_context(void) { no_exception = nullptr; return &no_exception; }
extern "C" EXPORT int __cdecl __uncaught_exceptions(void) { return 0; }
extern "C" EXPORT int __cdecl __CxxFrameHandler4(void*, void*, void*, void*) { return 1; }   // ExceptionContinueSearch
// The new handler (the UCRT exports these two with C++ names)
typedef int (__cdecl* _PNH)(size_t);
static _PNH new_handler;
EXPORT _PNH __cdecl _set_new_handler(_PNH f) { return __atomic_exchange_n(&new_handler, f, __ATOMIC_ACQ_REL); }
EXPORT _PNH __cdecl _query_new_handler(void) { return __atomic_load_n(&new_handler, __ATOMIC_ACQUIRE); }
