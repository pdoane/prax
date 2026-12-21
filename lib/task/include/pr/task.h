// Task pools: threads that share the iterations of parallel loops, and that run jobs posted to them in the background,
// such as a store's writes to disk.
//
// A loop either joins or continues. A join (prTaskPoolRun) runs the loop's iterations on the calling thread too, with
// the pool's threads that are free to help, and returns once all have returned: the form for a thread that owns its
// work and waits for its result, such as the thread that restyles a document. A continued loop (prTaskPoolStart)
// returns at once, runs its iterations on the pool's threads, and calls a function once the last returns: the form for
// work that must not hold its thread, such as a job that spreads its work over the pool. Any thread may start either
// form, at any time, on any pool, so loops run at once on one pool, and a job or an iteration may start a loop of its
// own.
//
// A pool is a backend interface (pr/task_backend.h). A host that schedules work of its own, such as a game engine's job
// system, implements a pool over it, and the library's loops and jobs run on the host's threads. The built-in backend
// starts threads of its own (pr/task_builtin.h).

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A pool that runs the iterations of loops and jobs on several threads. Each backend provides its own constructor.
typedef struct PrTaskPool PrTaskPool;

// The function that a loop calls for each index. `thread` numbers the calling thread within the loop, below the loop's
// width. Two calls of one loop with the same `thread` never run at once, so a loop can give each thread number scratch
// space of its own. A call may start loops of its own, whose thread numbers are their own.
typedef void (*PrTaskFn)(void* PR_NULLABLE context, uint32_t index, uint32_t thread);

// A function that a pool calls once: a job (prTaskPoolPost), or the continuation of a loop (prTaskPoolStart).
typedef void (*PrTaskJobFn)(void* PR_NULLABLE context);

// Frees the pool, once the jobs posted to it and the loops started on it have finished. No loop may be running or
// start, and no job may be posted, meanwhile, unless by the jobs and loops that are finishing.
void prTaskPoolDestroy(PrTaskPool* PR_NULLABLE pool);

// Returns the number of threads that can take part in a join, including the thread that runs it. It is at least 1. A
// continued loop runs on the pool's threads alone, so it is one thread narrower when the width is more than 1.
uint32_t prTaskPoolWidth(const PrTaskPool* pool);

// Calls `fn` with each index below `count`, in no particular order, and returns once every call has returned.
//
// The loop is at most `width` threads wide, and no wider than the pool or `count`. The calling thread is thread 0, and
// the pool's threads that are free join it as threads 1 and up. The caller runs every index that no other thread takes,
// so the loop finishes though every thread of the pool is busy: it waits only for calls that other threads have begun,
// and runs nothing else meanwhile. A loop one thread wide runs on the caller's thread alone.
//
// Any thread may join, including one of the pool's threads in a job or in a call of another loop, though such a thread
// is kept from the pool's other work until the loop ends; prTaskPoolStart frees it instead.
void prTaskPoolRun(PrTaskPool* pool, uint32_t count, uint32_t width, PrTaskFn fn, void* PR_NULLABLE context);

// Calls `fn` with each index below `count`, in no particular order, on the pool's threads, and then calls `done` with
// `doneContext` once, on the thread whose call returned last, after every call has returned. Returns without waiting
// for either. `done` may start the next loop or post the next job.
//
// The loop is at most `width` threads wide, numbered from 0, and no wider than the pool's threads or `count`. A loop
// one thread wide runs as one job. A pool without threads runs every call and then `done` on the caller's thread,
// before it returns, as it runs a job. A count of zero calls `done` alone. May be called from any thread.
void prTaskPoolStart(PrTaskPool* pool, uint32_t count, uint32_t width, PrTaskFn fn, void* PR_NULLABLE context,
    PrTaskJobFn done, void* PR_NULLABLE doneContext);

// Calls `fn` with `context` once, on one of the pool's threads, some time after the call, which returns without waiting
// for it. Jobs may run in any order and at once, so work that must stay in order posts its next job when the last
// finishes. A job may block, as for reading or writing files, which keeps its thread from the pool's loops meanwhile.
// May be called from any thread.
void prTaskPoolPost(PrTaskPool* pool, PrTaskJobFn fn, void* PR_NULLABLE context);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
