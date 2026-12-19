// mlibc on Proxima OS: each function mlibc needs from the system, done with
// Proxima's own system calls (kernel/include/syscall.h).
//
// Files: mlibc's fd 0, 1, 2 are the terminal; mlibc fd N >= 3 is kernel
// file N - 3. Errors come back from the kernel as -errno with the same
// numbers Linux uses, so they pass straight through.
#include <abi-bits/errno.h>
#include <abi-bits/fcntl.h>
#include <abi-bits/vm-flags.h>
#include <bits/ensure.h>
#include <dirent.h>
#include <limits.h>
#include <stddef.h>
#include <mlibc/all-sysdeps.hpp>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

namespace {

enum : long {
	PX_EXIT = 2, PX_OPEN = 3, PX_READ = 4, PX_CLOSE = 5, PX_SLEEP = 6,
	PX_GETPID = 9, PX_YIELD = 10, PX_CREATE = 13, PX_FWRITE = 14,
	PX_FUTEX_WAIT = 32, PX_FUTEX_WAKE = 33,
	PX_SET_FS = 35, PX_VM_MAP = 36, PX_VM_UNMAP = 37, PX_VM_PROTECT = 38,
	PX_NCPU = 34,
	PX_SEEK = 39, PX_CLOCK = 40, PX_FSTAT = 41, PX_CONSOLE_WRITE = 42,
	PX_UNLINK = 15, PX_MKDIR = 43, PX_RMDIR = 44, PX_RENAME = 45, PX_STAT = 46,
	PX_READDIR = 47, PX_CHDIR = 48, PX_GETCWD = 49, PX_FSYNC = 50,
	PX_GETRANDOM = 77,
};
constexpr int PX_VM_WRITE = 1, PX_VM_FIXED = 2, PX_VM_EXEC = 8;
constexpr int FIRST_FILE = 3;   // mlibc fd of kernel file 0

struct px_stat { unsigned long size; unsigned int kind, attr; };

inline long sc(long n, long a = 0, long b = 0, long c = 0) {
	long ret;
	asm volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory");
	return ret;
}

// The kernel takes paths as they are: absolute, or from the working
// directory it keeps for the program
inline const char *kpath(const char *p) { return p; }

// One record of PX_READDIR (kernel/include/syscall.h)
struct px_dirent {
	unsigned long ino;
	unsigned int next;
	unsigned short reclen;
	unsigned char type, namelen;
	char name[];
};

// Memory is always readable; write and run are never granted together (W^X:
// the kernel refuses PROT_WRITE|PROT_EXEC)
inline int vm_prot(int prot) {
	return ((prot & PROT_WRITE) ? PX_VM_WRITE : 0) | ((prot & PROT_EXEC) ? PX_VM_EXEC : 0);
}

void fill_stat(struct stat *st, unsigned long size, bool terminal, unsigned kind = 1, unsigned attr = 0) {
	memset(st, 0, sizeof(*st));
	st->st_mode = terminal ? (S_IFCHR | 0620) : kind == 3 ? (S_IFDIR | 0755) : (S_IFREG | 0644);
	if (attr & 1) st->st_mode &= ~0222;   // read-only
	st->st_size = (off_t)size;
	st->st_nlink = 1;
	st->st_blksize = 4096;
	st->st_blocks = (blkcnt_t)((size + 511) / 512);
}

} // namespace

namespace mlibc {

void Sysdeps<LibcLog>::operator()(const char *message) {
	sc(PX_CONSOLE_WRITE, (long)message, (long)strlen(message));
	sc(PX_CONSOLE_WRITE, (long)"\n", 1);
}

void Sysdeps<LibcPanic>::operator()() {
	sysdep<LibcLog>("mlibc: panic");
	sysdep<Exit>(-1);
}

void Sysdeps<Exit>::operator()(int status) {
	(void)status;
	sc(PX_EXIT);
	__builtin_unreachable();
}

pid_t Sysdeps<GetPid>::operator()() { return (pid_t)sc(PX_GETPID); }

// sched_yield: give the core to the next thread waiting on it
void Sysdeps<Yield>::operator()() { sc(PX_YIELD); }

// Values mlibc can't know by itself; EINVAL lets it use its own defaults
int Sysdeps<Sysconf>::operator()(int num, long *ret) {
	switch (num) {
	case _SC_NPROCESSORS_ONLN:
	case _SC_NPROCESSORS_CONF:
		*ret = sc(PX_NCPU);
		return *ret > 0 ? 0 : EINVAL;
	default:
		return EINVAL;
	}
}

int Sysdeps<TpSet>::operator()(void *pointer) {
	long r = sc(PX_SET_FS, (long)pointer);
	return r < 0 ? (int)-r : 0;
}

// --- Memory ---

int Sysdeps<AnonAllocate>::operator()(size_t size, void **pointer) {
	long r = sc(PX_VM_MAP, 0, (long)size, PX_VM_WRITE);
	if (r < 0) return (int)-r;
	*pointer = (void *)r;
	return 0;
}

int Sysdeps<AnonFree>::operator()(void *pointer, size_t size) {
	long r = sc(PX_VM_UNMAP, (long)pointer, (long)size);
	return r < 0 ? (int)-r : 0;
}

int Sysdeps<VmMap>::operator()(void *hint, size_t size, int prot, int flags, int fd, off_t offset, void **window) {
	(void)fd; (void)offset;
	if (!(flags & MAP_ANONYMOUS)) return ENODEV;   // file mappings: not yet
	int p = vm_prot(prot) | ((flags & MAP_FIXED) ? PX_VM_FIXED : 0);
	long r = sc(PX_VM_MAP, (flags & MAP_FIXED) ? (long)hint : 0, (long)size, p);
	if (r < 0) return (int)-r;
	*window = (void *)r;
	return 0;
}

int Sysdeps<VmUnmap>::operator()(void *pointer, size_t size) {
	long r = sc(PX_VM_UNMAP, (long)pointer, (long)size);
	return r < 0 ? (int)-r : 0;
}

int Sysdeps<VmProtect>::operator()(void *pointer, size_t size, int prot) {
	long r = sc(PX_VM_PROTECT, (long)pointer, (long)size, vm_prot(prot));
	return r < 0 ? (int)-r : 0;
}

// --- Futex and time ---

int Sysdeps<FutexWait>::operator()(int *pointer, int expected, const struct timespec *time) {
	long ms = 0;   // 0: no limit
	if (time) {
		ms = (long)time->tv_sec * 1000 + (time->tv_nsec + 999999) / 1000000;
		if (ms <= 0) ms = 1;
	}
	long r = sc(PX_FUTEX_WAIT, (long)pointer, (long)(unsigned)expected, ms);
	return r < 0 ? (int)-r : 0;
}

int Sysdeps<FutexWake>::operator()(int *pointer, bool all) {
	long r = sc(PX_FUTEX_WAKE, (long)pointer, all ? INT_MAX : 1);
	return r < 0 ? (int)-r : 0;
}

// The kernel's read-only time page (like Linux's vDSO): TSC at boot, the
// TSC-to-ns multiplier and the real time at boot. Reading the clock is then
// rdtsc and one multiply, with no system call.
static inline long fast_ns(int real) {
	const volatile unsigned long *t = (const volatile unsigned long *)0x7FFF00000000UL;
	unsigned long mult = t[3];
	unsigned long epoch = real ? t[4] : 0;
	if (!mult || (real && !epoch)) return -1;
	unsigned int lo, hi;
	asm volatile("rdtsc" : "=a"(lo), "=d"(hi));
	unsigned long d = (((unsigned long)hi << 32) | lo) - t[0];
	return (long)(epoch + (unsigned long)(((unsigned __int128)d * mult) >> 32));
}

int Sysdeps<ClockGet>::operator()(int clock, time_t *secs, long *nanos) {
	int real = clock == CLOCK_REALTIME || clock == CLOCK_REALTIME_COARSE;
	long ns = fast_ns(real);
	if (ns < 0) ns = sc(PX_CLOCK, real ? 0 : 1);   // first real-time read sets the page
	*secs = ns / 1000000000L;
	*nanos = ns % 1000000000L;
	return 0;
}

int Sysdeps<Sleep>::operator()(clockid_t, time_t *secs, long *nanos) {
	long ms = (long)*secs * 1000 + (*nanos + 999999) / 1000000;
	while (ms > 0) {   // the kernel takes up to 10 minutes per call
		long part = ms > 600000 ? 600000 : ms;
		sc(PX_SLEEP, part);
		ms -= part;
	}
	*secs = 0;
	*nanos = 0;
	return 0;
}

// --- Files ---

int Sysdeps<Isatty>::operator()(int fd) {
	return fd >= 0 && fd < FIRST_FILE ? 0 : ENOTTY;
}

int Sysdeps<Open>::operator()(const char *pathname, int flags, mode_t, int *fd) {
	long r;
	int acc = flags & O_ACCMODE;
	if (acc == O_RDONLY) {
		r = sc(PX_OPEN, (long)kpath(pathname));
	} else if (acc == O_WRONLY && (flags & (O_CREAT | O_APPEND | O_TRUNC))) {
		// Files are written in one go from the start, or appended to
		r = sc(PX_CREATE, (long)kpath(pathname), (flags & O_APPEND) ? 1 : 0);
	} else {
		return EINVAL;    // read+write on one fd: not yet
	}
	if (r < 0) return (int)-r;
	*fd = (int)r + FIRST_FILE;
	return 0;
}

int Sysdeps<Close>::operator()(int fd) {
	if (fd >= 0 && fd < FIRST_FILE) return 0;
	long r = sc(PX_CLOSE, fd - FIRST_FILE);
	return r < 0 ? (int)-r : 0;
}

// Saves so far are safe from a power cut (close itself does not wait for
// the disk). A file still open for writing is saved first.
int Sysdeps<Fsync>::operator()(int fd) {
	if (fd < 0) return EBADF;
	if (fd < FIRST_FILE) return 0;    // the terminal
	long r = sc(PX_FSYNC, fd - FIRST_FILE);
	return r < 0 ? (int)-r : 0;
}

int Sysdeps<Fdatasync>::operator()(int fd) { return Sysdeps<Fsync>{}(fd); }

void Sysdeps<Sync>::operator()() { sc(PX_FSYNC, -1); }

// getentropy() and getrandom(): the kernel's ChaCha20 generator (stage 43),
// 256 bytes a call at most
int Sysdeps<GetEntropy>::operator()(void *buffer, size_t length) {
	unsigned char *p = (unsigned char *)buffer;
	while (length) {
		long want = length > 256 ? 256 : (long)length;
		long r = sc(PX_GETRANDOM, (long)p, want);
		if (r != want) return EIO;
		p += want;
		length -= (size_t)want;
	}
	return 0;
}

int Sysdeps<Read>::operator()(int fd, void *buf, size_t count, ssize_t *bytes_read) {
	if (fd == 0) { *bytes_read = 0; return 0; }    // no keyboard input yet
	if (fd < FIRST_FILE) return EBADF;
	long r = sc(PX_READ, fd - FIRST_FILE, (long)buf, (long)count);
	if (r < 0) return (int)-r;
	*bytes_read = r;
	return 0;
}

int Sysdeps<Write>::operator()(int fd, const void *buf, size_t count, ssize_t *bytes_written) {
	long r;
	if (fd == 1 || fd == 2) r = sc(PX_CONSOLE_WRITE, (long)buf, (long)count);
	else if (fd < FIRST_FILE) return EBADF;
	else r = sc(PX_FWRITE, fd - FIRST_FILE, (long)buf, (long)count);
	if (r < 0) return (int)-r;
	*bytes_written = r;
	return 0;
}

int Sysdeps<Seek>::operator()(int fd, off_t offset, int whence, off_t *new_offset) {
	if (fd >= 0 && fd < FIRST_FILE) return ESPIPE;
	long r = sc(PX_SEEK, fd - FIRST_FILE, (long)offset, whence);
	if (r < 0) return (int)-r;
	*new_offset = (off_t)r;
	return 0;
}

int Sysdeps<Stat>::operator()(fsfd_target fsfdt, int fd, const char *path, int flags, struct stat *statbuf) {
	(void)flags;
	px_stat ps;
	if (fsfdt == fsfd_target::fd || (fsfdt == fsfd_target::fd_path && (!path || !*path))) {
		if (fd >= 0 && fd < FIRST_FILE) { fill_stat(statbuf, 0, true); return 0; }
		long r = sc(PX_FSTAT, fd - FIRST_FILE, (long)&ps);
		if (r < 0) return (int)-r;
		fill_stat(statbuf, ps.size, false, ps.kind, ps.attr);
		return 0;
	}
	if (fsfdt == fsfd_target::fd_path && fd != AT_FDCWD && path[0] != '/') return ENOSYS;
	long r = sc(PX_STAT, (long)kpath(path), (long)&ps);
	if (r < 0) return (int)-r;
	fill_stat(statbuf, ps.size, false, ps.kind, ps.attr);
	return 0;
}

// --- Directories ---

int Sysdeps<OpenDir>::operator()(const char *path, int *handle) {
	long k = sc(PX_OPEN, (long)kpath(path));
	if (k < 0) return (int)-k;
	px_stat ps;
	if (sc(PX_FSTAT, k, (long)&ps) < 0 || ps.kind != 3) {
		sc(PX_CLOSE, k);
		return ENOTDIR;
	}
	*handle = (int)k + FIRST_FILE;
	return 0;
}

// The kernel's records turned into struct dirent ones. A dirent record is
// at most 8 bytes longer than the kernel's (each at least 24), so asking
// for three quarters of the room always fits.
int Sysdeps<ReadEntries>::operator()(int handle, void *buffer, size_t max_size, size_t *bytes_read) {
	if (handle < FIRST_FILE) return ENOTDIR;
	size_t ask = max_size / 4 * 3;
	if (ask > 4096) ask = 4096;
	alignas(8) char tmp[4096];
	long r = sc(PX_READDIR, handle - FIRST_FILE, (long)tmp, (long)ask);
	if (r < 0) return (int)-r;
	size_t in = 0, out = 0;
	char *dst = (char *)buffer;
	while (in < (size_t)r) {
		px_dirent *k = (px_dirent *)(tmp + in);
		size_t rl = (offsetof(struct dirent, d_name) + k->namelen + 1 + 7) & ~(size_t)7;
		if (out + rl > max_size) break;
		struct dirent *d = (struct dirent *)(dst + out);
		d->d_ino = k->ino;
		d->d_off = k->next;
		d->d_reclen = (unsigned short)rl;
		d->d_type = k->type == 3 ? DT_DIR : DT_REG;
		memcpy(d->d_name, k->name, k->namelen);
		d->d_name[k->namelen] = 0;
		out += rl;
		in += k->reclen;
	}
	*bytes_read = out;
	return 0;
}

int Sysdeps<Mkdir>::operator()(const char *path, mode_t) {
	long r = sc(PX_MKDIR, (long)kpath(path));
	return r < 0 ? (int)-r : 0;
}

int Sysdeps<Mkdirat>::operator()(int dirfd, const char *path, mode_t mode) {
	if (dirfd != AT_FDCWD && path[0] != '/') return ENOSYS;
	return Sysdeps<Mkdir>{}(path, mode);
}

int Sysdeps<Rmdir>::operator()(const char *path) {
	long r = sc(PX_RMDIR, (long)kpath(path));
	return r < 0 ? (int)-r : 0;
}

int Sysdeps<Unlinkat>::operator()(int dirfd, const char *path, int flags) {
	if (dirfd != AT_FDCWD && path[0] != '/') return ENOSYS;
	long r = sc((flags & AT_REMOVEDIR) ? PX_RMDIR : PX_UNLINK, (long)kpath(path));
	return r < 0 ? (int)-r : 0;
}

int Sysdeps<Rename>::operator()(const char *path, const char *new_path) {
	long r = sc(PX_RENAME, (long)kpath(path), (long)kpath(new_path));
	return r < 0 ? (int)-r : 0;
}

int Sysdeps<Renameat>::operator()(int olddirfd, const char *old_path, int newdirfd, const char *new_path) {
	if ((olddirfd != AT_FDCWD && old_path[0] != '/') || (newdirfd != AT_FDCWD && new_path[0] != '/'))
		return ENOSYS;
	return Sysdeps<Rename>{}(old_path, new_path);
}

int Sysdeps<GetCwd>::operator()(char *buffer, size_t size) {
	long r = sc(PX_GETCWD, (long)buffer, (long)size);
	return r < 0 ? (int)-r : 0;
}

int Sysdeps<Chdir>::operator()(const char *path) {
	long r = sc(PX_CHDIR, (long)kpath(path));
	return r < 0 ? (int)-r : 0;
}

int Sysdeps<Access>::operator()(const char *path, int mode) {
	px_stat ps;
	long r = sc(PX_STAT, (long)kpath(path), (long)&ps);
	if (r < 0) return (int)-r;
	if ((mode & W_OK) && (ps.attr & 1)) return EACCES;
	return 0;
}

int Sysdeps<Faccessat>::operator()(int dirfd, const char *pathname, int mode, int) {
	if (dirfd != AT_FDCWD && pathname[0] != '/') return ENOSYS;
	return Sysdeps<Access>{}(pathname, mode);
}

} // namespace mlibc

// Not in Proxima yet: mlibc calls these from code it always builds
namespace mlibc {

int Sysdeps<Dup2>::operator()(int, int, int) { return ENOSYS; }

int Sysdeps<Recvfrom>::operator()(int, void *, size_t, int, struct sockaddr *, socklen_t *, ssize_t *) {
	return ENOSYS;
}

} // namespace mlibc
