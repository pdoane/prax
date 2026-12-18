// Aborting ongoing activities: AbortController and AbortSignal.
//
// dom - https://dom.spec.whatwg.org/#aborting-ongoing-activities

#include "dom/src/dom_abort.h"

#include "pr/alloc.h"
#include "pr/assert.h"

#include "dom/src/dom_event.h"

namespace pr_impl {
namespace {

// A controller and the signal that it holds a reference to (dom/#interface-abortcontroller).
struct DomAbortController {
    PrDomAbortSignal* signal;
};

PrDomAbortSignal* createSignal() {
    PrDomAbortSignal* signal = allocZeroed<PrDomAbortSignal>();
    signal->type = DomTargetType_AbortSignal;
    signal->references = 1;
    return signal;
}

void release(const PrDomAbortAlgorithm& algorithm) {
    if (algorithm.release != nullptr)
        algorithm.release(algorithm.context);
}

// Marks the signal aborted, and gives its reason handler `reason`.
void setReason(PrDomAbortSignal* signal, const void* PR_NULLABLE reason) {
    PR_ASSERT(!signal->aborted);
    signal->aborted = true;
    if (signal->reasonHandler != nullptr)
        signal->reasonHandler(signal->reasonContext, signal, reason);
}

// Makes `dependent` follow `source`, once.
void link(PrDomAbortSignal* dependent, PrDomAbortSignal* source) {
    if (dependent->sources.find(source) != kArrayMissing)
        return;
    dependent->sources.push(source);
    source->dependents.push(dependent);
}

// Runs the signal's abort algorithms and fires abort at it (dom/#run-the-abort-steps). Each algorithm leaves the list
// before it runs, so that an algorithm that another one removes does not run. An aborted signal adds none.
void runAbortSteps(PrDomAbortSignal* signal, PrClockTime time) {
    while (signal->algorithms.count != 0) {
        PrDomAbortAlgorithm algorithm = signal->algorithms.data[0].algorithm;
        signal->algorithms.erase(0);
        algorithm.invoke(algorithm.context, signal);
        release(algorithm);
    }
    signal->algorithms.reset();
    domEventFire(signal, "abort", time);
}

} // namespace

void domAbortSignalRetain(PrDomAbortSignal* signal) {
    ++signal->references;
}

void domAbortSignalRelease(PrDomAbortSignal* PR_NULLABLE signal) {
    if (signal == nullptr || --signal->references != 0)
        return;
    for (uint32_t i = 0; i < signal->sources.count; ++i)
        signal->sources.data[i]->dependents.removeFirst(signal);
    for (uint32_t i = 0; i < signal->dependents.count; ++i)
        signal->dependents.data[i]->sources.removeFirst(signal);
    signal->sources.reset();
    signal->dependents.reset();
    for (uint32_t i = 0; i < signal->algorithms.count; ++i)
        release(signal->algorithms.data[i].algorithm);
    signal->algorithms.reset();
    domListenersDestroy(signal->listeners);
    prMemoryFree(signal);
}

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrDomAbortController : DomAbortController {};

PrDomAbortSignal* PR_NULLABLE prDomAbortSignalQuery(PrDomEventTarget* PR_NULLABLE object) {
    return object != nullptr && object->type == DomTargetType_AbortSignal ? static_cast<PrDomAbortSignal*>(object) : nullptr;
}

PrDomAbortSignal* prDomAbortSignalCreate(void) {
    return createSignal();
}

PrDomAbortSignal* prDomAbortSignalCreateAborted(void) {
    PrDomAbortSignal* signal = createSignal();
    signal->aborted = true;
    return signal;
}

PrDomAbortSignal* prDomAbortSignalCreateDependent(PrDomAbortSignal* PR_NONNULL const* PR_NULLABLE signals, uint32_t count) {
    PrDomAbortSignal* result = createSignal();
    for (uint32_t i = 0; i < count; ++i) {
        if (signals[i]->aborted) {
            result->aborted = true;
            return result;
        }
    }
    result->dependent = true;
    for (uint32_t i = 0; i < count; ++i) {
        PrDomAbortSignal* signal = signals[i];
        if (!signal->dependent) {
            link(result, signal);
            continue;
        }
        // A dependent signal's sources are never dependent, so a chain of dependents follows the signals at its root.
        for (uint32_t j = 0; j < signal->sources.count; ++j) {
            PR_ASSERT(!signal->sources.data[j]->aborted && !signal->sources.data[j]->dependent);
            link(result, signal->sources.data[j]);
        }
    }
    return result;
}

void prDomAbortSignalRetain(PrDomAbortSignal* signal) {
    domAbortSignalRetain(signal);
}

void prDomAbortSignalRelease(PrDomAbortSignal* PR_NULLABLE signal) {
    domAbortSignalRelease(signal);
}

bool prDomAbortSignalAborted(const PrDomAbortSignal* signal) {
    return signal->aborted;
}

bool prDomAbortSignalHearsAbort(const PrDomAbortSignal* signal) {
    if (!signal->dependent || signal->aborted || signal->sources.count == 0)
        return false;
    if (signal->algorithms.count != 0)
        return true;
    // An event handler of abort is among the listeners while it has a value.
    const DomListeners* listeners = signal->listeners;
    for (uint32_t i = 0; listeners != nullptr && i < listeners->entries.count; ++i) {
        if (prRawStringView(&listeners->entries.data[i].type) == "abort")
            return true;
    }
    return false;
}

uint32_t prDomAbortSignalSourceCount(const PrDomAbortSignal* signal) {
    return signal->sources.count;
}

PrDomAbortSignal* prDomAbortSignalSource(const PrDomAbortSignal* signal, uint32_t index) {
    PR_ASSERT(index < signal->sources.count);
    return signal->sources.data[index];
}

void prDomAbortSignalSetReasonHandler(PrDomAbortSignal* signal, PrDomAbortReasonFn PR_NULLABLE invoke,
        void* PR_NULLABLE context) {
    signal->reasonHandler = invoke;
    signal->reasonContext = context;
}

void prDomAbortSignalSignalAbort(PrDomAbortSignal* signal, const void* PR_NULLABLE reason, PrClockTime time) {
    if (signal->aborted)
        return;
    setReason(signal, reason);
    // Every dependent is aborted before any listener runs, and each is held while the listeners run.
    RawArray<PrDomAbortSignal*> dependents;
    for (uint32_t i = 0; i < signal->dependents.count; ++i) {
        PrDomAbortSignal* dependent = signal->dependents.data[i];
        if (dependent->aborted)
            continue;
        setReason(dependent, reason);
        domAbortSignalRetain(dependent);
        dependents.push(dependent);
    }
    domAbortSignalRetain(signal);
    runAbortSteps(signal, time);
    for (uint32_t i = 0; i < dependents.count; ++i) {
        runAbortSteps(dependents.data[i], time);
        domAbortSignalRelease(dependents.data[i]);
    }
    domAbortSignalRelease(signal);
    dependents.reset();
}

uint32_t prDomAbortSignalAdd(PrDomAbortSignal* signal, const PrDomAbortAlgorithm* algorithm) {
    if (signal->aborted)
        return 0;
    if (algorithm->retain != nullptr)
        algorithm->retain(algorithm->context);
    uint32_t id = ++signal->lastId;
    signal->algorithms.push({*algorithm, id});
    return id;
}

void prDomAbortSignalRemove(PrDomAbortSignal* signal, uint32_t id) {
    for (uint32_t i = 0; i < signal->algorithms.count; ++i) {
        if (signal->algorithms.data[i].id == id) {
            PrDomAbortAlgorithm algorithm = signal->algorithms.data[i].algorithm;
            signal->algorithms.erase(i);
            release(algorithm);
            return;
        }
    }
}

PrDomAbortController* prDomAbortControllerCreate(void) {
    PrDomAbortController* controller = allocZeroed<PrDomAbortController>();
    controller->signal = createSignal();
    return controller;
}

void prDomAbortControllerDestroy(PrDomAbortController* PR_NULLABLE controller) {
    if (controller == nullptr)
        return;
    domAbortSignalRelease(controller->signal);
    prMemoryFree(controller);
}

PrDomAbortSignal* prDomAbortControllerSignal(PrDomAbortController* controller) {
    return controller->signal;
}

void prDomAbortControllerAbort(PrDomAbortController* controller, const void* PR_NULLABLE reason, PrClockTime time) {
    prDomAbortSignalSignalAbort(controller->signal, reason, time);
}
