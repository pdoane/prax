#include "pr/clock.h"
#include "pr/clock_select.h"

int prTestClockCApi(void);

// The public headers compiled as C. A manual clock reads what it was made with, and destroying no clock does nothing.
int prTestClockCApi(void) {
    prClockDestroy(NULL);
    PrClock* clock = prClockManualCreate(5, prTimeSystemFromUnix(0, 0));
    prClockManualAdvance(clock, 5);
    PrClockTime now = prClockNow(clock);
    bool moved = now.milliseconds == 10 && prClockTimeSince(prClockTimeAfter(now, 5), now) == 5 &&
        prClockTimeIsNone(prClockTimeNone());
    prClockDestroy(clock);
    PrClock* system = prClockCreate(PrClockBackend_Default);
    bool created = system != NULL && prClockSystemNow(system).ticks > kPrTimeSystemUnixEpoch;
    prClockDestroy(system);
    return moved && created ? 0 : 1;
}
