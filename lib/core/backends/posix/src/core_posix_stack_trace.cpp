// The POSIX backend of stack traces.

#include "pr/core_posix_stack_trace.h"

#include <stdio.h>
#include <unistd.h>

// The C library's backtraces, where it has them. Android's has them only from version 13, so the compiler's unwinder
// walks the stack there. WebAssembly has neither, and its runtime reports the stack of an abort.
#if defined(__ANDROID__)
#include <dlfcn.h>
#include <unwind.h>
#define PR_POSIX_BACKTRACE 0
#define PR_POSIX_UNWIND 1
#elif __has_include(<execinfo.h>)
#include <execinfo.h>
#define PR_POSIX_BACKTRACE 1
#define PR_POSIX_UNWIND 0
#else
#define PR_POSIX_BACKTRACE 0
#define PR_POSIX_UNWIND 0
#endif

// Another thread's stack, which Mach reads on Apple's targets.
#if defined(__APPLE__) && PR_POSIX_BACKTRACE && (defined(__arm64__) || defined(__x86_64__))
#include <mach/mach.h>
#include <pthread.h>
#if __has_include(<ptrauth.h>)
#include <ptrauth.h>
#endif
#define PR_POSIX_MACH_THREADS 1
#else
#define PR_POSIX_MACH_THREADS 0
#endif

namespace pr_impl {
namespace {

#if PR_POSIX_BACKTRACE || PR_POSIX_UNWIND
constexpr int kMaxFrames = 128;
#endif

#if PR_POSIX_UNWIND

// The frames of a stack that the unwinder walks.
struct Unwound {
    uintptr_t frames[kMaxFrames];
    int count;
};

_Unwind_Reason_Code unwound(struct _Unwind_Context* context, void* state) {
    Unwound* found = static_cast<Unwound*>(state);
    uintptr_t pc = _Unwind_GetIP(context);
    if (pc != 0)
        found->frames[found->count++] = pc;
    return found->count < kMaxFrames ? _URC_NO_REASON : _URC_END_OF_STACK;
}

// Writes a frame as Android's own crash reports do, which ndk-stack reads: its place in the module that holds it, and
// the function there if the module exports it.
void writeFrame(int index, uintptr_t pc) {
    Dl_info info{};
    if (dladdr(reinterpret_cast<void*>(pc), &info) == 0 || info.dli_fname == nullptr) {
        dprintf(STDERR_FILENO, "  #%02d pc %016zx  <unknown>\n", index, size_t(pc));
        return;
    }
    size_t place = pc - reinterpret_cast<uintptr_t>(info.dli_fbase);
    if (info.dli_sname == nullptr) {
        dprintf(STDERR_FILENO, "  #%02d pc %016zx  %s\n", index, place, info.dli_fname);
        return;
    }
    dprintf(STDERR_FILENO, "  #%02d pc %016zx  %s (%s+%zu)\n", index, place, info.dli_fname, info.dli_sname,
        size_t(pc - reinterpret_cast<uintptr_t>(info.dli_saddr)));
}

#endif

#if PR_POSIX_MACH_THREADS

// Returns `address`, a return address that a frame saved, without the signature that pointer authentication adds.
uintptr_t stripped(uintptr_t address) {
#if defined(__PTRAUTH_INTRINSICS__) || (defined(__has_feature) && __has_feature(ptrauth_intrinsics))
    return uintptr_t(ptrauth_strip(reinterpret_cast<void*>(address), ptrauth_key_return_address));
#else
    return address;
#endif
}

// Walks the stack of `thread`, which is suspended, into `frames` from where it stopped, by its frame pointers, and
// returns the number of frames. Each frame record holds the caller's frame pointer and the return address into the
// caller. The walk stays within the thread's stack, so that a frame pointer that a function reuses ends it rather than
// reads elsewhere.
int walk(thread_act_t thread, void** frames) {
    uintptr_t pc = 0;
    uintptr_t fp = 0;
#if defined(__arm64__)
    arm_thread_state64_t state;
    mach_msg_type_number_t size = ARM_THREAD_STATE64_COUNT;
    if (thread_get_state(thread, ARM_THREAD_STATE64, reinterpret_cast<thread_state_t>(&state), &size) != KERN_SUCCESS)
        return 0;
    pc = stripped(uintptr_t(arm_thread_state64_get_pc(state)));
    fp = uintptr_t(arm_thread_state64_get_fp(state));
#else
    x86_thread_state64_t state;
    mach_msg_type_number_t size = x86_THREAD_STATE64_COUNT;
    if (thread_get_state(thread, x86_THREAD_STATE64, reinterpret_cast<thread_state_t>(&state), &size) != KERN_SUCCESS)
        return 0;
    pc = uintptr_t(state.__rip);
    fp = uintptr_t(state.__rbp);
#endif
    pthread_t owner = pthread_from_mach_thread_np(thread);
    uintptr_t top = owner != nullptr ? uintptr_t(pthread_get_stackaddr_np(owner)) : 0;
    uintptr_t bottom = owner != nullptr ? top - pthread_get_stacksize_np(owner) : 0;
    int count = 0;
    frames[count++] = reinterpret_cast<void*>(pc);
    while (count < kMaxFrames && fp >= bottom && fp + 2 * sizeof(uintptr_t) <= top && fp % sizeof(uintptr_t) == 0) {
        const uintptr_t* record = reinterpret_cast<const uintptr_t*>(fp);
        uintptr_t next = record[0];
        uintptr_t back = stripped(record[1]);
        if (back == 0)
            break;
        frames[count++] = reinterpret_cast<void*>(back);
        if (next <= fp)
            break;
        fp = next;
    }
    return count;
}

#endif

} // namespace
} // namespace pr_impl

using namespace pr_impl;

PR_NOINLINE void prCorePosixStackTraceWrite(uint32_t skip) {
#if PR_POSIX_BACKTRACE
    void* frames[kMaxFrames];
    int count = backtrace(frames, kMaxFrames);
    int skipped = int(skip) + 1;
    if (count > skipped)
        backtrace_symbols_fd(frames + skipped, count - skipped, STDERR_FILENO);
#elif PR_POSIX_UNWIND
    Unwound found{};
    _Unwind_Backtrace(unwound, &found);
    for (int i = int(skip) + 1; i < found.count; ++i)
        writeFrame(i - int(skip) - 1, found.frames[i]);
#else
    (void)skip;
#endif
}

void prCorePosixStackTraceWriteThreads(void) {
#if PR_POSIX_MACH_THREADS
    task_t task = mach_task_self();
    thread_act_array_t threads = nullptr;
    mach_msg_type_number_t threadCount = 0;
    if (task_threads(task, &threads, &threadCount) != KERN_SUCCESS) {
        fprintf(stderr, "the process's threads could not be listed\n");
        return;
    }
    thread_act_t self = mach_thread_self();
    for (mach_msg_type_number_t i = 0; i < threadCount; ++i) {
        thread_act_t thread = threads[i];
        if (thread != self) {
            uint64_t id = 0;
            pthread_t owner = pthread_from_mach_thread_np(thread);
            if (owner != nullptr)
                pthread_threadid_np(owner, &id);
            fprintf(stderr, "\nthread %llu:\n", static_cast<unsigned long long>(id));
            fflush(stderr);
            void* frames[kMaxFrames];
            int count = 0;
            if (thread_suspend(thread) == KERN_SUCCESS) {
                count = walk(thread, frames);
                thread_resume(thread);
            }
            if (count == 0)
                fprintf(stderr, "its stack could not be read\n");
            fflush(stderr);
            backtrace_symbols_fd(frames, count, STDERR_FILENO);
        }
        mach_port_deallocate(task, thread);
    }
    mach_port_deallocate(task, self);
    vm_deallocate(task, vm_address_t(threads), threadCount * sizeof(thread_act_t));
#else
    fprintf(stderr, "the stacks of other threads cannot be read on this target\n");
#endif
}
