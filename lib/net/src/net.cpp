// Networks: connections to hosts, and the loop that runs their callbacks.

#include "pr/net.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/memory.h"
#include "pr/mutex.h"
#include "pr/net_backend.h"
#include "pr/raw_array.h"
#include "pr/thread.h"

#include "net/src/net_timers.h"

namespace pr_impl {

namespace {

// A traced stream: it forwards each call to `inner`, reports the bytes written and read to `trace`, and delivers
// `inner`'s events as its own.
struct TraceStream : PrNetStream {
    PrNetStream* inner;
    PrNetTrace trace;
    PrNetStreamFn PR_NULLABLE event;
    void* PR_NULLABLE eventContext;
};

TraceStream* traceOf(PrNetStream* stream) {
    return static_cast<TraceStream*>(stream);
}

const TraceStream* traceOf(const PrNetStream* stream) {
    return static_cast<const TraceStream*>(stream);
}

void traceDestroy(PrNetStream* stream) {
    TraceStream* traced = traceOf(stream);
    prNetStreamDestroy(traced->inner);
    if (traced->trace.destroyed != nullptr)
        traced->trace.destroyed(traced->trace.context);
    prMemoryFree(traced);
}

void traceEvent(void* PR_NULLABLE context, PrNetStream*, PrNetStreamEvent event) {
    TraceStream* traced = static_cast<TraceStream*>(context);
    if (traced->event != nullptr)
        traced->event(traced->eventContext, traced, event);
}

void traceSetEvent(PrNetStream* stream, PrNetStreamFn PR_NULLABLE event, void* PR_NULLABLE context) {
    TraceStream* traced = traceOf(stream);
    traced->event = event;
    traced->eventContext = context;
    prNetStreamSetEvent(traced->inner, event != nullptr ? traceEvent : nullptr, traced);
}

size_t traceRead(PrNetStream* stream, uint8_t* output, size_t capacity) {
    TraceStream* traced = traceOf(stream);
    size_t read = prNetStreamRead(traced->inner, output, capacity);
    if (read != 0)
        traced->trace.bytes(traced->trace.context, PrNetDirection_Received, PrByteView{output, read});
    return read;
}

void traceWrite(PrNetStream* stream, PrByteView bytes) {
    TraceStream* traced = traceOf(stream);
    traced->trace.bytes(traced->trace.context, PrNetDirection_Sent, bytes);
    prNetStreamWrite(traced->inner, bytes);
}

PrStatus traceFinish(PrNetStream* stream) {
    return prNetStreamFinish(traceOf(stream)->inner);
}

size_t traceQueued(const PrNetStream* stream) {
    return prNetStreamQueued(traceOf(stream)->inner);
}

PrNetError traceError(const PrNetStream* stream) {
    return prNetStreamError(traceOf(stream)->inner);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

void prNetDestroy(PrNet* PR_NULLABLE net) {
    if (net != nullptr)
        net->destroyFn(net);
}

void prNetPost(PrNet* net, PrNetTaskFn fn, void* PR_NULLABLE context) {
    net->postFn(net, fn, context);
}

void prNetPostBlocking(PrNet* net, PrNetTaskFn fn, void* PR_NULLABLE context) {
    if (net->postBlockingFn != nullptr) {
        net->postBlockingFn(net, fn, context);
        return;
    }
    // The task runs on the loop's thread, and the caller waits until it has.
    struct Blocking {
        PrNetTaskFn fn;
        void* PR_NULLABLE context;
        PrMutex mutex;
        PrCondition done;
        bool finished;
    };
    Blocking blocking{.fn = fn, .context = context};
    prMutexInit(&blocking.mutex);
    prConditionInit(&blocking.done);
    prNetPost(net, [](void* PR_NULLABLE data) {
        Blocking* task = static_cast<Blocking*>(data);
        task->fn(task->context);
        prMutexLock(&task->mutex);
        task->finished = true;
        prConditionSignal(&task->done);
        prMutexUnlock(&task->mutex);
    }, &blocking);
    prMutexLock(&blocking.mutex);
    while (!blocking.finished)
        prConditionWait(&blocking.done, &blocking.mutex);
    prMutexUnlock(&blocking.mutex);
    prConditionReset(&blocking.done);
    prMutexReset(&blocking.mutex);
}

PrStatus prNetConnect(PrNet* net, const PrNetConnectDesc* desc, PrNetStream* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    PrStatus status = net->connectFn(net, desc, out);
    PR_ASSERT(status != PrStatus_Ok || *out != nullptr);
    return status;
}

PrStatus prNetResolve(PrNet* net, PrStringView host, PrNetResolvedFn fn, void* PR_NULLABLE context,
        PrNetResolution* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    PrStatus status = net->resolveFn(net, host, fn, context, out);
    PR_ASSERT(status != PrStatus_Ok || *out != nullptr);
    return status;
}

void prNetResolutionDestroy(PrNetResolution* PR_NULLABLE resolution) {
    if (resolution != nullptr)
        resolution->destroyFn(resolution);
}

PrStatus prNetListen(PrNet* net, const PrNetListenDesc* desc, PrNetListener* PR_NULLABLE* PR_NONNULL out) {
    PR_ASSERT(desc->accept != nullptr);
    *out = nullptr;
    if (net->listenFn == nullptr)
        return PrStatus_NotSupported;
    PrStatus status = net->listenFn(net, desc, out);
    PR_ASSERT(status != PrStatus_Ok || *out != nullptr);
    return status;
}

void prNetListenerDestroy(PrNetListener* PR_NULLABLE listener) {
    if (listener != nullptr)
        listener->destroyFn(listener);
}

uint16_t prNetListenerPort(const PrNetListener* listener) {
    return listener->portFn(listener);
}

void prNetStreamDestroy(PrNetStream* PR_NULLABLE stream) {
    if (stream != nullptr)
        stream->destroyFn(stream);
}

void prNetStreamSetEvent(PrNetStream* stream, PrNetStreamFn PR_NULLABLE event, void* PR_NULLABLE context) {
    stream->setEventFn(stream, event, context);
}

size_t prNetStreamRead(PrNetStream* stream, uint8_t* PR_NULLABLE output, size_t capacity) {
    PR_ASSERT(output != nullptr || capacity == 0);
    if (capacity == 0)
        return 0;
    return stream->readFn(stream, output, capacity);
}

void prNetStreamWrite(PrNetStream* stream, PrByteView bytes) {
    PR_ASSERT(bytes.data != nullptr || bytes.size == 0);
    if (bytes.size != 0)
        stream->writeFn(stream, bytes);
}

PrStatus prNetStreamFinish(PrNetStream* stream) {
    if (stream->finishFn == nullptr)
        return PrStatus_NotSupported;
    return stream->finishFn(stream);
}

size_t prNetStreamQueued(const PrNetStream* stream) {
    return stream->queuedFn(stream);
}

PrNetError prNetStreamError(const PrNetStream* stream) {
    return stream->errorFn(stream);
}

PrNetStream* prNetStreamTrace(PrNetStream* inner, const PrNetTrace* trace) {
    TraceStream* stream = allocZeroed<TraceStream>();
    stream->destroyFn = traceDestroy;
    stream->setEventFn = traceSetEvent;
    stream->readFn = traceRead;
    stream->writeFn = traceWrite;
    stream->finishFn = traceFinish;
    stream->queuedFn = traceQueued;
    stream->errorFn = traceError;
    stream->inner = inner;
    stream->trace = *trace;
    return stream;
}

// Timers

PrNetTimer* prNetTimerCreate(PrNet* net, PrNetTaskFn fn, void* PR_NULLABLE context) {
    if (net->timers == nullptr)
        net->timers = allocZeroed<PrNetTimers>();
    PrNetTimer* timer = allocZeroed<PrNetTimer>();
    timer->net = net;
    timer->fn = fn;
    timer->context = context;
    net->timers->timers.push(timer);
    return timer;
}

void prNetTimerDestroy(PrNetTimer* PR_NULLABLE timer) {
    if (timer == nullptr)
        return;
    RawArray<PrNetTimer*>& timers = timer->net->timers->timers;
    for (uint32_t i = 0; i < timers.count; ++i) {
        if (timers.data[i] == timer) {
            timers.erase(i);
            break;
        }
    }
    prMemoryFree(timer);
}

void prNetTimerSet(PrNetTimer* timer, double milliseconds) {
    timer->due = prClockNow(timer->net->clock) + (milliseconds > 0 ? milliseconds : 0);
    timer->pass = timer->net->timers != nullptr ? timer->net->timers->pass : 0;
    timer->set = true;
}

void prNetTimerCancel(PrNetTimer* timer) {
    timer->set = false;
}

bool prNetTimerIsSet(const PrNetTimer* timer) {
    return timer->set;
}

const PrClock* prNetClock(const PrNet* net) {
    return net->clock;
}

void prNetClockMoved(PrNet* net) {
    // A loop runs the timers that are due after the tasks that it runs, and posting wakes it.
    net->postFn(net, [](void* PR_NULLABLE) {}, nullptr);
}
