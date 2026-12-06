#include "pr/byte_view.h"
#include "pr/raw_array.h"

#include "date_time/src/time_zone_tzif.h"

#include "tools/harness/test.h"

using namespace pr_impl;

TEST_CASE("a TZ string's rule gives its offsets, the change to its other offset, and the change back") {
    TimeZoneTzifRule rule = {};
    REQUIRE(timeZoneTzifReadRule("EST5EDT,M3.2.0,M11.1.0", &rule));
    CHECK(rule.standard == -5 * 3600);
    CHECK(rule.other == -4 * 3600);
    CHECK(rule.changes);
    CHECK(rule.start.kind == TimeZoneTzifDay_Weekday);
    CHECK(rule.start.month == 3);
    CHECK(rule.start.week == 2);
    CHECK(rule.end.time == 2 * 3600);
    // A designation in angle brackets, and an offset with minutes.
    REQUIRE(timeZoneTzifReadRule("<+0330>-3:30", &rule));
    CHECK(rule.standard == 3 * 3600 + 1800);
    CHECK(!rule.changes);
    // A rule whose other offset is below its standard one, and a change at a time past midnight.
    REQUIRE(timeZoneTzifReadRule("IST-1GMT0,M10.5.0,M3.5.0/1", &rule));
    CHECK(rule.standard == 3600);
    CHECK(rule.other == 0);
    CHECK(rule.end.time == 3600);
    // Days of the year, with and without February 29, and a time beyond a day, as RFC 9636 extends POSIX's.
    REQUIRE(timeZoneTzifReadRule("<-03>3<-02>,J60/-1,300/167", &rule));
    CHECK(rule.start.kind == TimeZoneTzifDay_Julian);
    CHECK(rule.start.day == 60);
    CHECK(rule.start.time == -3600);
    CHECK(rule.end.kind == TimeZoneTzifDay_Ordinal);
    CHECK(rule.end.time == 167 * 3600);
    CHECK(!timeZoneTzifReadRule("EST", &rule));
    CHECK(!timeZoneTzifReadRule("EST5EDT,M3.2.0", &rule));
    CHECK(!timeZoneTzifReadRule("EST5EDT,M13.2.0,M11.1.0", &rule));
}

TEST_CASE("a TZif file's offsets are its transitions', its first type's before them, and its rule's after them") {
    // A file of version 2 with two transitions in 2026 and a footer, written as zic writes America/New_York's.
    const uint8_t header[] = {'T', 'Z', 'i', 'f', '2', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    RawArray<uint8_t> file = {};
    auto word = [&](uint32_t v) {
        for (int shift = 24; shift >= 0; shift -= 8)
            file.push(uint8_t(v >> shift));
    };
    auto counts = [&](uint32_t times) {
        file.append(header, sizeof(header));
        word(0);
        word(0);
        word(0);
        word(times);
        word(3);
        word(12);
    };
    auto types = [&] {
        const int32_t offsets[] = {-17762, -4 * 3600, -5 * 3600};
        const uint8_t dst[] = {0, 1, 0};
        for (uint32_t i = 0; i < 3; ++i) {
            word(uint32_t(offsets[i]));
            file.push(dst[i]);
            file.push(uint8_t(i * 4));
        }
        file.append(reinterpret_cast<const uint8_t*>("LMT\0EDT\0EST\0"), 12);
    };
    // The block of 32-bit times holds none.
    counts(0);
    types();
    counts(2);
    const int64_t times[] = {1772953200, 1793512800};
    for (int64_t t : times) {
        word(uint32_t(uint64_t(t) >> 32));
        word(uint32_t(t));
    }
    file.push(1);
    file.push(2);
    types();
    const char footer[] = "\nEST5EDT,M3.2.0,M11.1.0\n";
    file.append(reinterpret_cast<const uint8_t*>(footer), sizeof(footer) - 1);

    TimeZoneTzif zone = {};
    REQUIRE(timeZoneTzifRead(PrByteView{file.data, file.count}, &zone));
    CHECK(timeZoneTzifOffset(zone, 0).seconds == -17762);
    PrTimeZoneOffset summer = timeZoneTzifOffset(zone, 1772953200);
    CHECK(summer.seconds == -4 * 3600);
    CHECK(summer.daylight);
    CHECK(timeZoneTzifOffset(zone, 1793512800).seconds == -5 * 3600);
    CHECK(!timeZoneTzifOffset(zone, 1793512800).daylight);
    // 2300-07-15, under the footer's rule.
    CHECK(timeZoneTzifOffset(zone, 10430683200).seconds == -4 * 3600);
    CHECK(!timeZoneTzifRead(PrByteView{file.data, file.count - 30}, &zone));
    timeZoneTzifReset(&zone);
    file.reset();
}
