// Waiting in tests for what another thread or process does.

#pragma once

#include "pr/base.h"
#include "pr/thread.h"

PR_ASSUME_NONNULL_BEGIN

namespace harness {

// Calls `done` until it returns true, sleeping briefly between calls, as a test waits for what another thread or
// process does. `done` may also do the work that the wait needs, as running a frame or pumping a queue. The wait has no
// bound of its own: a test binary's watchdog names a case that runs too long (tools/harness/test_main.cpp).
template <typename Done>
void waitUntil(Done done) {
    while (!done())
        prThreadSleep(0.25);
}

} // namespace harness

PR_ASSUME_NONNULL_END
