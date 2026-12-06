#include "pr/intl_relative_time_format.h"
#include "pr/text_buffer.h"

#include "intl/tests/intl_test.h"

#include "tools/harness/test.h"

namespace pr_impl {
namespace {

// Returns `value` of `unit` formatted in `locale`, and its parts' kinds and units after it.
String relative(const char* locale, PrIntlRelativeStyle style, PrIntlRelativeNumeric numeric, double value,
        PrIntlTimeUnit unit) {
    PrIntlRelativeTimeFormatOptions options = {.style = style, .numeric = numeric};
    PrIntlRelativeTimeFormat* times = prIntlRelativeTimeFormatCreate(prIntlLocaleFromId(locale), &options);
    PrIntlFormatted out = {};
    prIntlRelativeTimeFormatAppend(times, value, unit, &out);
    String text(prTextBufferView(&out.text));
    text.append("|");
    for (uint32_t i = 0; i < out.partCount; ++i) {
        text.append(i > 0 ? "," : "");
        text.append(prIntlPartKindName(out.parts[i].kind));
        if (out.parts[i].unit != PrIntlTimeUnit_None)
            text.append(format(":{}", prIntlTimeUnitName(out.parts[i].unit)));
    }
    prIntlFormattedReset(&out);
    prIntlRelativeTimeFormatDestroy(times);
    return text;
}

} // namespace
} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a relative time is the locale's pattern of its unit and its plural category, with the number's parts" *
        intlNeeds("ar", "fr", "ja", "pl")) {
    constexpr PrIntlRelativeStyle kLong = PrIntlRelativeStyle_Long;
    constexpr PrIntlRelativeNumeric kAlways = PrIntlRelativeNumeric_Always;
    CHECK(relative("en", kLong, kAlways, 3, PrIntlTimeUnit_Day) == "in 3 days|literal,integer:day,literal");
    CHECK(relative("en", PrIntlRelativeStyle_Short, kAlways, -2, PrIntlTimeUnit_Month) ==
        "2 mo. ago|integer:month,literal");
    CHECK(relative("en", PrIntlRelativeStyle_Narrow, kAlways, 5, PrIntlTimeUnit_Hour) ==
        "in 5h|literal,integer:hour,literal");
    CHECK(relative("en", kLong, kAlways, 1.5, PrIntlTimeUnit_Week) ==
        "in 1.5 weeks|literal,integer:week,decimal:week,fraction:week,literal");
    CHECK(relative("en", kLong, kAlways, -1000, PrIntlTimeUnit_Minute) ==
        "1,000 minutes ago|integer:minute,group:minute,integer:minute,literal");
    // -0 is a time before now.
    CHECK(relative("en", kLong, kAlways, -0.0, PrIntlTimeUnit_Day) == "0 days ago|integer:day,literal");
    CHECK(relative("ar", kLong, kAlways, 3, PrIntlTimeUnit_Hour) == "خلال 3 ساعات|literal,integer:hour,literal");
    CHECK(relative("ja", kLong, kAlways, 2, PrIntlTimeUnit_Quarter) == "2 四半期後|integer:quarter,literal");
    CHECK(relative("fr", PrIntlRelativeStyle_Short, kAlways, -1, PrIntlTimeUnit_Year) ==
        "il y a 1 a|literal,integer:year,literal");
    CHECK(relative("pl", kLong, kAlways, 5, PrIntlTimeUnit_Month) == "za 5 miesięcy|literal,integer:month,literal");
}

TEST_CASE("a relative time near now is the locale's phrase, where numeric is auto" * intlNeeds("de")) {
    constexpr PrIntlRelativeStyle kLong = PrIntlRelativeStyle_Long;
    constexpr PrIntlRelativeNumeric kAuto = PrIntlRelativeNumeric_Auto;
    CHECK(relative("en", kLong, kAuto, 1, PrIntlTimeUnit_Day) == "tomorrow|literal");
    CHECK(relative("en", kLong, kAuto, -1, PrIntlTimeUnit_Day) == "yesterday|literal");
    CHECK(relative("en", kLong, kAuto, 0, PrIntlTimeUnit_Year) == "this year|literal");
    CHECK(relative("en", kLong, kAuto, -0.0, PrIntlTimeUnit_Second) == "now|literal");
    CHECK(relative("de", kLong, kAuto, -2, PrIntlTimeUnit_Day) == "vorgestern|literal");
    // English has no phrase for two days, and writes the number.
    CHECK(relative("en", kLong, kAuto, 2, PrIntlTimeUnit_Day) == "in 2 days|literal,integer:day,literal");
}
