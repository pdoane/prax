// Networks: connections to hosts, and the loop that runs their callbacks.

#include "pr/net.h"

#include "pr/assert.h"
#include "pr/mutex.h"
#include "pr/net_backend.h"
#include "pr/thread.h"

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
