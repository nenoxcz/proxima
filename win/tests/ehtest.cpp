// Stage 69 (Throw Hop): C++ exceptions and SEH in a Windows program. Built with
// clang for the msvc target against our DLLs and Microsoft's STL headers
// (win/tests/build_eh.sh); run with: run ehtest.exe   (prints EH done, failures 0)
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>
#include <exception>

extern "C" __declspec(dllimport) void __stdcall RaiseException(unsigned long, unsigned long, unsigned long, const unsigned long long*);
extern "C" __declspec(dllimport) void* __stdcall CreateThread(void*, size_t, unsigned long (__stdcall*)(void*), void*, unsigned long, unsigned long*);
extern "C" __declspec(dllimport) unsigned long __stdcall WaitForSingleObject(void*, unsigned long);

static int fails, checks;
static void check(bool ok, const char* what) {
    checks++;
    if (!ok) { fails++; printf("EH FAIL %s\n", what); }
}

static int live;                         // objects alive
struct Tracked {
    int v;
    Tracked(int x) : v(x) { live++; }
    Tracked(const Tracked& o) : v(o.v) { live++; }
    ~Tracked() { live--; }
};
struct Base { virtual ~Base() {} virtual const char* name() const { return "base"; } int b = 1; };
struct Mid1 : virtual Base { int m1 = 2; };
struct Mid2 : virtual Base { int m2 = 3; };
struct Diamond : Mid1, Mid2 { const char* name() const override { return "diamond"; } };
struct MyErr : std::runtime_error {
    int code;
    MyErr(const char* s, int c) : std::runtime_error(s), code(c) {}
};
static int copies;
struct Counted {
    int v;
    Counted(int x) : v(x) {}
    Counted(const Counted& o) : v(o.v) { copies++; }
};

__declspec(noinline) static void thrower_int(int x) { Tracked t(x); throw x; }
__declspec(noinline) static void deep(int n) { Tracked t(n); if (!n) throw MyErr("deep", 42); deep(n - 1); }
__declspec(noinline) static void rethrow_inside() {
    try { throw std::string("first"); }
    catch (std::string& s) { s += "+seen"; throw; }
}
__declspec(noinline) static void throw_from_catch() {
    try { throw Tracked(10); }
    catch (Tracked&) { Tracked inner(11); throw Tracked(12); }
}
__declspec(noinline) static int at_out_of_range() { std::vector<int> v(3); return v.at(7); }

static unsigned long __stdcall thread_body(void* p) {
    int* out = (int*)p;
    try { deep(50); } catch (const MyErr& e) { *out = e.code; }
    return 0;
}

static int filter_seen;
static int my_filter(unsigned long code) { filter_seen = (int)code; return code == 0xE0001234 ? 1 : 0; }
static int finally_ran;
__declspec(noinline) static void seh_inner() {
    __try { RaiseException(0xE0001234, 0, 0, nullptr); }
    __finally { finally_ran++; }
}

// (a function with __try has no C++ try)
__declspec(noinline) static void seh_test() {
    filter_seen = 0; finally_ran = 0;
    int got = 0;
    __try { seh_inner(); }
    __except (my_filter(_exception_code())) { got = 1; }
    check(got == 1, "__except");
    check(filter_seen == (int)0xE0001234, "filter saw the code");
    check(finally_ran == 1, "__finally ran");
}

int main() {
    // 1: an int, locals of the throwing frame destroyed
    try { thrower_int(5); check(false, "no throw"); } catch (int x) { check(x == 5, "int value"); }
    check(live == 0, "int: local destroyed");
    // 2: a class caught by a base reference, what()
    try { throw MyErr("boom", 7); }
    catch (const std::exception& e) { check(!strcmp(e.what(), "boom"), "what()"); }
    // 3: 200 frames with a local each
    try { deep(200); } catch (const MyErr& e) { check(e.code == 42, "deep code"); }
    check(live == 0, "deep: 201 locals destroyed");
    // 4: catch (...)
    bool any = false;
    try { throw 3.5; } catch (...) { any = true; }
    check(any, "catch (...)");
    // 5: throw; to an outer catch, same object
    try { rethrow_inside(); } catch (const std::string& s) { check(s == "first+seen", "rethrow keeps the object"); }
    // 6: try/catch inside a catch block
    int inner = 0;
    try { throw 1; }
    catch (int a) {
        try { throw 2; } catch (int b) { inner = a * 10 + b; }
        inner += 100;
    }
    check(inner == 112, "nested try in catch");
    // 7: a new throw out of a catch: the first object is destroyed, the second caught
    try {
        try { throw Tracked(1); }
        catch (Tracked&) { throw Tracked(2); }
    } catch (Tracked& t) { check(t.v == 2, "new throw from catch"); check(live == 1, "first object destroyed"); }
    check(live == 0, "second object destroyed");
    // 7b: the same, the new exception caught by the caller (the catch left by unwinding)
    try { throw_from_catch(); } catch (Tracked& t) { check(t.v == 12 && live == 1, "throw from catch to caller"); }
    check(live == 0, "throw from catch: all destroyed");
    // 7c: throw; inside a try inside the catch, then the object is still there
    int seen = 0;
    try { throw Tracked(20); }
    catch (Tracked& a) {
        try { throw; } catch (Tracked& b) { seen = (&a == &b) + (b.v == 20); }
        seen += a.v == 20 && live == 1;
    }
    check(seen == 3 && live == 0, "throw; caught inside the same catch");
    // 8: by value: one copy
    copies = 0;
    try { throw Counted(9); } catch (Counted c) { check(c.v == 9, "by value"); }
    check(copies <= 2, "copies");
    // 9: a pointer to a derived class with virtual bases, caught as a base pointer
    Diamond* d = new Diamond;
    try { throw d; } catch (Base* b) { check(b == static_cast<Base*>(d) && !strcmp(b->name(), "diamond"), "pointer adjust"); }
    delete d;
    // 10: the STL throws (from msvcp140): out_of_range, invalid_argument
    try { at_out_of_range(); check(false, "at did not throw"); } catch (const std::out_of_range&) { check(true, "vector::at"); }
    try { (void)std::stoi("zebra"); check(false, "stoi did not throw"); } catch (const std::invalid_argument& e) { check(e.what()[0] != 0, "stoi"); }
    // 11: exception_ptr kept and thrown again later
    std::exception_ptr ep;
    try { throw MyErr("kept", 11); } catch (...) { ep = std::current_exception(); }
    check((bool)ep, "current_exception");
    try { std::rethrow_exception(ep); } catch (const MyErr& e) { check(e.code == 11 && !strcmp(e.what(), "kept"), "rethrow_exception"); }
    try { std::rethrow_exception(std::make_exception_ptr(std::string("made"))); } catch (const std::string& s) { check(s == "made", "make_exception_ptr"); }
    ep = nullptr;
    // 12: in another thread
    int tcode = 0;
    void* th = CreateThread(nullptr, 0, thread_body, &tcode, 0, nullptr);
    WaitForSingleObject(th, 0xFFFFFFFF);
    check(tcode == 42, "thread");
    // 13: SEH: __except with a filter, __finally on the way
    seh_test();
    // 14: uncaught_exceptions inside a destructor while unwinding
    struct Probe { int* out; ~Probe() { *out = std::uncaught_exceptions(); } };
    int during = -1;
    try { Probe p{&during}; throw 1; } catch (int) {}
    check(during == 1, "uncaught_exceptions while unwinding");
    check(std::uncaught_exceptions() == 0, "uncaught_exceptions after");
    // 15: many in a row (state kept right)
    int sum = 0;
    for (int i = 0; i < 2000; i++) { try { if (i & 1) throw i; else throw MyErr("x", i); } catch (int v) { sum += v; } catch (const MyErr& e) { sum += e.code; } }
    check(sum == 1999 * 2000 / 2, "2000 throws");
    check(live == 0, "nothing left alive");
    printf("EH done, failures %d of %d\n", fails, checks);
    fflush(stdout);
    return fails;
}

// What a Visual C++ program gets from its static start-up library
extern "C" int _fltused = 0;
extern "C" const void* px_tiv[2] = {nullptr, nullptr};       // type_info's vtable (RTTI points at it)
#pragma comment(linker, "/alternatename:??_7type_info@@6B@=px_tiv")
extern "C" int mainCRTStartup() { int r = main(); exit(r); }
