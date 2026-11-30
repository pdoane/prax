#include "pr/intl_display_names.h"
#include "pr/text_buffer.h"

#include "intl/tests/intl_test.h"

#include "tools/harness/test.h"

namespace pr_impl {
namespace {

// Returns the name of `code` in `locale`, and "?" after it where the locale lacks a name that it needs.
String named(const char* locale, PrIntlDisplayType type, PrStringView code,
        PrIntlDisplayStyle style = PrIntlDisplayStyle_Long,
        PrIntlLanguageDisplay display = PrIntlLanguageDisplay_Dialect) {
    PrIntlDisplayNamesOptions options = {.type = type, .style = style, .languageDisplay = display};
    PrIntlDisplayNames* names = prIntlDisplayNamesCreate(prIntlLocaleFromId(locale), &options);
    PrTextBuffer out = {};
    bool found = prIntlDisplayNamesAppend(names, code, &out);
    String text(prTextBufferView(&out));
    if (!found)
        text.append("?");
    prTextBufferReset(&out);
    prIntlDisplayNamesDestroy(names);
    return text;
}

} // namespace
} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a language is named by its dialect, or by its own name and the names of its subtags") {
    constexpr PrIntlDisplayType kLanguage = PrIntlDisplayType_Language;
    CHECK(named("en", kLanguage, "en") == "English");
    CHECK(named("en", kLanguage, "en-GB") == "British English");
    CHECK(named("en", kLanguage, "zh-Hans") == "Simplified Chinese");
    CHECK(named("en", kLanguage, "es-419") == "Latin American Spanish");
    CHECK(named("en", kLanguage, "nl-BE") == "Flemish");
    // A language with a script and a region is named by a dialect of both, or else by the language and both.
    CHECK(named("en", kLanguage, "zh-Hant-TW") == "Chinese (Traditional, Taiwan)");
    CHECK(named("en", kLanguage, "sr-Latn-RS") == "Serbian (Latin, Serbia)");
    CHECK(named("en", kLanguage, "en-US-posix") == "American English (Computer)");
    CHECK(named("en", kLanguage, "de-CH-1996") == "Swiss High German (German orthography of 1996)");
    CHECK(named("en", kLanguage, "ca-ES-valencia") == "Catalan (Spain, Valencian)");
    CHECK(named("en", kLanguage, "en-AQ") == "English (Antarctica)");
    // A name that the locale lacks is its code.
    CHECK(named("en", kLanguage, "zzz") == "zzz?");
    CHECK(named("en", kLanguage, "ab-Abcd") == "Abkhazian (Abcd)?");
    CHECK(named("en", kLanguage, "en-GB", PrIntlDisplayStyle_Short) == "UK English");
    CHECK(named("en", kLanguage, "en-GB", PrIntlDisplayStyle_Long, PrIntlLanguageDisplay_Standard) ==
        "English (United Kingdom)");
    CHECK(named("en", kLanguage, "es-419", PrIntlDisplayStyle_Long, PrIntlLanguageDisplay_Standard) ==
        "Spanish (Latin America)");
}

TEST_CASE("a locale names regions, scripts, currencies, calendars and the fields of dates") {
    CHECK(named("en", PrIntlDisplayType_Region, "GB") == "United Kingdom");
    CHECK(named("en", PrIntlDisplayType_Region, "GB", PrIntlDisplayStyle_Short) == "UK");
    CHECK(named("en", PrIntlDisplayType_Region, "419") == "Latin America");
    CHECK(named("en", PrIntlDisplayType_Region, "HK", PrIntlDisplayStyle_Narrow) == "Hong Kong");
    CHECK(named("en", PrIntlDisplayType_Script, "Hans") == "Simplified");
    CHECK(named("en", PrIntlDisplayType_Script, "Zzzz") == "Unknown Script");
    CHECK(named("en", PrIntlDisplayType_Script, "Abcd") == "Abcd?");
    CHECK(named("en", PrIntlDisplayType_Currency, "JPY") == "Japanese Yen");
    CHECK(named("en", PrIntlDisplayType_Currency, "ABC") == "ABC?");
    CHECK(named("en", PrIntlDisplayType_Calendar, "islamic-civil") == "Hijri Calendar (tabular, civil epoch)");
    CHECK(named("en", PrIntlDisplayType_Calendar, "iso8601") == "Gregorian Calendar (ISO 8601 Weeks)");
    CHECK(named("en", PrIntlDisplayType_DateTimeField, "weekOfYear") == "week");
    CHECK(named("en", PrIntlDisplayType_DateTimeField, "year", PrIntlDisplayStyle_Short) == "yr.");
    CHECK(named("en", PrIntlDisplayType_DateTimeField, "dayPeriod") == "AM/PM");
}

TEST_CASE("names are the locale's own" * intlNeeds("fr", "ja", "de")) {
    CHECK(named("fr", PrIntlDisplayType_Language, "en-GB") == "anglais britannique");
    CHECK(named("fr", PrIntlDisplayType_Language, "zh-Hant") == "chinois traditionnel");
    CHECK(named("ja", PrIntlDisplayType_Currency, "USD") == "米ドル");
    CHECK(named("de", PrIntlDisplayType_DateTimeField, "era") == "Epoche");
}
