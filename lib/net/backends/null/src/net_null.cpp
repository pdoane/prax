// The null network (net_null.h).

#include "pr/net_null.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/mem.h"
#include "pr/mutex.h"
#include "pr/net_backend.h"
#include "pr/raw_array.h"

namespace pr_impl {

namespace {

struct Task {
    PrNetTaskFn fn;
    void* PR_NULLABLE context;
};

// `mutex` guards `tasks`, which other threads post to. The loop alone reaches the rest.
struct NullNet : PrNet {
    RawArray<Task> running;
    double now;                 // the loop's clock, which prNetNullAdvance moves
    bool inRun;                 // true while prNetNullRun is on the stack
    PrMutex mutex;
    RawArray<Task> tasks;
};

// Runs the tasks posted so far. Returns true if one ran.
bool runPosted(NullNet* network) {
    prMutexLock(&network->mutex);
    RawArray<Task> swapped = network->tasks;
    network->tasks = network->running;
    network->running = swapped;
    prMutexUnlock(&network->mutex);
    for (uint32_t i = 0; i < network->running.count; ++i)
        network->running.data[i].fn(network->running.data[i].context);
    bool ran = network->running.count != 0;
    network->running.clear();
    return ran;
}

// Runs the posted tasks, and the timers that are due, until neither is left. Returns true if either ran.
bool run(NullNet* network) {
    PR_ASSERT(!network->inRun);
    network->inRun = true;
    bool ran = false;
    for (;;) {
        bool posted = runPosted(network);
        bool due = prNetBackendTimerWait(network) == 0;
        if (due)
            prNetBackendRunTimers(network);
        if (!posted && !due)
            break;
        ran = true;
    }
    network->inRun = false;
    return ran;
}

double clock(const PrNet* net) {
    return static_cast<const NullNet*>(net)->now;
}

void destroyNetwork(PrNet* base) {
    NullNet* network = static_cast<NullNet*>(base);
    run(network);
    prNetBackendFreeTimers(network);
    network->running.reset();
    network->tasks.reset();
    prMutexReset(&network->mutex);
    prMemoryFree(network);
}

void post(PrNet* base, PrNetTaskFn fn, void* PR_NULLABLE context) {
    NullNet* network = static_cast<NullNet*>(base);
    prMutexLock(&network->mutex);
    network->tasks.push(Task{fn, context});
    prMutexUnlock(&network->mutex);
}

// The loop runs on the caller's thread, so a blocking post runs it.
void postBlocking(PrNet* base, PrNetTaskFn fn, void* PR_NULLABLE context) {
    post(base, fn, context);
    run(static_cast<NullNet*>(base));
}

PrStatus connectNetwork(PrNet*, const PrNetConnectDesc*, PrNetStream* PR_NULLABLE* PR_NONNULL) {
    return PrStatus_NotSupported;
}

// A resolution of an address, which the loop delivers, or of a name, which resolves to nothing.
struct NullResolution : PrNetResolution {
    PrNetResolvedFn fn;
    void* PR_NULLABLE context;
    PrNetAddress address;
    bool parsed;
    bool posted;                // the task that delivers the result has not run
    bool dead;                  // destroyed while the task waits, which frees it
};

void deliverResolution(void* PR_NULLABLE context) {
    NullResolution* resolution = static_cast<NullResolution*>(context);
    resolution->posted = false;
    if (resolution->dead) {
        prMemoryFree(resolution);
        return;
    }
    if (resolution->parsed)
        resolution->fn(resolution->context, PrNetError_None, &resolution->address, 1);
    else
        resolution->fn(resolution->context, PrNetError_NameNotResolved, nullptr, 0);
}

void destroyResolution(PrNetResolution* base) {
    NullResolution* resolution = static_cast<NullResolution*>(base);
    if (resolution->posted)
        resolution->dead = true;
    else
        prMemoryFree(resolution);
}

PrStatus resolveNetwork(PrNet* net, PrStringView host, PrNetResolvedFn fn, void* PR_NULLABLE context,
        PrNetResolution* PR_NULLABLE* PR_NONNULL out) {
    if (host.size == 0)
        return PrStatus_InvalidData;
    NullResolution* resolution = allocZeroed<NullResolution>();
    resolution->destroyFn = destroyResolution;
    resolution->fn = fn;
    resolution->context = context;
    resolution->parsed = prNetAddressParse(host, &resolution->address);
    resolution->posted = true;
    prNetPost(net, deliverResolution, resolution);
    *out = resolution;
    return PrStatus_Ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// Pairs

struct Pipe;

// One end of a pair: the bytes that the other end wrote and this end has not read yet, and its event callback.
struct PipeEnd : PrNetStream {
    Pipe* pipe;
    PrNetStreamFn PR_NULLABLE event;
    void* PR_NULLABLE context;
    RawArray<uint8_t> inbox;
    uint32_t readAt;            // the first unread byte of `inbox`
    bool alive;                 // not yet destroyed
    bool armed;                 // all received bytes have been read, so the next arrival delivers Readable
    bool sending;               // not finished or destroyed, so its writes reach the other end
    bool writablePosted;        // a Writable event is posted and has not run yet
};

// A pair's two ends, and the count of tasks posted for them that have not run yet. The pipe is freed once both ends are
// destroyed and no task remains.
struct Pipe {
    NullNet* network;
    PipeEnd ends[2];
    uint32_t pending;
};

// A task that delivers an event to an end.
struct PipeTask {
    PipeEnd* end;
    PrNetStreamEvent event;
};

void freePipeIfDone(Pipe* pipe) {
    if (pipe->pending != 0 || pipe->ends[0].alive || pipe->ends[1].alive)
        return;
    pipe->ends[0].inbox.reset();
    pipe->ends[1].inbox.reset();
    prMemoryFree(pipe);
}

void deliverPipeEvent(void* PR_NULLABLE context) {
    PipeTask* task = static_cast<PipeTask*>(context);
    PipeEnd* end = task->end;
    PrNetStreamEvent event = task->event;
    prMemoryFree(task);
    Pipe* pipe = end->pipe;
    if (event == PrNetStreamEvent_Writable)
        end->writablePosted = false;
    // The task counts as pending until the callback returns, so an end destroyed during the callback does not free the
    // pipe.
    if (end->alive && end->event != nullptr)
        end->event(end->context, end, event);
    --pipe->pending;
    freePipeIfDone(pipe);
}

void postPipeEvent(PipeEnd* end, PrNetStreamEvent event) {
    PipeTask* task = alloc<PipeTask>();
    *task = PipeTask{.end = end, .event = event};
    ++end->pipe->pending;
    post(end->pipe->network, deliverPipeEvent, task);
}

PipeEnd* otherEnd(PipeEnd* end) {
    Pipe* pipe = end->pipe;
    return end == &pipe->ends[0] ? &pipe->ends[1] : &pipe->ends[0];
}

// Marks the end of the other end's input, which it sees after reading the bytes that arrived before.
void stopSending(PipeEnd* end) {
    if (!end->sending)
        return;
    end->sending = false;
    PipeEnd* other = otherEnd(end);
    if (other->alive)
        postPipeEvent(other, PrNetStreamEvent_End);
}

void destroyPipeEnd(PrNetStream* base) {
    PipeEnd* end = static_cast<PipeEnd*>(base);
    stopSending(end);
    end->alive = false;
    end->inbox.reset();
    freePipeIfDone(end->pipe);
}

void setPipeEvent(PrNetStream* base, PrNetStreamFn PR_NULLABLE event, void* PR_NULLABLE context) {
    PipeEnd* end = static_cast<PipeEnd*>(base);
    end->event = event;
    end->context = context;
}

size_t readPipe(PrNetStream* base, uint8_t* output, size_t capacity) {
    PipeEnd* end = static_cast<PipeEnd*>(base);
    size_t available = end->inbox.count - end->readAt;
    size_t size = available < capacity ? available : capacity;
    if (size != 0)
        prMemCopy(output, end->inbox.data + end->readAt, size);
    end->readAt += uint32_t(size);
    if (end->readAt == end->inbox.count) {
        end->inbox.clear();
        end->readAt = 0;
        end->armed = true;
    }
    return size;
}

void writePipe(PrNetStream* base, PrByteView bytes) {
    PipeEnd* end = static_cast<PipeEnd*>(base);
    PipeEnd* other = otherEnd(end);
    if (!end->sending || bytes.size == 0)
        return;
    if (other->alive) {
        other->inbox.append(bytes.data, uint32_t(bytes.size));
        if (other->armed) {
            other->armed = false;
            postPipeEvent(other, PrNetStreamEvent_Readable);
        }
    }
    if (!end->writablePosted) {
        end->writablePosted = true;
        postPipeEvent(end, PrNetStreamEvent_Writable);
    }
}

PrStatus finishPipe(PrNetStream* base) {
    stopSending(static_cast<PipeEnd*>(base));
    return PrStatus_Ok;
}

size_t queuedPipe(const PrNetStream*) {
    return 0;
}

PrNetError errorPipe(const PrNetStream*) {
    return PrNetError_None;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrNet* prNetNullCreate(void) {
    NullNet* network = allocZeroed<NullNet>();
    network->destroyFn = destroyNetwork;
    network->postFn = post;
    network->postBlockingFn = postBlocking;
    network->connectFn = connectNetwork;
    network->resolveFn = resolveNetwork;
    network->clockFn = clock;
    prMutexInit(&network->mutex);
    return network;
}

bool prNetNullRun(PrNet* net) {
    PR_ASSERT(net->destroyFn == destroyNetwork);
    return run(static_cast<NullNet*>(net));
}

void prNetNullAdvance(PrNet* net, double seconds) {
    PR_ASSERT(net->destroyFn == destroyNetwork);
    NullNet* network = static_cast<NullNet*>(net);
    double end = network->now + seconds;
    run(network);
    // Move to each timer's time in turn, so that a timer that another sets runs at its own time.
    for (double wait = prNetBackendTimerWait(network); wait >= 0 && network->now + wait <= end;
            wait = prNetBackendTimerWait(network)) {
        network->now += wait;
        run(network);
    }
    network->now = end;
    run(network);
}

void prNetNullCreatePair(PrNet* net, PrNetStreamFn PR_NULLABLE event, void* PR_NULLABLE firstContext,
        void* PR_NULLABLE secondContext, PrNetStream* PR_NULLABLE* PR_NONNULL first,
        PrNetStream* PR_NULLABLE* PR_NONNULL second) {
    PR_ASSERT(net->destroyFn == destroyNetwork);
    Pipe* pipe = allocZeroed<Pipe>();
    pipe->network = static_cast<NullNet*>(net);
    for (uint32_t i = 0; i < 2; ++i) {
        PipeEnd* end = &pipe->ends[i];
        end->destroyFn = destroyPipeEnd;
        end->setEventFn = setPipeEvent;
        end->readFn = readPipe;
        end->writeFn = writePipe;
        end->finishFn = finishPipe;
        end->queuedFn = queuedPipe;
        end->errorFn = errorPipe;
        end->pipe = pipe;
        end->event = event;
        end->context = i == 0 ? firstContext : secondContext;
        end->alive = true;
        end->armed = true;
        end->sending = true;
        postPipeEvent(end, PrNetStreamEvent_Open);
    }
    *first = &pipe->ends[0];
    *second = &pipe->ends[1];
}
