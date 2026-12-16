// The POSIX backend of the performance counter.

#include "pr/core_posix_perf.h"

#include "pr/core_posix_fail.h"

#include <time.h>

uint64_t prCorePosixPerfNow(void) {
    timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
        prCorePosixFailed("performance counter is unavailable", PrStringView(__FILE__), uint32_t(__LINE__));
    return uint64_t(now.tv_sec) * 1000000000 + uint64_t(now.tv_nsec);
}

double prCorePosixPerfMilliseconds(uint64_t ticks) {
    return double(ticks) / 1e6;
}
