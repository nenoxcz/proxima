// cxxtest.cpp - C++ on Proxima: LLVM's libc++, libc++abi and libunwind on
// top of mlibc. Containers, strings, exceptions, iostream, threads,
// mutex/condition_variable, atomics, chrono, global constructors and
// thread_local objects with destructors.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <numeric>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

static int fails;
static void check(const char* what, bool ok) {
    std::printf("CXX %s %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) fails++;
}

// A global object: its constructor must run before main
struct Global {
    int value;
    Global() : value(1234) {}
};
static Global global;

// thread_local with a destructor: runs when each thread ends
static std::atomic<int> tl_destroyed{0};
struct TlCounter {
    int n = 0;
    ~TlCounter() { tl_destroyed.fetch_add(1); }
};
static thread_local TlCounter tl;

struct MyError : std::runtime_error {
    int code;
    MyError(int c) : std::runtime_error("my error"), code(c) {}
};

static int deep_throw(int depth) {
    std::string keep(64, 'x');   // destructors must run while unwinding
    if (depth == 0) throw MyError(42);
    return deep_throw(depth - 1) + (int)keep.size();
}

int main() {
    std::printf("CXX start\n");
    check("global constructor ran", global.value == 1234);

    std::vector<int> v(10000);
    std::iota(v.begin(), v.end(), 0);
    std::reverse(v.begin(), v.end());
    std::sort(v.begin(), v.end());
    check("vector sort", std::is_sorted(v.begin(), v.end()) && v[9999] == 9999);

    std::map<std::string, int> m;
    std::unordered_map<int, std::string> um;
    for (int i = 0; i < 1000; i++) {
        m["key" + std::to_string(i)] = i;
        um[i] = std::to_string(i * 2);
    }
    check("map and unordered_map", m["key500"] == 500 && um[321] == "642" && m.size() == 1000);

    std::string s = "Proxima";
    s += " OS";
    check("string", s.find("OS") == 8 && s.substr(0, 7) == "Proxima");

    bool caught = false;
    try {
        deep_throw(20);
    } catch (const MyError& e) {
        caught = e.code == 42 && std::string(e.what()) == "my error";
    }
    check("exception through 20 frames", caught);

    bool caught2 = false;
    try {
        std::vector<int> small(3);
        (void)small.at(10);
    } catch (const std::out_of_range&) {
        caught2 = true;
    }
    check("std::out_of_range from at()", caught2);

    auto up = std::make_unique<std::vector<int>>(100, 7);
    auto sp = std::make_shared<std::string>("shared");
    std::weak_ptr<std::string> wp = sp;
    check("unique_ptr, shared_ptr, weak_ptr", up->at(99) == 7 && wp.lock() && *wp.lock() == "shared");

    std::function<int(int)> f = [k = 3](int x) { return x * k; };
    check("std::function and lambda", f(14) == 42);

    std::ostringstream os;
    os << "pi " << 3.5 << " n " << 42;
    check("ostringstream", os.str() == "pi 3.5 n 42");

    std::cout << "CXX hello from std::cout, " << 7 * 6 << std::endl;

    // Threads
    std::mutex mtx;
    long counter = 0;
    std::atomic<long> acounter{0};
    std::vector<std::thread> ts;
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 4; i++)
        ts.emplace_back([&] {
            tl.n++;
            for (int k = 0; k < 20000; k++) {
                std::lock_guard<std::mutex> g(mtx);
                counter++;
                acounter++;
            }
        });
    for (auto& t : ts) t.join();
    auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
    check("std::thread x4 with mutex", counter == 80000 && acounter == 80000);
    check("thread_local destructors ran in each thread", tl_destroyed.load() == 4);
    std::printf("CXX 4 threads x 20000 locked adds: %lld us\n", (long long)us);

    std::condition_variable cv;
    bool ready = false;
    int got = 0;
    std::thread waiter([&] {
        std::unique_lock<std::mutex> lk(mtx);
        cv.wait(lk, [&] { return ready; });
        got = 99;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    {
        std::lock_guard<std::mutex> g(mtx);
        ready = true;
    }
    cv.notify_one();
    waiter.join();
    check("condition_variable", got == 99);

    bool thread_exc = false;
    std::thread thrower([&] {
        try { throw std::logic_error("in a thread"); }
        catch (const std::logic_error&) { thread_exc = true; }
    });
    thrower.join();
    check("exception inside a thread", thread_exc);

    std::printf("CXX hardware threads %u\n", std::thread::hardware_concurrency());
    std::printf("CXX done, failures %d\n", fails);
    return fails;
}
