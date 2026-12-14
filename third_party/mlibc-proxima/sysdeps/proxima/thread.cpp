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
              PX_VM_MAP = 36, PX_VM_UNMAP = 37, PX_VM_WRITE = 1, PX_VM_SMALL = 4 };

constexpr size_t GUARD = 4096;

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
	if (!*stack_size) *stack_size = DEFAULT_STACK;
	*stack_size = (*stack_size + 4095) & ~size_t(4095);
	if (!*stack) {
		// Our own stack: 4 KB pages only (a stack touches only its top, so a
		// 2 MB page would be mostly waste), with an unmapped guard page below
		// it. guard_size != 0 marks it as ours: ThreadExit gives it back.
		long r = sc(PX_VM_MAP, 0, (long)(*stack_size + GUARD), PX_VM_WRITE | PX_VM_SMALL);
		if (r < 0) return (int)-r;
		if (r == 0) return ENOMEM;
		sc(PX_VM_UNMAP, r, GUARD);
		*guard_size = GUARD;
		*stack_base = (void *)(r + GUARD);
	} else {
		*guard_size = 0;   // the caller's stack stays the caller's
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

// The kernel gives back the stack PrepareStack made once the thread is off it.
// Nothing reads it after this: pthread_join reads the result from the TCB.
extern "C" void proxima_malloc_flush();

[[noreturn]] void Sysdeps<ThreadExit>::operator()() {
	// Blocks the thread kept for quick reuse go back to the shared allocator.
	proxima_malloc_flush();
	auto tcb = mlibc::get_current_tcb();
	if (tcb && tcb->guardSize && tcb->stackAddr)
		sc(PX_THREAD_EXIT, (long)tcb->stackAddr, (long)tcb->stackSize);
	sc(PX_THREAD_EXIT);
	__builtin_unreachable();
}

// Each Proxima thread has its own id; the first thread's id is the program's.
pid_t Sysdeps<GetTid>::operator()() { return (pid_t)sc(PX_GETPID); }

// Thread names: Proxima keeps none yet, so naming succeeds and reads back empty
int Sysdeps<ThreadSetname>::operator()(void *, const char *) { return 0; }
int Sysdeps<ThreadGetname>::operator()(void *, char *name, size_t size) {
	if (size) name[0] = 0;
	return 0;
}
pid_t Sysdeps<FutexTid>::operator()() { return (pid_t)sc(PX_GETPID); }

} // namespace mlibc
