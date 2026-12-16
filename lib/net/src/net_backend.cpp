// What the core does for network backends (pr/net_backend.h): it keeps their loops' timers.

#include "pr/net_backend.h"

#include "pr/assert.h"
#include "pr/memory.h"

#include "net/src/net_timers.h"

namespace pr_impl {

namespace {

// Returns the set timer of `net` that is due first, or null if none is set.
PrNetTimer* PR_NULLABLE nextTimer(const PrNet* net) {
    PrNetTimer* next = nullptr;
    if (net->timers == nullptr)
        return nullptr;
    for (PrNetTimer* timer : net->timers->timers) {
        if (timer->set && (next == nullptr || timer->due < next->due))
            next = timer;
    }
    return next;
}

// Returns the set timer of `net` that is due first by `now` and was set before pass `pass` began, or null if none is.
PrNetTimer* PR_NULLABLE nextDue(const PrNet* net, PrClockTime now, uint64_t pass) {
    PrNetTimer* next = nullptr;
    for (PrNetTimer* timer : net->timers->timers) {
        if (timer->set && timer->due <= now && timer->pass < pass && (next == nullptr || timer->due < next->due))
            next = timer;
    }
    return next;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

void prNetBackendRunTimers(PrNet* net) {
    if (net->timers == nullptr)
        return;
    // Find the next due timer again after each runs, since a timer's task may set, cancel or destroy any timer. A timer
    // that a task sets during the pass runs in a later pass, even if it is due already, so that a timer that sets
    // itself with no delay does not keep the pass from ending.
    PrClockTime now = prClockNow(net->clock);
    uint64_t pass = ++net->timers->pass;
    for (PrNetTimer* timer = nextDue(net, now, pass); timer != nullptr; timer = nextDue(net, now, pass)) {
        timer->set = false;
        timer->fn(timer->context);
        if (net->timers == nullptr)
            return;
    }
}

double prNetBackendTimerWait(const PrNet* net) {
    const PrNetTimer* next = nextTimer(net);
    if (next == nullptr)
        return -1;
    double wait = next->due - prClockNow(net->clock);
    return wait > 0 ? wait : 0;
}

void prNetBackendFreeTimers(PrNet* net) {
    if (net->timers == nullptr)
        return;
    PR_ASSERT(net->timers->timers.count == 0);
    net->timers->timers.reset();
    prMemoryFree(net->timers);
    net->timers = nullptr;
}
