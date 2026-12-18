// The timers of a network's loop (pr/net.h), which the core keeps for every backend (pr/net_backend.h).

#pragma once

#include "pr/base.h"
#include "pr/net.h"
#include "pr/raw_array.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A timer, and when it fires, by the loop's clock.
struct NetTimer {
    PrNet* net;
    PrNetTaskFn fn;
    void* PR_NULLABLE context;
    PrClockTime due;                // while `set`, on the network's clock
    uint64_t pass;                  // the pass of the timers (NetTimers::pass) during which it was last set
    bool set;
};

// A network's timers, which it holds while any exists.
struct NetTimers {
    RawArray<PrNetTimer*> timers;
    uint64_t pass;                  // counts prNetBackendRunTimers's passes
};

} // namespace pr_impl

// C opaque types
struct PrNetTimer : pr_impl::NetTimer {};
struct PrNetTimers : pr_impl::NetTimers {};

PR_ASSUME_NONNULL_END
