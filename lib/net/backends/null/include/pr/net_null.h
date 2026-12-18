// The null network: it connects to nothing, and its loop runs on its owner's thread when the owner runs it.

#pragma once

#include "pr/base.h"
#include "pr/clock.h"
#include "pr/net.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates a network that connects to nothing, whose timers count by `clock`, which must outlive it: prNetConnect
// returns NotSupported, and prNetResolve resolves an address to itself and a name to nothing. Its loop runs only when
// its owner calls prNetNullRun, on the owner's thread. It carries layers that answer requests themselves, such as an
// intercepting fetcher (pr/fetch_intercept.h), so that a host that runs it between its own tasks sees the same order on
// every run. prNetDestroy runs the tasks still posted, on the calling thread.
PrNet* prNetNullCreate(PrClock* clock);

// Runs the loop of `net`, a network that prNetNullCreate made: the tasks posted to it, the timers that are due, and the
// tasks that they post, until none is left. Returns true if anything ran. The calling thread is the loop's while the
// call runs, and a task must not call it.
bool prNetNullRun(PrNet* net);

// Moves the clock of `net`, which must be a manual clock (prClockManualCreate), forward by `milliseconds`, running the
// loop at the time of each timer that comes due on the way, in order, and then at the end.
void prNetNullAdvance(PrNet* net, double milliseconds);

// Creates both ends of an in-memory connection on `net`, which prNetNullCreate must have created. Tests use it to run a
// protocol's client against their own server. Each end reads what the other writes, in order, and each write is passed
// to the other end immediately. Each end delivers Open once the loop runs, and then the usual stream events as bytes
// arrive (pr/net.h). When one end finishes or is destroyed, the other reads end of stream after reading what was
// written before. Each end calls `event` with its own context, which prNetStreamSetEvent can replace.
void prNetNullCreatePair(PrNet* net, PrNetStreamFn PR_NULLABLE event, void* PR_NULLABLE firstContext,
    void* PR_NULLABLE secondContext, PrNetStream* PR_NULLABLE* PR_NONNULL first, PrNetStream* PR_NULLABLE* PR_NONNULL second);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
