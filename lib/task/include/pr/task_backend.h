// The interface that task pool backends implement. Callers use the functions of pr/task.h, which call these. Only
// backends include this header.

#pragma once

#include "pr/base.h"
#include "pr/task.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The functions of a pool's backend, at the start of its state. Each implements the function of pr/task.h that it is
// named for. A null `destroyFn` means that there is nothing to free. Each may be called from any thread, at any time,
// at once with the others and with itself, including from a job, from a call of a loop, and from a continuation.
//
// `runFn` is called only for a loop of at least two indices and a width from 2 to the pool's width, no more than the
// number of indices. It calls `fn` once with each index, on the caller's thread as thread 0 and on at most `width - 1`
// other threads, numbered from 1, and returns once every call has returned. It must not make the caller wait for an
// index that no thread has begun, so that a loop finishes when every other thread is busy, and a thread inside a call
// of a loop must make no other call of that loop until the first returns, as a work-stealing scheduler can when it
// helps while it waits (isolate such a wait to the loop that the thread runs).
//
// `startFn` is called only for a loop of at least two indices and a width from 2 to the pool's width less 1, no more
// than the number of indices. It calls `fn` once with each index on at most `width` of the pool's threads, numbered
// from 0, then calls `done` once all have returned, and returns without waiting for either.
//
// A pool whose width is 1 never has `runFn` or `startFn` called, and may leave them null.
//
// `postFn` returns without waiting for the job.
struct PrTaskPool {
    void (*PR_NULLABLE destroyFn)(PrTaskPool* pool);
    uint32_t (*widthFn)(const PrTaskPool* pool);
    void (*PR_NULLABLE runFn)(PrTaskPool* pool, uint32_t count, uint32_t width, PrTaskFn fn, void* PR_NULLABLE context);
    void (*PR_NULLABLE startFn)(PrTaskPool* pool, uint32_t count, uint32_t width, PrTaskFn fn,
        void* PR_NULLABLE context, PrTaskJobFn done, void* PR_NULLABLE doneContext);
    void (*postFn)(PrTaskPool* pool, PrTaskJobFn fn, void* PR_NULLABLE context);
};

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
