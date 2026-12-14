// Threads for mlibc on Proxima OS (pthread_create and friends).
//
// The kernel's SYS_THREAD_CREATE (30) starts a thread of this program at a
// function, on a stack, with one argument in rdi, the stack set up as if the
// function had just been called. So no assembly is needed: the new thread
// starts in proxima_thread_start with a pointer to a small frame that
// PrepareStack left at the top of its stack.
//
// The start routine follows mlibc's astral port (sysdeps/astral/threading,
// MIT): set the thread pointer, wait until the creator has written our tid,
// then run the thread function.
#include <abi-bits/errno.h>
#include <bits/ensure.h>
#include <mlibc/all-sysdeps.hpp>
#include <mlibc/tcb.hpp>
#include <mlibc/threads.hpp>
#include <stdint.h>

namespace {

enum : long { PX_GETPID = 9, PX_THREAD_CREATE = 30, PX_THREAD_EXIT = 31,
              PX_VM_MAP = 36, PX_VM_WRITE = 1 };

inline long sc(long n, long a = 0, long b = 0, long c = 0) {
	long ret;
	asm volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory");
	return ret;
}

constexpr size_t DEFAULT_STACK = 0x100000;   // 1MB, like a small Linux thread

struct Frame { void *entry; void *tp; void *arg; void *pad; };   // 32 bytes, 16-aligned

extern "C" [[noreturn]] void proxima_thread_start(Frame *f) {
	if (mlibc::sysdep<TpSet>(f->tp))
		__ensure(!"failed to set tcb for new thread");
	auto tcb = mlibc::tp_to_tcb(f->tp);

	while (__atomic_load_n(&tcb->tid, __ATOMIC_RELAXED) == 0)
		mlibc::sysdep<FutexWait>(&tcb->tid, 0, nullptr);

	__atomic_fetch_or(&tcb->cancelBits, tcbCancelEnableBit, __ATOMIC_RELAXED);
	tcb->invokeThreadFunc(f->entry, f->arg);
	mlibc::thread_exit(tcb->returnValue);
}

} // namespace

namespace mlibc {

int Sysdeps<PrepareStack>::operator()(void **stack, void *entry, void *arg, void *tp,
		size_t *stack_size, size_t *guard_size, void **stack_base) {
	*guard_size = 0;   // no guard page yet: the stack sits in fresh mapped memory
	if (!*stack_size) *stack_size = DEFAULT_STACK;
	*stack_size = (*stack_size + 4095) & ~size_t(4095);
	if (!*stack) {
		long r = sc(PX_VM_MAP, 0, (long)*stack_size, PX_VM_WRITE);
		if (r < 0) return (int)-r;
		if (r == 0) return ENOMEM;
		*stack_base = (void *)r;
	} else {
		*stack_base = *stack;
	}
	uintptr_t top = ((uintptr_t)*stack_base + *stack_size) & ~uintptr_t(15);
	Frame *f = (Frame *)(top - sizeof(Frame));
	f->entry = entry;
	f->tp = tp;
	f->arg = arg;
	f->pad = nullptr;
	*stack = f;   // the thread's stack starts just below its frame
	return 0;
}

int Sysdeps<Clone>::operator()(void *tp, pid_t *pid_out, void *stack) {
	(void)tp;   // the new thread sets it first thing
	long r = sc(PX_THREAD_CREATE, (long)proxima_thread_start, (long)stack, (long)stack);
	if (r < 0) return (int)-r;
	*pid_out = (pid_t)r;
	return 0;
}

[[noreturn]] void Sysdeps<ThreadExit>::operator()() {
	sc(PX_THREAD_EXIT);
	__builtin_unreachable();
}

// Each Proxima thread has its own id; the first thread's id is the program's.
pid_t Sysdeps<GetTid>::operator()() { return (pid_t)sc(PX_GETPID); }
pid_t Sysdeps<FutexTid>::operator()() { return (pid_t)sc(PX_GETPID); }

} // namespace mlibc
