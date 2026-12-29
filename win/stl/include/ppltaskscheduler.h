// Proxima (stage 67): the declarations the Microsoft STL's taskscheduler.cpp
// needs from the Concurrency runtime (std::async's thread pool work items),
// with the layout user programs compiled by MSVC use. See vcruntime.h.
#pragma once
#include <crtdefs.h>
#include <yvals.h>
#pragma pack(push, 8)
namespace Concurrency {
namespace details {
struct _Threadpool_chore {
    void* _M_work;
    void(__cdecl* _M_callback)(void*);
    void* _M_data;
    _Threadpool_chore(void(__cdecl* _Callback)(void*), void* _Data) : _M_work(nullptr), _M_callback(_Callback), _M_data(_Data) {}
    _Threadpool_chore() : _M_work(nullptr), _M_callback(nullptr), _M_data(nullptr) {}
};
_CRTIMP2 int __cdecl _Schedule_chore(_Threadpool_chore*);
_CRTIMP2 void __cdecl _Release_chore(_Threadpool_chore*);
_CRTIMP2 int __cdecl _Reschedule_chore(const _Threadpool_chore*);
}
}
#pragma pack(pop)
