// Stage 69: an exception nothing catches. Expect the type and what() and exit code 3.
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
__declspec(noinline) static void go() { throw std::runtime_error("nobody catches this"); }
int main() { go(); return 0; }
extern "C" int _fltused = 0;
extern "C" const void* px_tiv[2] = {nullptr, nullptr};
#pragma comment(linker, "/alternatename:??_7type_info@@6B@=px_tiv")
extern "C" int mainCRTStartup() { int r = main(); exit(r); }
