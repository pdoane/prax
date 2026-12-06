#include "pr/intl.h"
#include "pr/intl_collation.h"
#include "pr/intl_currency.h"
#include "pr/intl_region.h"
#include "pr/intl_time_zone.h"
#include "pr/locale.h"
#include "pr/string_ops.h"
#include "pr/time_zones.h"

#include "intl/tests/intl_test.h"

#include "tools/harness/test.h"

using namespace pr_impl;

TEST_CASE("a region prefers its calendars in order, and a region that the data does not name prefers the world's") {
    PrCalendar calendars[8] = {};
    REQUIRE(prIntlRegionCalendars(PrRegion_TH, calendars, 8) == 2);
    CHECK(calendars[0] == PrCalendar_Buddhist);
    CHECK(calendars[1] == PrCalendar_Gregory);
    REQUIRE(prIntlRegionCalendars(PrRegion_IR, calendars, 1) == 5);
    CHECK(calendars[0] == PrCalendar_Persian);
    REQUIRE(prIntlRegionCalendars(PrRegion_001, calendars, 8) == 1);
    CHECK(calendars[0] == PrCalendar_Gregory);
    CHECK(prIntlRegionCalendars(PrRegion_AQ, nullptr, 0) == 1);
}

TEST_CASE("a language keeps its own hour cycle in a region where the data gives one, else the region's") {
    CHECK(prIntlRegionHourCycles(PrRegion_US, PrLanguage_En).preferred == PrHourCycle_H12);
    CHECK(prIntlRegionHourCycles(PrRegion_GB, PrLanguage_En).preferred == PrHourCycle_H23);
    CHECK(prIntlRegionHourCycles(PrRegion_001, PrLanguage_Fr).preferred == PrHourCycle_H23);
    CHECK(prIntlRegionHourCycles(PrRegion_001, PrLanguage_En).preferred == PrHourCycle_H12);
    // Japan's clocks keep h23, and h11 when they count 12 hours.
    PrIntlHourCycles japan = prIntlRegionHourCycles(PrRegion_JP, PrLanguage_Ja);
    CHECK(japan.preferred == PrHourCycle_H23);
    CHECK(japan.twelveHour == PrHourCycle_H11);
    CHECK(japan.twentyFourHour == PrHourCycle_H23);
    CHECK(prIntlRegionHourCycles(PrRegion_US, PrLanguage_En).twentyFourHour == PrHourCycle_H23);
}

TEST_CASE("a region's week starts on its first day, and its weekend may wrap past Saturday") {
    PrIntlWeek us = prIntlRegionWeek(PrRegion_US);
    CHECK(us.firstDay == PrDateTimeWeekday_Sunday);
    CHECK(us.weekendStart == PrDateTimeWeekday_Saturday);
    CHECK(us.weekendEnd == PrDateTimeWeekday_Sunday);
    CHECK(us.minimalDays == 1);
    PrIntlWeek gb = prIntlRegionWeek(PrRegion_GB);
    CHECK(gb.firstDay == PrDateTimeWeekday_Monday);
    CHECK(gb.minimalDays == 4);
    PrIntlWeek ir = prIntlRegionWeek(PrRegion_IR);
    CHECK(ir.firstDay == PrDateTimeWeekday_Saturday);
    CHECK(ir.weekendStart == PrDateTimeWeekday_Friday);
    CHECK(ir.weekendEnd == PrDateTimeWeekday_Friday);
}

TEST_CASE("a time zone keeps the time of its region, and UTC of none") {
    CHECK(prIntlTimeZoneRegion(prTimeZoneFromName("America/New_York", nullptr)) == PrRegion_US);
    CHECK(prIntlTimeZoneRegion(prTimeZoneFromName("Europe/Bratislava", nullptr)) == PrRegion_SK);
    CHECK(prIntlTimeZoneRegion(PrTimeZone_UTC) == PrRegion_None);
    CHECK(prIntlTimeZoneRegion(prTimeZoneFromName("Etc/GMT+5", nullptr)) == PrRegion_None);
}

TEST_CASE("a locale has its language's collations and root's, and a missing locale has root's" * intlNeeds("de", "zh")) {
    PrCollation collations[PrCollation_Count] = {};
    uint32_t count = prIntlLocaleCollations(prIntlLocaleFromId("de"), collations, PrCollation_Count);
    REQUIRE(count == 3);
    CHECK(collations[0] == PrCollation_Emoji);
    CHECK(collations[1] == PrCollation_Eor);
    CHECK(collations[2] == PrCollation_Phonebk);
    // zh-Hant has no collations of its own, and takes zh's.
    count = prIntlLocaleCollations(prIntlLocaleFromId("zh-Hant"), collations, PrCollation_Count);
    REQUIRE(count == 6);
    CHECK(collations[2] == PrCollation_Pinyin);
    CHECK(collations[3] == PrCollation_Stroke);
    REQUIRE(prIntlLocaleCollations(kPrIntlLocaleMissing, collations, PrCollation_Count) == 2);
    CHECK(collations[0] == PrCollation_Emoji);
    count = prIntlCollations(collations, PrCollation_Count);
    for (uint32_t i = 0; i < count; ++i) {
        CHECK(collations[i] != PrCollation_Standard);
        CHECK(collations[i] != PrCollation_Search);
    }
}

TEST_CASE("the currencies are CLDR's codes, sorted") {
    uint32_t count = prIntlCurrencyCount();
    REQUIRE(count > 300);
    for (uint32_t i = 1; i < count; ++i)
        CHECK(prStringCompare(prIntlCurrencyCode(i - 1), prIntlCurrencyCode(i)) < 0);
}
