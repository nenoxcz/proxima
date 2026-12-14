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
	Seek,
	Stat,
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
	Sysconf,
	Dup2,
	Recvfrom,
	PrepareStack,
	Clone,
	ThreadExit,
	GetTid,
	FutexTid,
	Exit
{};

template<typename Tag>
using Sysdeps = SysdepOf<ProximaSysdepTags, Tag>;

struct SysdepTraits {
	static constexpr bool usesRtNetlink = false;
};

} // namespace mlibc
