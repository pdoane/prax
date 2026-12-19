// The Windows backend of failure.

#include "pr/core_windows_fail.h"

#include "pr/core_windows_stack_trace.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <crtdbg.h>
#include <stdio.h>

namespace pr_impl {
namespace {

// Reports the exception, then lets it end the process as it would have.
LONG WINAPI crashed(EXCEPTION_POINTERS* exception) {
    const EXCEPTION_RECORD* record = exception->ExceptionRecord;
    fprintf(stderr, "crashed: exception 0x%08lx at address %p\n", record->ExceptionCode, record->ExceptionAddress);
    prCoreWindowsStackTraceWrite(0);
    return EXCEPTION_CONTINUE_SEARCH;
}

#if defined(_DEBUG)
// Reports what the debug C runtime reports, in place of its dialog, which waits for someone to dismiss it. A warning
// goes to the standard error, and the program goes on. An error or an assertion of the runtime, such as a run-time
// check that finds a variable read before it is written (/RTC), ends the process as a failure does, with the stack.
int __cdecl debugReport(int type, wchar_t* message, int* result) {
    fprintf(stderr, "%ls", message);
    fflush(stderr);
    *result = 0;
    if (type == _CRT_WARN)
        return TRUE;
    prCoreWindowsStackTraceWrite(0);
    if (IsDebuggerPresent())
        __debugbreak();
    TerminateProcess(GetCurrentProcess(), 3);
    return TRUE;
}
#endif

} // namespace
} // namespace pr_impl

using namespace pr_impl;

void prCoreWindowsFailed(PrStringView message, PrStringView file, uint32_t line) {
    fprintf(stderr, "%.*s:%u: %.*s\n", int(file.size), file.data, line, int(message.size), message.data);
    fflush(stderr);
    prCoreWindowsStackTraceWrite(0);
    if (IsDebuggerPresent())
        __debugbreak();
    // The exit code is that of abort(). Ending the process directly skips the C runtime's abort dialog and the error
    // report.
    TerminateProcess(GetCurrentProcess(), 3);
    __assume(false);
}

void prCoreWindowsCrashHandler(void) {
    // A crash of a thread that overflows its stack is reported with this much of the stack kept back.
    ULONG reserve = 64 * 1024;
    SetThreadStackGuarantee(&reserve);
    SetUnhandledExceptionFilter(crashed);
#if defined(_DEBUG)
    _CrtSetReportHookW2(_CRT_RPTHOOK_INSTALL, debugReport);
#endif
}
