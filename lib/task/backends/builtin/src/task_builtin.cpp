// The built-in task pool, which starts threads of its own.

#include "pr/task_builtin.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/atomic.h"
#include "pr/raw_array.h"
#include "pr/task_backend.h"
#include "pr/thread.h"

namespace pr_impl {

namespace {

// A job posted to the pool.
struct Job {
    PrTaskJobFn fn;
    void* PR_NULLABLE context;
};

// A loop, which has `width` seats. Each thread that runs the loop takes a seat, which numbers it within the loop, and
// then takes the loop's indices from `next` until none are left. A join's caller holds seat 0 and the loop's state; a
// continued loop's state is the pool's, and its last thread to leave frees it. The fields after `next` are guarded by
// the pool's mutex.
struct Loop {
    PrTaskFn fn;
    void* PR_NULLABLE context;
    uint32_t count;
    PrTaskJobFn PR_NULLABLE done;   // the continuation of a continued loop, or null for a join
    void* PR_NULLABLE doneContext;
    Atomic<uint32_t> next;          // the next index to take
    Atomic<uint32_t> left;          // of a continued loop, the calls that have not returned
    uint32_t width;
    uint32_t seats;                 // the seats taken, which number the next thread to take one
    uint32_t running;               // the pool's threads that took a seat and have not left
    bool open;                      // the loop is in the pool's list of loops whose seats are left
};

// The pool. A thread that is free takes a seat in the oldest loop that has one left, and otherwise runs the oldest job.
// A loop leaves the list once its seats are taken or its indices are, so a thread never takes a seat in a loop that has
// nothing left to run. `mutex` guards the fields after it.
struct BuiltinPool : PrTaskPool {
    PrThread* PR_NULLABLE threads;
    uint32_t threadCount;
    PrMutex mutex;
    PrCondition work;               // signaled when a loop opens, a job is posted, or the pool ends
    PrCondition finished;           // broadcast when the last of a join's helpers leaves it
    RawArray<Loop*> open;           // the loops whose seats are left, oldest first
    RawArray<Job> jobs;             // the jobs posted and not yet started, oldest first
    bool ending;                    // set once the pool is destroyed, after which its threads end once idle
};

// Takes the loop's indices until none are left. Returns true if the thread made the last call of a continued loop.
bool take(Loop* loop, uint32_t thread) {
    bool last = false;
    for (uint32_t i = loop->next.fetchAdd(1); i < loop->count; i = loop->next.fetchAdd(1)) {
        loop->fn(loop->context, i, thread);
        if (loop->done != nullptr)
            last = loop->left.fetchSub(1) == 1;
    }
    return last;
}

// Removes the loop from the list of loops whose seats are left, if it is there. Called with the mutex held.
void close(BuiltinPool* pool, Loop* loop) {
    if (!loop->open)
        return;
    loop->open = false;
    pool->open.removeFirst(loop);
}

// Opens a loop whose first seat is `seat`, and wakes a thread for each seat left.
void open(BuiltinPool* pool, Loop* loop, uint32_t seat) {
    prMutexLock(&pool->mutex);
    loop->seats = seat;
    loop->running = 0;
    loop->open = true;
    pool->open.push(loop);
    for (uint32_t i = seat; i < loop->width; ++i)
        prConditionSignal(&pool->work);
    prMutexUnlock(&pool->mutex);
}

// Runs a seat of the oldest loop whose seats are left, and then its continuation if the thread made the last call.
// Called with the mutex held, which it releases while the loop runs.
void serveLoop(BuiltinPool* pool) {
    Loop* loop = pool->open.data[0];
    uint32_t thread = loop->seats++;
    if (loop->seats == loop->width)
        close(pool, loop);
    ++loop->running;
    prMutexUnlock(&pool->mutex);
    bool last = take(loop, thread);
    prMutexLock(&pool->mutex);
    // A thread leaves once no index is left, so no other thread needs a seat.
    close(pool, loop);
    bool empty = --loop->running == 0;
    if (loop->done == nullptr) {
        if (empty)
            prConditionBroadcast(&pool->finished);
        return;
    }
    PrTaskJobFn done = loop->done;
    void* doneContext = loop->doneContext;
    // Once the loop is closed and no thread runs it, every call has returned, and nothing reads it.
    if (empty)
        prMemoryFree(loop);
    if (last) {
        prMutexUnlock(&pool->mutex);
        done(doneContext);
        prMutexLock(&pool->mutex);
    }
}

void serve(void* PR_NULLABLE argument) {
    BuiltinPool* pool = static_cast<BuiltinPool*>(argument);
    prMutexLock(&pool->mutex);
    for (;;) {
        while (pool->open.count == 0 && pool->jobs.count == 0 && !pool->ending)
            prConditionWait(&pool->work, &pool->mutex);
        if (pool->open.count != 0) {
            serveLoop(pool);
            continue;
        }
        if (pool->jobs.count == 0)
            break;
        Job job = pool->jobs.data[0];
        pool->jobs.erase(0);
        prMutexUnlock(&pool->mutex);
        job.fn(job.context);
        prMutexLock(&pool->mutex);
    }
    prMutexUnlock(&pool->mutex);
}

void destroyPool(PrTaskPool* base) {
    BuiltinPool* pool = static_cast<BuiltinPool*>(base);
    prMutexLock(&pool->mutex);
    pool->ending = true;
    prConditionBroadcast(&pool->work);
    prMutexUnlock(&pool->mutex);
    for (uint32_t i = 0; i < pool->threadCount; ++i)
        prThreadJoin(&pool->threads[i]);
    PR_ASSERT(pool->jobs.count == 0 && pool->open.count == 0);
    pool->jobs.reset();
    pool->open.reset();
    prMemoryFree(pool->threads);
    prConditionReset(&pool->finished);
    prConditionReset(&pool->work);
    prMutexReset(&pool->mutex);
    prMemoryFree(pool);
}

uint32_t poolWidth(const PrTaskPool* base) {
    return static_cast<const BuiltinPool*>(base)->threadCount + 1;
}

void run(PrTaskPool* base, uint32_t count, uint32_t width, PrTaskFn fn, void* PR_NULLABLE context) {
    BuiltinPool* pool = static_cast<BuiltinPool*>(base);
    Loop loop{.fn = fn, .context = context, .count = count, .done = nullptr, .width = width};
    loop.next.storeRelaxed(0);
    open(pool, &loop, 1);
    take(&loop, 0);
    // From here on, no thread takes a seat. The caller waits only for the calls that the threads that took one began.
    prMutexLock(&pool->mutex);
    close(pool, &loop);
    while (loop.running != 0)
        prConditionWait(&pool->finished, &pool->mutex);
    prMutexUnlock(&pool->mutex);
}

void start(PrTaskPool* base, uint32_t count, uint32_t width, PrTaskFn fn, void* PR_NULLABLE context,
        PrTaskJobFn done, void* PR_NULLABLE doneContext) {
    BuiltinPool* pool = static_cast<BuiltinPool*>(base);
    Loop* loop = allocZeroed<Loop>();
    loop->fn = fn;
    loop->context = context;
    loop->count = count;
    loop->done = done;
    loop->doneContext = doneContext;
    loop->width = width;
    loop->next.storeRelaxed(0);
    loop->left.storeRelaxed(count);
    open(pool, loop, 0);
}

void post(PrTaskPool* base, PrTaskJobFn fn, void* PR_NULLABLE context) {
    BuiltinPool* pool = static_cast<BuiltinPool*>(base);
    if (pool->threadCount == 0) {
        fn(context);
        return;
    }
    prMutexLock(&pool->mutex);
    pool->jobs.push(Job{fn, context});
    prConditionSignal(&pool->work);
    prMutexUnlock(&pool->mutex);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrTaskPool* prTaskBuiltinCreate(uint32_t threads) {
    BuiltinPool* pool = allocZeroed<BuiltinPool>();
    pool->destroyFn = destroyPool;
    pool->widthFn = poolWidth;
    pool->runFn = run;
    pool->startFn = start;
    pool->postFn = post;
    prMutexInit(&pool->mutex);
    prConditionInit(&pool->work);
    prConditionInit(&pool->finished);
    if (!prThreadSupported())
        threads = 0;
    pool->threadCount = threads;
    if (threads != 0)
        pool->threads = allocZeroedArray<PrThread>(threads);
    for (uint32_t i = 0; i < threads; ++i)
        prThreadStart(&pool->threads[i], serve, pool);
    return pool;
}
