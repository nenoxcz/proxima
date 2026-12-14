// Proxima OS: a per-thread front cache for malloc and free.
//
// mlibc's allocator (frigg's sharded slab) is already per-thread, but one
// malloc + free pair walks about ten out-of-line calls. This file keeps the
// last few freed blocks of each size class in plain thread-local lists, so
// the common case is a pop or a push with no call at all.
//
// Blocks in the cache stay allocated as far as the slab knows. Anything the
// cache can't take goes to the slab as before, and a thread hands its cache
// back to the slab when it exits (proxima_malloc_flush, called from
// ThreadExit in thread.cpp).
//
// Large blocks (above the slab's 32 KB classes) are mapped and unmapped on
// every malloc and free. The cache keeps a few of those too, so a program
// that reuses a 256 KB buffer stops paying for vm_map, vm_unmap and the
// page faults each time.
//
// Patch 0004 leaves mlibc's own malloc and free out under MLIBC_PROXIMA_MALLOC.

#include <stddef.h>
#include <stdint.h>
#include <mlibc/allocator.hpp>
#include <mlibc/global-config.hpp>
#include <mlibc/debug.hpp>

namespace {

using Traits = frg::slab_policy_traits<ShardedSlabPolicy>;

constexpr unsigned int num_classes = Traits::num_buckets;           // 8 B .. 32 KB
constexpr size_t max_small = Traits::max_bucket_size;
constexpr size_t chunk_boundary = MemoryPool::chunk_boundary;

// The slab's classes are powers of two from 8 bytes.
static_assert(Traits::bucket_to_size(0) == 8);
static_assert(Traits::bucket_to_size(1) == 16);
static_assert(Traits::bucket_to_size(5) == 256);
static_assert(max_small == size_t(8) << (num_classes - 1));

// How many blocks each class may keep: 64 blocks, and no more than 64 KB.
constexpr uint32_t class_limit(unsigned int c) {
	size_t sz = size_t(8) << c;
	size_t n = (64 * 1024) / sz;
	if (n > 64) n = 64;
	if (n < 2) n = 2;
	return (uint32_t)n;
}

// Large blocks: up to 4 per thread, each at most 4 MB.
constexpr unsigned int large_slots = 4;
constexpr size_t large_max = 4 << 20;

struct FreeNode { FreeNode *next; };

struct LargeSlot {
	void *ptr;
	size_t cap;
};

struct FrontCache {
	MemoryPool *pool;      // this thread's slab pool, once something needed it
	FreeNode *head[num_classes];
	uint32_t count[num_classes];
	LargeSlot large[large_slots];
	uint32_t large_next;   // round-robin victim when all slots are full
};

// constinit and all-zero, so this is plain initial-exec TLS with no guard.
constinit thread_local FrontCache cache{};

[[gnu::noinline]] MemoryPool *pool_slow() {
	MemoryPool *pool = &getMemoryPool();
	cache.pool = pool;
	return pool;
}

inline MemoryPool &pool_of(FrontCache &fc) {
	MemoryPool *pool = fc.pool;
	if (__builtin_expect(pool != nullptr, 1)) return *pool;
	return *pool_slow();
}

inline unsigned int class_of(size_t size) {
	if (size <= 8) return 0;
	return (unsigned int)(64 - __builtin_clzl(size - 1)) - 3;
}

// 0: not read yet, 1: off, 2: MLIBC_DEBUG_MALLOC is set.
int debug_state = 0;

[[gnu::noinline]] bool read_debug() {
	bool on = mlibc::globalConfig().debugMalloc;
	__atomic_store_n(&debug_state, on ? 2 : 1, __ATOMIC_RELAXED);
	return on;
}

inline bool debug_malloc() {
	int s = __atomic_load_n(&debug_state, __ATOMIC_RELAXED);
	if (__builtin_expect(s == 1, 1)) return false;
	if (s == 2) return true;
	return read_debug();
}

[[gnu::noinline]] void *large_malloc(size_t size) {
	FrontCache &fc = cache;
	for (unsigned int i = 0; i < large_slots; i++) {
		LargeSlot &s = fc.large[i];
		// Take a cached block that fits without wasting more than half of it.
		if (s.ptr && s.cap >= size && s.cap / 2 <= size) {
			void *p = s.ptr;
			s.ptr = nullptr;
			return p;
		}
	}
	return pool_of(fc).allocate(size);
}

[[gnu::noinline]] void large_free(void *p, size_t cap) {
	FrontCache &fc = cache;
	if (cap <= large_max) {
		for (unsigned int i = 0; i < large_slots; i++) {
			if (!fc.large[i].ptr) {
				fc.large[i] = {p, cap};
				return;
			}
		}
		// All slots are in use: give the oldest back and keep this one.
		unsigned int v = fc.large_next++ % large_slots;
		void *old = fc.large[v].ptr;
		fc.large[v] = {p, cap};
		pool_of(fc).deallocate(old);
		return;
	}
	pool_of(fc).deallocate(p);
}

[[gnu::noinline]] void slow_free(void *p) {
	MemoryPool &pool = pool_of(cache);
	// Over-aligned blocks (posix_memalign with a 256 KB alignment) keep their
	// bookkeeping elsewhere: give those straight back.
	if (((uintptr_t)p & (chunk_boundary - 1)) == 0) {
		pool.deallocate(p);
		return;
	}
	size_t cap = pool.get_size(p);
	if (cap > max_small) {
		large_free(p, cap);
		return;
	}
	unsigned int c = class_of(cap);
	FrontCache &fc = cache;
	if (fc.count[c] >= class_limit(c)) {
		pool.deallocate(p);
		return;
	}
	auto n = static_cast<FreeNode *>(p);
	n->next = fc.head[c];
	fc.head[c] = n;
	fc.count[c]++;
}

} // namespace

extern "C" void *malloc(size_t size) {
	void *p;
	if (__builtin_expect(size <= max_small, 1)) {
		unsigned int c = class_of(size);
		FrontCache &fc = cache;
		FreeNode *n = fc.head[c];
		if (__builtin_expect(n != nullptr, 1)) {
			fc.head[c] = n->next;
			fc.count[c]--;
			p = n;
		} else {
			p = pool_of(fc).allocate(size);
		}
	} else {
		p = large_malloc(size);
	}
	if (__builtin_expect(debug_malloc(), 0))
		mlibc::infoLogger() << "mlibc (PID ?): malloc() returns " << p << frg::endlog;
	return p;
}

extern "C" void free(void *p) {
	if (__builtin_expect(debug_malloc(), 0))
		mlibc::infoLogger() << "mlibc (PID ?): free() on " << p << frg::endlog;
	if (!p)
		return;
	// The common case, with no call: a slab block whose class has room.
	FrontCache &fc = cache;
	MemoryPool *pool = fc.pool;
	if (__builtin_expect(pool && ((uintptr_t)p & (chunk_boundary - 1)), 1)) {
		size_t cap = pool->get_size(p);
		if (cap <= max_small) {
			unsigned int c = class_of(cap);
			if (fc.count[c] < class_limit(c)) {
				auto n = static_cast<FreeNode *>(p);
				n->next = fc.head[c];
				fc.head[c] = n;
				fc.count[c]++;
				return;
			}
		}
	}
	slow_free(p);
}

// Hands every cached block back to the slab. ThreadExit calls this.
extern "C" void proxima_malloc_flush() {
	FrontCache &fc = cache;
	MemoryPool &pool = pool_of(fc);
	for (unsigned int c = 0; c < num_classes; c++) {
		FreeNode *n = fc.head[c];
		while (n) {
			FreeNode *next = n->next;
			pool.deallocate(n);
			n = next;
		}
		fc.head[c] = nullptr;
		fc.count[c] = 0;
	}
	for (unsigned int i = 0; i < large_slots; i++) {
		if (fc.large[i].ptr) pool.deallocate(fc.large[i].ptr);
		fc.large[i] = {nullptr, 0};
	}
}
