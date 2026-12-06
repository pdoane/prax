#include "pr/intl.h"
#include "pr/locale_id.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

#include "intl/tests/intl_test.h"

#include "tools/harness/test.h"

extern "C" bool prTestIntlC(void);

namespace pr_impl {

namespace {

// Returns the tag of the available locale that `id` falls back to, or `-` if none.
String best(const char* id) {
    PrIntlLocale locale = prIntlLocaleFromId(id);
    return locale == kPrIntlLocaleMissing ? String("-") : String(prIntlLocaleTag(locale));
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the C API compiles as C") {
    CHECK(prTestIntlC());
}

TEST_CASE("every available locale is named by a canonical language identifier, in order") {
    // A build of every language has CLDR's locales, and one of some languages theirs.
    CHECK(prIntlLocaleCount() > (intlKeeps("ja") ? 1000u : 100u));
    PrStringView previous = {};
    for (uint32_t i = 0; i < prIntlLocaleCount(); ++i) {
        PrStringView tag = prIntlLocaleTag(PrIntlLocale(i));
        CAPTURE(String(tag));
        PrTextBuffer canonical = {};
        CHECK(prLocaleIdCanonicalize(tag, &canonical));
        CHECK(prTextBufferView(&canonical) == tag);
        prTextBufferReset(&canonical);
        CHECK(prLocaleIdParts(tag).base == tag);
        CHECK(prStringCompare(previous, tag) < 0);
        previous = tag;
    }
}

TEST_CASE("a requested locale falls back to the longest available prefix of its language identifier" *
        intlNeeds("ca", "de", "sr", "zh")) {
    CHECK(best("en-US") == "en-US");
    CHECK(best("de-CH-u-co-phonebk") == "de-CH");
    CHECK(best("de-1996") == "de");
    CHECK(best("en-ZZ") == "en");
    CHECK(best("ca-ES-valencia") == "ca-ES-valencia");
    CHECK(best("zh-TW") == "zh-TW");
    CHECK(best("zh-Hant-TW") == "zh-Hant-TW");
    CHECK(best("sr-Latn-RS") == "sr-Latn-RS");
    CHECK(best("en-a-bar-x-private") == "en");
    CHECK(best("zxx") == "-");
    CHECK(best("abcdefgh") == "-");
}

TEST_CASE("the default locale is the first of the user's languages that is available, or en-US" * intlNeeds("de", "fr")) {
    CHECK(prIntlLocaleTag(prIntlDefaultLocale("zxx,fr-CA,de")) == "fr-CA");
    CHECK(prIntlLocaleTag(prIntlDefaultLocale("de-CH-u-co-phonebk")) == "de-CH");
    CHECK(prIntlLocaleTag(prIntlDefaultLocale("zxx")) == "en-US");
    CHECK(prIntlLocaleTag(prIntlDefaultLocale("")) == "en-US");
}

TEST_CASE("lookup takes the first requested locale that is available, or the default" * intlNeeds("de", "fr", "ja")) {
    PrIntlLocale defaultLocale = prIntlDefaultLocale("ja-JP");
    PrStringView requested[] = {"zxx", "fr-CA-u-nu-latn", "de"};
    PrIntlLocaleMatch match = prIntlLocaleLookup(requested, 3, defaultLocale);
    CHECK(prIntlLocaleTag(match.locale) == "fr-CA");
    CHECK(match.requested == 1);

    PrStringView none[] = {"zxx"};
    match = prIntlLocaleLookup(none, 1, defaultLocale);
    CHECK(match.locale == defaultLocale);
    CHECK(match.requested == kPrIntlRequestedNone);
}

TEST_CASE("supported locales are the requested locales that are available, in order" * intlNeeds("pt")) {
    PrStringView requested[] = {"en-US", "zxx", "ja-JP-u-ca-japanese", "abcdefgh", "pt"};
    uint32_t out[5] = {};
    CHECK(prIntlLocaleSupported(requested, 5, nullptr, 0) == 3);
    CHECK(prIntlLocaleSupported(requested, 5, out, 2) == 3);
    CHECK(out[0] == 0);
    CHECK(out[1] == 2);
    CHECK(prIntlLocaleSupported(requested, 5, out, 5) == 3);
    CHECK(out[2] == 4);
}

TEST_CASE("a build keeps the data of its languages, and leaves out the rest") {
    // Every build here keeps English and Spanish: the languages build keeps them alone (./dev.sh build languages), and
    // every other build every language's.
    CHECK(intlKeeps("en", "es"));
    PrIntlLocale english = prIntlLocaleFromId("en-US");
    CHECK(prIntlLocaleTag(english) == "en-US");
    if (intlKeeps("ja"))
        return;
    // A language that the build leaves out has no available locale, and falls back to the default.
    CHECK(prIntlLocaleFromId("ja-JP") == kPrIntlLocaleMissing);
    CHECK(!intlKeeps("de", "fr", "zh"));
    const PrStringView requested[] = {"ja", "en"};
    CHECK(prIntlLocaleTag(prIntlLocaleLookup(requested, 2, english).locale) == "en");
}

TEST_CASE("a formatted value's parts cover its text, and clearing it keeps its room for the next value") {
    PrIntlFormatted formatted = {};
    prIntlFormattedAppend(&formatted, PrIntlPartKind_Integer, "12");
    prIntlFormattedAppend(&formatted, PrIntlPartKind_Literal, " ");
    prIntlFormattedAppend(&formatted, PrIntlPartKind_Literal, "a");
    REQUIRE(formatted.partCount == 2);
    CHECK(prIntlFormattedPart(&formatted, 1) == " a");
    const PrIntlPart* parts = formatted.parts;
    prIntlFormattedClear(&formatted);
    CHECK(formatted.partCount == 0);
    CHECK(prTextBufferView(&formatted.text).size == 0);
    prIntlFormattedAppend(&formatted, PrIntlPartKind_Integer, "3");
    CHECK(formatted.parts == parts);
    CHECK(prTextBufferView(&formatted.text) == "3");
    prIntlFormattedReset(&formatted);
}
