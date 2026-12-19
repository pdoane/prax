// The Windows backend of stack traces.

#include "pr/core_windows_stack_trace.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dbghelp.h>
#include <stdio.h>
#include <tlhelp32.h>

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

// Writes `count` frames: each as its functions and source lines where the program's symbols are found, and as its
// module and offset where not. Each frame is the address that its call returns to, except the first if `exact`, which
// is where its thread stopped.
void writeFrames(void* const* frames, USHORT count, bool exact) {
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
        // A return address can be the first instruction of the next line, or of the next function. The call is the byte
        // before it.
        DWORD64 call = exact && i == 0 ? address : address - 1;
        if (!symbols || !writeSymbols(process, i, call))
            writeAddress(i, address);
    }
    fflush(stderr);

    if (locked) {
        holdsSymbols = false;
        ReleaseSRWLockExclusive(&symbolsLock);
    }
}

// Unwinds the stack of `thread`, which is suspended, into `frames` from where it stopped, and returns the number of
// frames. It reads the unwind data of the thread's functions (RtlVirtualUnwind), which takes no lock and allocates
// nothing, so that it waits on nothing that the suspended thread holds.
USHORT unwind(HANDLE thread, void** frames) {
#if defined(_M_X64) || defined(_M_ARM64)
    CONTEXT context{};
    context.ContextFlags = CONTEXT_FULL;
    if (!GetThreadContext(thread, &context))
        return 0;
    USHORT count = 0;
    while (count < kMaxFrames) {
#if defined(_M_X64)
        DWORD64 pc = context.Rip;
#else
        DWORD64 pc = context.Pc;
#endif
        if (pc == 0)
            break;
        frames[count++] = reinterpret_cast<void*>(pc);
        DWORD64 base = 0;
        PRUNTIME_FUNCTION function = RtlLookupFunctionEntry(pc, &base, nullptr);
        if (function == nullptr) {
            // A leaf function has no unwind data, and moves nothing: on x64 its return address is at the top of the
            // stack, and on ARM64 it is in the link register. A frame past the first without unwind data ends the walk.
            if (count != 1)
                break;
#if defined(_M_X64)
            context.Rip = *reinterpret_cast<const DWORD64*>(context.Rsp);
            context.Rsp += 8;
#else
            context.Pc = context.Lr;
#endif
            continue;
        }
        void* handler = nullptr;
        DWORD64 establisher = 0;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, pc, function, &context, &handler, &establisher, nullptr);
    }
    return count;
#else
    (void)thread;
    (void)frames;
    return 0;
#endif
}

} // namespace
} // namespace pr_impl

using namespace pr_impl;

PR_NOINLINE void prCoreWindowsStackTraceWrite(uint32_t skip) {
    void* frames[kMaxFrames];
    USHORT count = CaptureStackBackTrace(DWORD(skip) + 1, kMaxFrames, frames, nullptr);
    writeFrames(frames, count, false);
}

void prCoreWindowsStackTraceWriteThreads(void) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "the process's threads could not be listed\n");
        return;
    }
    DWORD process = GetCurrentProcessId();
    DWORD self = GetCurrentThreadId();
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Thread32First(snapshot, &entry); more; more = Thread32Next(snapshot, &entry)) {
        if (entry.th32OwnerProcessID != process || entry.th32ThreadID == self)
            continue;
        fprintf(stderr, "\nthread %lu:\n", entry.th32ThreadID);
        HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE,
            entry.th32ThreadID);
        USHORT count = 0;
        void* frames[kMaxFrames];
        if (thread != nullptr && SuspendThread(thread) != DWORD(-1)) {
            count = unwind(thread, frames);
            ResumeThread(thread);
        }
        if (thread != nullptr)
            CloseHandle(thread);
        if (count == 0)
            fprintf(stderr, "its stack could not be read\n");
        writeFrames(frames, count, true);
    }
    CloseHandle(snapshot);
}
