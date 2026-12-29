#include "pr/date_time.h"
#include "pr/string_ops.h"
#include "pr/time_zone.h"
#include "pr/time_zones.h"

#include "tools/harness/test.h"

namespace pr_impl {
namespace {

// Returns the seconds since 1970-01-01 00:00 of a date and time of day, as UTC or as a zone's clock shows it.
int64_t secondsOf(int64_t year, uint8_t month, uint8_t day, uint32_t hour, uint32_t minute) {
    PrDateTime date = {.year = year, .month = month, .day = day};
    return prDateTimeToDays(date) * 86400 + hour * 3600 + minute * 60;
}

PrTimeZone zoneNamed(const char* name) {
    PrTimeZone zone = prTimeZoneFromName(name, nullptr);
    REQUIRE(zone != kPrTimeZoneMissing);
    return zone;
}

} // namespace
} // namespace pr_impl

extern "C" int prTestDateTimeCApi(void);

using namespace pr_impl;

TEST_CASE("the C API compiles as C") {
    CHECK(prTestDateTimeCApi() == 0);
}

TEST_CASE("the zones are their primary identifiers, sorted, and UTC among them") {
    REQUIRE(prTimeZoneCount() > 400);
    for (uint32_t zone = 1; zone < prTimeZoneCount(); ++zone)
        CHECK(prStringCompare(prTimeZoneName(PrTimeZone(zone - 1)), prTimeZoneName(PrTimeZone(zone))) < 0);
    CHECK(prTimeZoneName(PrTimeZone_UTC) == "UTC");
    CHECK(prTimeZoneName(PrTimeZone_America_New_York) == "America/New_York");
    CHECK(prTimeZoneName(PrTimeZone_Etc_GmtMinus14) == "Etc/GMT-14");
}

TEST_CASE("a name is matched without case, and names its zone as the database spells it") {
    PrStringView spelled = {};
    PrTimeZone kolkata = prTimeZoneFromName("asia/calcutta", &spelled);
    CHECK(spelled == "Asia/Calcutta");
    CHECK(prTimeZoneName(kolkata) == "Asia/Kolkata");
    CHECK(prTimeZoneName(zoneNamed("Australia/Canberra")) == "Australia/Sydney");
    CHECK(prTimeZoneName(zoneNamed("Etc/UTC")) == "UTC");
    CHECK(prTimeZoneName(zoneNamed("Etc/GMT")) == "UTC");
    CHECK(prTimeZoneName(zoneNamed("ETC/GMT+5")) == "Etc/GMT+5");
    CHECK(prTimeZoneFromName("Mars/Olympus_Mons", nullptr) == kPrTimeZoneMissing);
    CHECK(prTimeZoneFromName("PST", nullptr) == kPrTimeZoneMissing);
    CHECK(prTimeZoneFromName("", nullptr) == kPrTimeZoneMissing);
}

TEST_CASE("an offset time zone keeps its offset, and is named by it") {
    PrTimeZone india = prTimeZoneFromOffset(330);
    CHECK(india >= prTimeZoneCount());
    CHECK(prTimeZoneName(india) == "+05:30");
    CHECK(prTimeZoneName(prTimeZoneFromOffset(-kPrTimeZoneMaxOffsetMinutes)) == "-23:59");
    CHECK(prTimeZoneName(prTimeZoneFromOffset(0)) == "+00:00");
    CHECK(prTimeZoneFromOffset(kPrTimeZoneMaxOffsetMinutes + 1) == kPrTimeZoneMissing);
    int32_t minutes = 0;
    CHECK(prTimeZoneIsOffset(india, &minutes));
    CHECK(minutes == 330);
    CHECK(!prTimeZoneIsOffset(PrTimeZone_UTC, nullptr));
    PrStringView spelled = {};
    CHECK(prTimeZoneFromName("+0530", &spelled) == india);
    CHECK(spelled == "+05:30");
    CHECK(prTimeZoneFromName("+05", nullptr) == prTimeZoneFromOffset(300));
    CHECK(prTimeZoneFromName("-05:00", nullptr) == prTimeZoneFromOffset(-300));
    CHECK(prTimeZoneFromName("+24:00", nullptr) == kPrTimeZoneMissing);
    CHECK(prTimeZoneFromName("+05:3", nullptr) == kPrTimeZoneMissing);
    int64_t summer = secondsOf(2026, 7, 1, 12, 0);
    CHECK(prTimeZoneOffsetSeconds(india, summer) == 330 * 60);
    int32_t offsets[2] = {};
    REQUIRE(prTimeZoneLocalOffsets(india, summer, offsets) == 1);
    CHECK(offsets[0] == 330 * 60);
}

TEST_CASE("a link to a zone of another country is a zone of its own, with its target's offsets") {
    PrTimeZone bratislava = zoneNamed("Europe/Bratislava");
    PrTimeZone prague = zoneNamed("Europe/Prague");
    CHECK(bratislava != prague);
    CHECK(prTimeZoneName(bratislava) == "Europe/Bratislava");
    int64_t summer = secondsOf(2026, 7, 1, 12, 0);
    CHECK(prTimeZoneOffsetSeconds(bratislava, summer) == prTimeZoneOffsetSeconds(prague, summer));
}

TEST_CASE("a zone's offset is its history's, from local mean time to the rule that repeats past the database's years") {
    PrTimeZone newYork = zoneNamed("America/New_York");
    CHECK(prTimeZoneOffsetSeconds(newYork, secondsOf(1800, 1, 1, 0, 0)) == -(4 * 3600 + 56 * 60 + 2));
    CHECK(prTimeZoneOffsetSeconds(newYork, secondsOf(2026, 1, 15, 12, 0)) == -5 * 3600);
    CHECK(prTimeZoneOffsetSeconds(newYork, secondsOf(2026, 7, 15, 12, 0)) == -4 * 3600);
    CHECK(prTimeZoneOffsetSeconds(newYork, secondsOf(2300, 1, 15, 12, 0)) == -5 * 3600);
    CHECK(prTimeZoneOffsetSeconds(newYork, secondsOf(2300, 7, 15, 12, 0)) == -4 * 3600);
    // Daylight saving time starts at 2:00 on the second Sunday of March, 7:00 UTC, in 2026 and in 2300.
    CHECK(prTimeZoneOffsetSeconds(newYork, secondsOf(2026, 3, 8, 6, 59)) == -5 * 3600);
    CHECK(prTimeZoneOffsetSeconds(newYork, secondsOf(2026, 3, 8, 7, 0)) == -4 * 3600);
    CHECK(prTimeZoneOffsetSeconds(newYork, secondsOf(2300, 3, 11, 6, 59)) == -5 * 3600);
    CHECK(prTimeZoneOffsetSeconds(newYork, secondsOf(2300, 3, 11, 7, 0)) == -4 * 3600);

    // Ireland's standard time is its summer time, and its winter saving is negative.
    PrTimeZone dublin = zoneNamed("Europe/Dublin");
    CHECK(prTimeZoneOffsetSeconds(dublin, secondsOf(2026, 1, 15, 12, 0)) == 0);
    CHECK(prTimeZoneOffsetSeconds(dublin, secondsOf(2026, 7, 15, 12, 0)) == 3600);
    // Lord Howe Island saves half an hour.
    PrTimeZone lordHowe = zoneNamed("Australia/Lord_Howe");
    CHECK(prTimeZoneOffsetSeconds(lordHowe, secondsOf(2026, 1, 15, 12, 0)) == 11 * 3600);
    CHECK(prTimeZoneOffsetSeconds(lordHowe, secondsOf(2026, 7, 15, 12, 0)) == 10 * 3600 + 1800);
    CHECK(prTimeZoneOffsetSeconds(zoneNamed("Asia/Kolkata"), secondsOf(2026, 1, 15, 12, 0)) == 5 * 3600 + 1800);
    CHECK(prTimeZoneOffsetSeconds(PrTimeZone_UTC, secondsOf(2026, 1, 15, 12, 0)) == 0);
}

TEST_CASE("a zone's clock keeps daylight time in summer, also where the database saves less than none in winter") {
    // 2026-07-01 and 2026-01-15, at noon UTC.
    constexpr int64_t kSummer = 1782907200;
    constexpr int64_t kWinter = 1768478400;
    PrTimeZoneOffset summer = prTimeZoneOffset(PrTimeZone_America_New_York, kSummer);
    CHECK(summer.seconds == -4 * 3600);
    CHECK(summer.daylight);
    CHECK(!prTimeZoneOffset(PrTimeZone_America_New_York, kWinter).daylight);
    // Ireland's winter is a saving of -1:00 below its standard offset of +1:00.
    PrTimeZoneOffset irish = prTimeZoneOffset(PrTimeZone_Europe_Dublin, kSummer);
    CHECK(irish.seconds == 3600);
    CHECK(irish.daylight);
    PrTimeZoneOffset greenwich = prTimeZoneOffset(PrTimeZone_Europe_Dublin, kWinter);
    CHECK(greenwich.seconds == 0);
    CHECK(!greenwich.daylight);
    CHECK(!prTimeZoneOffset(PrTimeZone_Asia_Kolkata, kSummer).daylight);
    // Britain kept +1:00 all year from 1968 to 1971 as its standard time.
    CHECK(prTimeZoneOffset(PrTimeZone_Europe_London, 0).seconds == 3600);
    CHECK(!prTimeZoneOffset(PrTimeZone_Europe_London, 0).daylight);
}

TEST_CASE("a local time has the offsets of the moments that show it: none in a gap, two where the clock goes back") {
    PrTimeZone newYork = zoneNamed("America/New_York");
    int32_t offsets[2] = {};
    REQUIRE(prTimeZoneLocalOffsets(newYork, secondsOf(2026, 6, 1, 12, 0), offsets) == 1);
    CHECK(offsets[0] == -4 * 3600);
    CHECK(prTimeZoneLocalOffsets(newYork, secondsOf(2026, 3, 8, 2, 30), offsets) == 0);
    REQUIRE(prTimeZoneLocalOffsets(newYork, secondsOf(2026, 11, 1, 1, 30), offsets) == 2);
    CHECK(offsets[0] == -4 * 3600);
    CHECK(offsets[1] == -5 * 3600);
    REQUIRE(prTimeZoneLocalOffsets(newYork, secondsOf(2300, 11, 4, 1, 30), offsets) == 2);
    CHECK(offsets[0] == -4 * 3600);
}

TEST_CASE("a zone's clock shows the date and time of a moment at its offset then, a day apart from UTC's at times") {
    PrTimeZone tokyo = zoneNamed("Asia/Tokyo");
    PrTimeSystem lateUtc = prDateTimeToSystem(PrDateTime{.year = 2026, .month = 12, .day = 31, .hour = 20});
    PrDateTime shown = prTimeZoneDateTime(tokyo, lateUtc);
    CHECK(shown.year == 2027);
    CHECK(shown.month == 1);
    CHECK(shown.day == 1);
    CHECK(shown.hour == 5);
    PrDateTime summer = prTimeZoneDateTime(zoneNamed("America/New_York"),
        prDateTimeToSystem(PrDateTime{.year = 2026, .month = 7, .day = 1, .hour = 2}));
    CHECK(summer.day == 30);
    CHECK(summer.hour == 22);
}

TEST_CASE("every zone of the database that the build includes reads, with offsets within a day of UTC") {
    const int64_t kTimes[] = {secondsOf(1800, 1, 1, 0, 0), secondsOf(2026, 7, 15, 12, 0), secondsOf(2300, 1, 1, 0, 0)};
    for (PrTimeZone zone = 0; zone < prTimeZoneCount(); ++zone) {
        INFO(String(prTimeZoneName(zone)));
        for (int64_t time : kTimes) {
            int32_t offset = prTimeZoneOffsetSeconds(zone, time);
            CHECK((offset > -86400 && offset < 86400));
        }
    }
}
