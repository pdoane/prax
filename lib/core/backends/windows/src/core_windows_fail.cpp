// The Windows backend of failure.

#include "pr/core_windows_fail.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dbghelp.h>
#include <stdio.h>

namespace pr_impl {
namespace {

constexpr USHORT kMaxFrames = 128;

// DbgHelp serves one thread at a time. A failure of the thread that holds it, such as a crash within DbgHelp, writes
// its stack without symbols rather than wait on itself.
SRWLOCK symbolsLock = SRWLOCK_INIT;
thread_local bool holdsSymbols = false;

// Whether DbgHelp has loaded the process's modules, and whether that succeeded. Both are guarded by `symbolsLock`.
bool symbolsTried = false;
bool symbolsLoaded = false;

// A symbol with room for its name, which SYMBOL_INFO keeps after itself.
struct Symbol {
    SYMBOL_INFO info;
    char name[1024];

    Symbol() : info{}, name{} {
        info.SizeOfStruct = sizeof(SYMBOL_INFO);
        info.MaxNameLen = sizeof(name);
    }
};

// Writes a frame as its module and offset, for an address that DbgHelp has no symbol for.
void writeAddress(USHORT index, DWORD64 address) {
    HMODULE module = nullptr;
    char name[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(address), &module))
        GetModuleFileNameA(module, name, MAX_PATH);
    unsigned long long offset = address - reinterpret_cast<uintptr_t>(module);
    fprintf(stderr, "%-3u %s+0x%llx\n", unsigned(index), name, offset);
}

// Writes one function of a frame: the frame's index, which is empty after the frame's first function, then the
// function's name and the source line that it was at, where DbgHelp has it.
void writeFunction(const char* index, const SYMBOL_INFO& symbol, const IMAGEHLP_LINE64* line) {
    if (line)
        fprintf(stderr, "%-3s %s  %s:%lu\n", index, symbol.Name, line->FileName, line->LineNumber);
    else
        fprintf(stderr, "%-3s %s\n", index, symbol.Name);
}

// Writes the frame at `address` with its symbols: the functions inlined at the address, innermost first, then the
// function that holds them. Returns false if DbgHelp has no symbol for the address.
bool writeSymbols(HANDLE process, USHORT index, DWORD64 address) {
    Symbol outer;
    DWORD64 displacement = 0;
    if (!SymFromAddr(process, address, &displacement, &outer.info))
        return false;

    char number[8];
    snprintf(number, sizeof(number), "%u", unsigned(index));
    IMAGEHLP_LINE64 line{};
    line.SizeOfStruct = sizeof(line);
    DWORD column = 0;

    DWORD inlined = SymAddrIncludeInlineTrace(process, address);
    DWORD context = 0;
    DWORD frame = 0;
    if (inlined > 0 && SymQueryInlineTrace(process, address, 0, address, address, &context, &frame)) {
        for (DWORD i = 0; i < inlined; ++i, ++context) {
            Symbol inner;
            if (!SymFromInlineContext(process, address, context, &displacement, &inner.info))
                continue;
            bool found = SymGetLineFromInlineContext(process, address, context, 0, &column, &line);
            writeFunction(number, inner.info, found ? &line : nullptr);
            number[0] = '\0';
        }
    }
    bool found = SymGetLineFromAddr64(process, address, &column, &line);
    writeFunction(number, outer.info, found ? &line : nullptr);
    return true;
}

// Writes the stack of the calling thread to the standard error, without its `skip` innermost frames: each frame as its
// functions and source lines where the program's symbols are found, and as its module and offset where not.
void writeStack(ULONG skip) {
    void* frames[kMaxFrames];
    USHORT count = CaptureStackBackTrace(skip + 1, kMaxFrames, frames, nullptr);

    HANDLE process = GetCurrentProcess();
    bool locked = !holdsSymbols;
    bool symbols = false;
    if (locked) {
        AcquireSRWLockExclusive(&symbolsLock);
        holdsSymbols = true;
        if (!symbolsTried) {
            symbolsTried = true;
            SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES | SYMOPT_FAIL_CRITICAL_ERRORS |
                SYMOPT_NO_PROMPTS);
            symbolsLoaded = SymInitialize(process, nullptr, TRUE);
        }
        symbols = symbolsLoaded;
    }

    for (USHORT i = 0; i < count; ++i) {
        DWORD64 address = reinterpret_cast<uintptr_t>(frames[i]);
        // A frame's address is where its call returns to, which can be the first instruction of the next line, or of
        // the next function. The call is the byte before it.
        if (!symbols || !writeSymbols(process, i, address - 1))
            writeAddress(i, address);
    }
    fflush(stderr);

    if (locked) {
        holdsSymbols = false;
        ReleaseSRWLockExclusive(&symbolsLock);
    }
}

// Reports the exception, then lets it end the process as it would have.
LONG WINAPI crashed(EXCEPTION_POINTERS* exception) {
    const EXCEPTION_RECORD* record = exception->ExceptionRecord;
    fprintf(stderr, "crashed: exception 0x%08lx at address %p\n", record->ExceptionCode, record->ExceptionAddress);
    writeStack(0);
    return EXCEPTION_CONTINUE_SEARCH;
}

} // namespace
} // namespace pr_impl

using namespace pr_impl;

void prCoreWindowsFailed(PrStringView message, PrStringView file, uint32_t line) {
    fprintf(stderr, "%.*s:%u: %.*s\n", int(file.size), file.data, line, int(message.size), message.data);
    fflush(stderr);
    writeStack(0);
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
}
