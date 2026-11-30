#include "pr/intl_date_format.h"
#include "pr/text_buffer.h"
#include "pr/time_zones.h"

#include "intl/tests/intl_test.h"

#include "tools/harness/test.h"

namespace pr_impl {
namespace {

// 2026-11-24 15:07:09.123 UTC, a Tuesday.
constexpr double kMoment = 1795532829123.0;

PrIntlDateTimeFormatOptions utc() {
    PrIntlDateTimeFormatOptions options = {};
    options.timeZone = PrTimeZone_UTC;
    return options;
}

// Returns the moment formatted in `locale` as `options` say.
String formatted(const char* locale, const PrIntlDateTimeFormatOptions& options, double time = kMoment) {
    PrIntlDateTimeFormat* format = prIntlDateTimeFormatCreate(prIntlLocaleFromId(locale), &options);
    PrIntlFormatted out = {};
    prIntlDateTimeFormatAppend(format, time, &out);
    String text(prTextBufferView(&out.text));
    prIntlFormattedReset(&out);
    prIntlDateTimeFormatDestroy(format);
    return text;
}

// Returns a range formatted in `locale`, with each part's kind and source after its text.
String range(const char* locale, const PrIntlDateTimeFormatOptions& options, double start, double end, bool parts) {
    PrIntlDateTimeFormat* dates = prIntlDateTimeFormatCreate(prIntlLocaleFromId(locale), &options);
    PrIntlFormatted out = {};
    prIntlDateTimeFormatAppendRange(dates, start, end, &out);
    String text;
    if (parts) {
        for (uint32_t i = 0; i < out.partCount; ++i)
            text.append(format("[{}|{}|{}]", prIntlFormattedPart(&out, i), prIntlPartKindName(out.parts[i].kind),
                prIntlPartSourceName(out.parts[i].source)));
    } else {
        text = String(prTextBufferView(&out.text));
    }
    prIntlFormattedReset(&out);
    prIntlDateTimeFormatDestroy(dates);
    return text;
}

} // namespace
} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a format without fields writes the date, and a style writes the locale's pattern of its length" *
        intlNeeds("ar", "de", "ja")) {
    CHECK(formatted("en-US", utc()) == "11/24/2026");
    PrIntlDateTimeFormatOptions full = utc();
    full.dateStyle = PrIntlDateStyle_Full;
    CHECK(formatted("en-US", full) == "Tuesday, November 24, 2026");
    CHECK(formatted("ja-JP", full) == "2026年11月24日火曜日");
    PrIntlDateTimeFormatOptions time = utc();
    time.timeStyle = PrIntlDateStyle_Short;
    CHECK(formatted("en-US", time) == "3:07 PM");
    PrIntlDateTimeFormatOptions both = utc();
    both.dateStyle = PrIntlDateStyle_Long;
    both.timeStyle = PrIntlDateStyle_Short;
    CHECK(formatted("en-US", both) == "November 24, 2026 at 3:07 PM");
    both.dateStyle = PrIntlDateStyle_Medium;
    both.timeStyle = PrIntlDateStyle_Medium;
    CHECK(formatted("de-DE", both) == "24.11.2026, 15:07:09");
    PrIntlDateTimeFormatOptions short_ = utc();
    short_.dateStyle = PrIntlDateStyle_Short;
    CHECK(formatted("ar-EG", short_) == "٢٤‏/١١‏/٢٠٢٦");
}

TEST_CASE("fields are matched to the locale's skeletons, and a date and a time are joined") {
    PrIntlDateTimeFormatOptions monthDay = utc();
    monthDay.month = PrIntlDateMonth_Long;
    monthDay.day = PrIntlDateNumeric_Numeric;
    CHECK(formatted("en-US", monthDay) == "November 24");
    PrIntlDateTimeFormatOptions joined = monthDay;
    joined.year = PrIntlDateNumeric_Numeric;
    joined.hour = PrIntlDateNumeric_Numeric;
    joined.minute = PrIntlDateNumeric_TwoDigit;
    CHECK(formatted("en-US", joined) == "November 24, 2026 at 3:07 PM");
    PrIntlDateTimeFormatOptions cycle = utc();
    cycle.hour = PrIntlDateNumeric_Numeric;
    cycle.minute = PrIntlDateNumeric_TwoDigit;
    cycle.hourCycle = PrHourCycle_H23;
    CHECK(formatted("en-US", cycle) == "15:07");
    PrIntlDateTimeFormatOptions period = utc();
    period.hour = PrIntlDateNumeric_Numeric;
    period.dayPeriod = PrIntlDateText_Long;
    CHECK(formatted("en-US", period) == "3 in the afternoon");
    PrIntlDateTimeFormatOptions fraction = utc();
    fraction.minute = PrIntlDateNumeric_Numeric;
    fraction.second = PrIntlDateNumeric_Numeric;
    fraction.fractionalSecondDigits = 2;
    CHECK(formatted("en-US", fraction) == "07:09.12");
}

TEST_CASE("a time zone's offset is written in the locale's GMT format") {
    PrIntlDateTimeFormatOptions york = utc();
    york.timeZone = PrTimeZone_America_New_York;
    york.hour = PrIntlDateNumeric_Numeric;
    york.minute = PrIntlDateNumeric_TwoDigit;
    york.timeZoneName = PrIntlDateZoneName_ShortOffset;
    CHECK(formatted("en-US", york) == "10:07 AM GMT-5");
    PrIntlDateTimeFormatOptions kolkata = utc();
    kolkata.timeZone = PrTimeZone_Asia_Kolkata;
    kolkata.hour = PrIntlDateNumeric_Numeric;
    kolkata.timeZoneName = PrIntlDateZoneName_LongOffset;
    CHECK(formatted("en-US", kolkata) == "8 PM GMT+05:30");
}

TEST_CASE("a locale's region chooses its calendar, and each calendar has its own names and eras" * intlNeeds("fa", "ja", "th")) {
    CHECK(formatted("th-TH", utc()) == "24/11/2569");
    PrIntlDateTimeFormatOptions persian = utc();
    persian.dateStyle = PrIntlDateStyle_Medium;
    CHECK(formatted("fa-IR", persian) == "۳ آذر ۱۴۰۵");
    PrIntlDateTimeFormatOptions japanese = utc();
    japanese.calendar = PrCalendar_Japanese;
    japanese.era = PrIntlDateText_Long;
    japanese.year = PrIntlDateNumeric_Numeric;
    CHECK(formatted("ja-JP", japanese) == "令和8年");
}

TEST_CASE("a range shares what both ends write alike, and splits the rest at the locale's interval pattern") {
    PrIntlDateTimeFormatOptions days = utc();
    days.year = PrIntlDateNumeric_Numeric;
    days.month = PrIntlDateMonth_Short;
    days.day = PrIntlDateNumeric_Numeric;
    CHECK(range("en-US", days, kMoment, kMoment + 2 * 86400000.0, false) == "Nov 24 – 26, 2026");
    CHECK(range("en-US", days, kMoment, kMoment + 2 * 86400000.0, true) ==
        "[Nov|month|shared][ |literal|shared][24|day|startRange][ – |literal|shared][26|day|endRange]"
        "[, |literal|shared][2026|year|shared]");
    PrIntlDateTimeFormatOptions hours = utc();
    hours.hour = PrIntlDateNumeric_Numeric;
    hours.minute = PrIntlDateNumeric_TwoDigit;
    CHECK(range("en-US", hours, kMoment, kMoment + 3600000.0, false) == "3:07 – 4:07 PM");
    PrIntlDateTimeFormatOptions styled = utc();
    styled.dateStyle = PrIntlDateStyle_Medium;
    styled.timeStyle = PrIntlDateStyle_Short;
    CHECK(range("en-US", styled, kMoment, kMoment + 3600000.0, false) == "Nov 24, 2026, 3:07 – 4:07 PM");
    CHECK(range("en-US", styled, kMoment, kMoment + 40 * 86400000.0, false) == "Nov 24, 2026, 3:07 PM – Jan 3, 2027, 3:07 PM");
    // Ends that the pattern writes alike are one moment.
    CHECK(range("en-US", days, kMoment, kMoment + 3600000.0, false) == "Nov 24, 2026");
}

TEST_CASE("a field alone is written alone, and each zone name style resolves as asked") {
    PrIntlDateTimeFormatOptions period = utc();
    period.dayPeriod = PrIntlDateText_Long;
    CHECK(formatted("en-US", period) == "in the afternoon");
    PrIntlDateTimeFormatOptions era = utc();
    era.era = PrIntlDateText_Long;
    CHECK(formatted("en-US", era) == "Anno Domini");
    for (uint8_t style = PrIntlDateZoneName_Short; style <= PrIntlDateZoneName_LongGeneric; ++style) {
        PrIntlDateTimeFormatOptions zone = utc();
        zone.year = PrIntlDateNumeric_Numeric;
        zone.timeZoneName = PrIntlDateZoneName(style);
        PrIntlDateTimeFormat* format = prIntlDateTimeFormatCreate(prIntlLocaleFromId("en"), &zone);
        INFO(prIntlDateTimeFormatPattern(format));
        CHECK(prIntlDateTimeFormatOptions(format)->timeZoneName == style);
        prIntlDateTimeFormatDestroy(format);
    }
}

TEST_CASE("a zone is named by its metazone's name in the locale, its standard name, its location, or its offset" *
        intlNeeds("fr", "ja")) {
    // 2026-07-01 12:00 UTC, in daylight time where a zone keeps it.
    constexpr double kSummer = 1782907200000.0;
    auto named = [](const char* locale, PrTimeZone zone, PrIntlDateZoneName style, double time) {
        PrIntlDateTimeFormatOptions options = {};
        options.timeZone = zone;
        options.hour = PrIntlDateNumeric_Numeric;
        options.timeZoneName = style;
        PrIntlDateTimeFormat* format = prIntlDateTimeFormatCreate(prIntlLocaleFromId(locale), &options);
        PrIntlFormatted out = {};
        prIntlDateTimeFormatAppend(format, time, &out);
        String text;
        for (uint32_t i = 0; i < out.partCount; ++i) {
            if (out.parts[i].kind == PrIntlPartKind_TimeZoneName)
                text = String(prIntlFormattedPart(&out, i));
        }
        prIntlFormattedReset(&out);
        prIntlDateTimeFormatDestroy(format);
        return text;
    };
    PrTimeZone pacific = PrTimeZone_America_Los_Angeles;
    CHECK(named("en-US", pacific, PrIntlDateZoneName_Short, kMoment) == "PST");
    CHECK(named("en-US", pacific, PrIntlDateZoneName_Long, kSummer) == "Pacific Daylight Time");
    CHECK(named("en-US", pacific, PrIntlDateZoneName_ShortGeneric, kSummer) == "PT");
    CHECK(named("en-US", pacific, PrIntlDateZoneName_LongGeneric, kMoment) == "Pacific Time");
    // British English has no short names of America's metazones, and writes the offset.
    CHECK(named("en-GB", pacific, PrIntlDateZoneName_Short, kMoment) == "GMT-8");
    CHECK(named("en-US", PrTimeZone_UTC, PrIntlDateZoneName_Long, kMoment) == "Coordinated Universal Time");
    // Ireland's summer is its standard time by name, and daylight time by its clock.
    CHECK(named("en-US", PrTimeZone_Europe_Dublin, PrIntlDateZoneName_Long, kSummer) == "Irish Standard Time");
    // A zone without daylight time near is named its standard time in general.
    CHECK(named("en-US", PrTimeZone_Asia_Kolkata, PrIntlDateZoneName_LongGeneric, kMoment) == "India Standard Time");
    CHECK(named("en-US", PrTimeZone_America_Phoenix, PrIntlDateZoneName_LongGeneric, kSummer) == "Mountain Standard Time");
    // A zone whose offset is not the golden zone's names its region beside its metazone, and one of no metazone its
    // city.
    CHECK(named("en-US", PrTimeZone_America_Vancouver, PrIntlDateZoneName_LongGeneric, kMoment) ==
        "Pacific Time (Canada)");
    CHECK(named("en-US", PrTimeZone_Antarctica_Troll, PrIntlDateZoneName_LongGeneric, kMoment) == "Troll Station Time");
    CHECK(named("fr-FR", PrTimeZone_America_New_York, PrIntlDateZoneName_Long, kMoment) ==
        "heure normale de l’Est nord-américain");
    CHECK(named("ja-JP", PrTimeZone_Asia_Tokyo, PrIntlDateZoneName_Long, kMoment) == "日本標準時");
}
