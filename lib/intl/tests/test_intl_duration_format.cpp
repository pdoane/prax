#include "pr/intl_duration_format.h"

#include "tools/harness/test.h"

using namespace pr_impl;

TEST_CASE("a duration is valid with integers of one sign, short of 2^53 seconds exactly") {
    PrIntlDuration duration = {};
    duration.values[PrIntlDurationUnit_Hours] = 1;
    duration.values[PrIntlDurationUnit_Minutes] = 30;
    CHECK(prIntlDurationIsValid(&duration));
    duration.values[PrIntlDurationUnit_Minutes] = -30;
    CHECK(!prIntlDurationIsValid(&duration));
    duration = {};
    duration.values[PrIntlDurationUnit_Seconds] = 9007199254740991;
    duration.values[PrIntlDurationUnit_Nanoseconds] = 999999999;
    CHECK(prIntlDurationIsValid(&duration));
    duration.values[PrIntlDurationUnit_Nanoseconds] = 1000000000;
    CHECK(!prIntlDurationIsValid(&duration));
    duration = {};
    duration.values[PrIntlDurationUnit_Years] = 4294967296.0;
    CHECK(!prIntlDurationIsValid(&duration));
    duration.values[PrIntlDurationUnit_Years] = 0.5;
    CHECK(!prIntlDurationIsValid(&duration));
}
