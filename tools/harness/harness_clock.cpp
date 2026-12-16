// The clock of the tests and the tools.

#include "tools/harness/harness_clock.h"

#include "pr/assert.h"
#include "pr/clock_select.h"

namespace harness {

PrClock* systemClock() {
    static PrClock* const clock = prClockCreate(PrClockBackend_Default);
    if (clock == nullptr)
        PR_FATAL("the build has no clock");
    return clock;
}

PrClock* manualClock() {
    static PrClock* const clock = prClockManualCreate(kTestMilliseconds, kTestSystemTime);
    return clock;
}

PrClockTime manualTime(double milliseconds) {
    return PrClockTime{milliseconds, prClockNow(manualClock()).clock};
}

} // namespace harness
