// Task pools: threads that share the iterations of parallel loops, and that run jobs.

#include "pr/task.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/task_backend.h"

namespace pr_impl {

namespace {

// Runs every index of a loop on the caller's thread, as thread 0.
void runAlone(uint32_t count, PrTaskFn fn, void* PR_NULLABLE context) {
    for (uint32_t i = 0; i < count; ++i)
        fn(context, i, 0);
}

// A continued loop that runs as one job, on one of the pool's threads.
struct Alone {
    uint32_t count;
    PrTaskFn fn;
    void* PR_NULLABLE context;
    PrTaskJobFn done;
    void* PR_NULLABLE doneContext;
};

void runAloneJob(void* PR_NULLABLE argument) {
    Alone alone = *static_cast<Alone*>(argument);
    prMemoryFree(argument);
    runAlone(alone.count, alone.fn, alone.context);
    alone.done(alone.doneContext);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

void prTaskPoolDestroy(PrTaskPool* PR_NULLABLE pool) {
    if (pool != nullptr && pool->destroyFn != nullptr)
        pool->destroyFn(pool);
}

uint32_t prTaskPoolWidth(const PrTaskPool* pool) {
    uint32_t width = pool->widthFn(pool);
    PR_ASSERT(width >= 1);
    return width;
}

void prTaskPoolRun(PrTaskPool* pool, uint32_t count, uint32_t width, PrTaskFn fn, void* PR_NULLABLE context) {
    if (count == 0)
        return;
    uint32_t most = prTaskPoolWidth(pool);
    if (width > most)
        width = most;
    if (width > count)
        width = count;
    if (width <= 1) {
        runAlone(count, fn, context);
        return;
    }
    pool->runFn(pool, count, width, fn, context);
}

void prTaskPoolStart(PrTaskPool* pool, uint32_t count, uint32_t width, PrTaskFn fn, void* PR_NULLABLE context,
        PrTaskJobFn done, void* PR_NULLABLE doneContext) {
    // A continued loop runs on the pool's threads, which are one fewer than the threads of a join.
    uint32_t most = prTaskPoolWidth(pool) - 1;
    if (width > most)
        width = most;
    if (width > count)
        width = count;
    if (most == 0) {
        runAlone(count, fn, context);
        done(doneContext);
        return;
    }
    if (count < 2 || width <= 1) {
        Alone* alone = alloc<Alone>();
        *alone = Alone{.count = count, .fn = fn, .context = context, .done = done, .doneContext = doneContext};
        pool->postFn(pool, runAloneJob, alone);
        return;
    }
    pool->startFn(pool, count, width, fn, context, done, doneContext);
}

void prTaskPoolPost(PrTaskPool* pool, PrTaskJobFn fn, void* PR_NULLABLE context) {
    pool->postFn(pool, fn, context);
}
