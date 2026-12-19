#pragma once
// The system functions mlibc gets from Proxima OS (see sysdeps.cpp)

#include <mlibc/sysdep-signatures.hpp>

namespace mlibc {

struct ProximaSysdepTags :
	LibcPanic,
	LibcLog,
	Isatty,
	Write,
	Read,
	Open,
	Close,
	Fsync,
	Fdatasync,
	Sync,
	GetEntropy,
	Seek,
	Stat,
	OpenDir,
	ReadEntries,
	Mkdir,
	Mkdirat,
	Rmdir,
	Unlinkat,
	Rename,
	Renameat,
	GetCwd,
	Chdir,
	Access,
	Faccessat,
	TpSet,
	AnonAllocate,
	AnonFree,
	VmMap,
	VmUnmap,
	VmProtect,
	FutexWake,
	FutexWait,
	ClockGet,
	Sleep,
	GetPid,
	Yield,
	Sysconf,
	Dup2,
	Recvfrom,
	PrepareStack,
	Clone,
	ThreadExit,
	GetTid,
	ThreadSetname,
	ThreadGetname,
	FutexTid,
	Exit
{};

template<typename Tag>
using Sysdeps = SysdepOf<ProximaSysdepTags, Tag>;

struct SysdepTraits {
	static constexpr bool usesRtNetlink = false;
};

} // namespace mlibc
