// Proxima (stage 67): the part of the Concurrency runtime's ppltasks.h that
// building msvcp140.dll needs: the classes whose members msvcp140 exports
// (laid out as MSVC programs expect), and a stand-in task<> so that <future>
// parses (msvcp140 itself never makes a task). Written for Proxima; see vcruntime.h.
#pragma once
#include <crtdefs.h>
#include <yvals.h>
#include <exception>
#include <functional>
#include <memory>
#include <ppltaskscheduler.h>
#pragma pack(push, 8)
namespace Concurrency {
namespace details {
namespace platform {
_CRTIMP2 long __cdecl GetCurrentThreadId();
_CRTIMP2 size_t __cdecl CaptureCallstack(void**, size_t, size_t);
_CRTIMP2 unsigned int __cdecl GetNextAsyncId();
}
[[noreturn]] _CRTIMP2 void __cdecl _ReportUnobservedException();
class _Task_impl_base {
public:
    _CRTIMP2 static bool __cdecl _IsNonBlockingThread();
};
class _TaskEventLogger {
public:
    _CRTIMP2 void __thiscall _LogScheduleTask(bool _IsContinuation);
    _CRTIMP2 void __thiscall _LogTaskCompleted();
    _CRTIMP2 void __thiscall _LogCancelTask();
    _CRTIMP2 void __thiscall _LogTaskExecutionCompleted();
    _CRTIMP2 void __thiscall _LogWorkItemStarted();
    _CRTIMP2 void __thiscall _LogWorkItemCompleted();
private:
    void* _M_task;
    bool _M_scheduled;
    bool _M_taskPostEventStarted;
};
struct _ExceptionHolder {
private:
    _CRTIMP2 void __thiscall ReportUnhandledError();
public:
    // (MSVC's layout: an atomic flag, the stored exception, the stack)
    long _M_exceptionObserved;
    ::std::exception_ptr _M_stdException;
    void* _M_disassembleMe;
};
class _ContextCallback {
    typedef ::std::function<void()> _CallbackFunction;
public:
    explicit _ContextCallback(bool _DeferCapture = false) {
        if (_DeferCapture) _M_context._M_captureMethod = _S_captureDeferred;
        else _M_context._M_pContextCallback = nullptr;
    }
    _CRTIMP2 void __thiscall _CallInContext(_CallbackFunction _Func, bool _IgnoreDisconnect = false) const;
    _CRTIMP2 static bool __cdecl _IsCurrentOriginSTA();
    bool _HasCapturedContext() const { return _M_context._M_pContextCallback != nullptr && _M_context._M_captureMethod != _S_captureDeferred; }
private:
    _CRTIMP2 void __thiscall _Capture();
    _CRTIMP2 void __thiscall _Reset();
    _CRTIMP2 void __thiscall _Assign(void* _PContextCallback);
    static const size_t _S_captureDeferred = 1;
    union {
        void* _M_pContextCallback;
        size_t _M_captureMethod;
    } _M_context;
};
} // namespace details
class task_continuation_context : public details::_ContextCallback {
public:
    static task_continuation_context get_current_winrt_context() { return task_continuation_context(); }
private:
    _CRTIMP2 __thiscall task_continuation_context();
    bool _M_RunInline;
    friend class _Proxima_ctx_maker;
};
// Stand-in: parsed by <future>, never made inside msvcp140
template <typename _ReturnType>
class task {
public:
    task() = default;
    void wait() const {}
    _ReturnType get() const { return _ReturnType(); }
};
template <>
class task<void> {
public:
    task() = default;
    void wait() const {}
    void get() const {}
};
template <typename _Ty>
task<void> create_task(_Ty) { return task<void>(); }
} // namespace Concurrency
#pragma pack(pop)
