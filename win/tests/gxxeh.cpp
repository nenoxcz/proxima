// Stage 75: C++ exceptions in a program built by GCC (mingw-w64), which unwinds with
// Windows' SEH calls (RtlUnwindEx from its handler), as DXVK's libraries do.
// Prints "GXXEH done, failures N of M"; the exit code is N.
#include <cstdio>
#include <stdexcept>
#include <string>
#include <thread>

static int fails, checks, dtors;
static void check(bool ok, const char* what) { checks++; if (!ok) { fails++; std::printf("GXXEH FAIL %s\n", what); } }
struct Guard { ~Guard() { dtors++; } };

__attribute__((noinline)) static void deep(int n) {
    Guard g;
    if (n == 0) throw std::runtime_error("from the bottom");
    deep(n - 1);
}

int main() {
    try { deep(5); check(false, "thrown"); }
    catch (const std::runtime_error& e) { check(std::string(e.what()) == "from the bottom", "what()"); }
    check(dtors == 6, "destructors ran on the way out");
    try {
        try { throw 42; }
        catch (int v) { check(v == 42, "an int"); throw; }
    } catch (...) { check(true, "rethrown"); }
    bool caught = false;
    std::thread t([&] { try { deep(3); } catch (const std::exception&) { caught = true; } });
    t.join();
    check(caught, "on another thread");
    std::printf("GXXEH done, failures %d of %d\n", fails, checks);
    return fails;
}
