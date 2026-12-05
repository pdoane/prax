// Task pools: threads that share the iterations of a parallel loop with the thread that runs it, and that run jobs.

#include "pr/task.h"

#include "pr/assert.h"
#include "pr/task_backend.h"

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
        for (uint32_t i = 0; i < count; ++i)
            fn(context, i, 0);
        return;
    }
    pool->runFn(pool, count, width, fn, context);
}

void prTaskPoolPost(PrTaskPool* pool, PrTaskJobFn fn, void* PR_NULLABLE context) {
    pool->postFn(pool, fn, context);
}
