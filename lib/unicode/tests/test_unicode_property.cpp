#include "pr/unicode.h"
#include "pr/unicode_property.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// The ranges of the set that `name` and `value` name, or none if they name no set.
RawArray<PrUnicodeRange> rangesOf(PrStringView name, PrStringView value = {}) {
    RawArray<PrUnicodeRange> out;
    PrUnicodePropertySet set = 0;
    if (!prUnicodePropertyFind(name, value, &set))
        return out;
    out.resize(prUnicodePropertyRanges(set, nullptr, 0));
    prUnicodePropertyRanges(set, out.data, out.count);
    return out;
}

bool holds(const RawArray<PrUnicodeRange>& ranges, uint32_t codePoint) {
    for (uint32_t i = 0; i < ranges.count; ++i) {
        if (codePoint >= ranges.data[i].first && codePoint <= ranges.data[i].last)
            return true;
    }
    return false;
}

// Whether the set that `name` and `value` name holds the code point.
bool propertyHolds(PrStringView name, PrStringView value, uint32_t codePoint) {
    RawArray<PrUnicodeRange> ranges = rangesOf(name, value);
    bool held = holds(ranges, codePoint);
    ranges.reset();
    return held;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a binary property and its alias name the same code points, which the table defines for ASCII and Any") {
    RawArray<PrUnicodeRange> ascii = rangesOf("ASCII");
    REQUIRE(ascii.count == 1);
    CHECK((ascii.data[0].first == 0 && ascii.data[0].last == 0x7f));
    RawArray<PrUnicodeRange> any = rangesOf("Any");
    REQUIRE(any.count == 1);
    CHECK(any.data[0].last == 0x10ffff);
    RawArray<PrUnicodeRange> alpha = rangesOf("Alpha");
    RawArray<PrUnicodeRange> alphabetic = rangesOf("Alphabetic");
    CHECK(alpha.count == alphabetic.count);
    CHECK((holds(alpha, 'q') && holds(alpha, 0x4e00) && !holds(alpha, '7')));
    CHECK(propertyHolds("Bidi_M", {}, '('));
    CHECK(propertyHolds("CWKCF", {}, 'A'));
    CHECK(propertyHolds("Emoji_Presentation", {}, 0x1f600));
    ascii.reset();
    any.reset();
    alpha.reset();
    alphabetic.reset();
}

TEST_CASE("names match exactly, and a binary property takes no value") {
    PrUnicodePropertySet set = 0;
    CHECK(!prUnicodePropertyFind("alphabetic", {}, &set));
    CHECK(!prUnicodePropertyFind("Alphabetic", "Yes", &set));
    CHECK(!prUnicodePropertyFind("Script", {}, &set));
    CHECK(!prUnicodePropertyFind("Block", "Basic_Latin", &set));
    CHECK(!prUnicodePropertyFind("General_Category", "Alphabetic", &set));
    CHECK(prUnicodePropertyFind("gc", "Lu", &set));
    CHECK(prUnicodePropertyFind("Lowercase_Letter", {}, &set));
}

TEST_CASE("General_Category's groups unite their values, and Assigned is every category but Cn") {
    RawArray<PrUnicodeRange> letters = rangesOf("L");
    RawArray<PrUnicodeRange> cased = rangesOf("General_Category", "Cased_Letter");
    RawArray<PrUnicodeRange> assigned = rangesOf("Assigned");
    RawArray<PrUnicodeRange> unassigned = rangesOf("Cn");
    constexpr uint32_t kLetters[] = {'a', 'Z', 0x1c5, 0x2b0, 0x5d0};
    for (uint32_t cp : kLetters)
        CHECK(holds(letters, cp));
    CHECK((holds(cased, 0x1c5) && !holds(cased, 0x2b0)));
    for (uint32_t cp = 0; cp <= 0x10ffff; cp += 97) {
        bool category = prUnicodeGeneralCategory(cp) == PrUnicodeGeneralCategory_Unassigned;
        CHECK(holds(unassigned, cp) == category);
        CHECK(holds(assigned, cp) != category);
    }
    letters.reset();
    cased.reset();
    assigned.reset();
    unassigned.reset();
}

TEST_CASE("Script_Extensions holds a code point in each script that uses it, and Script in its own alone") {
    RawArray<PrUnicodeRange> latin = rangesOf("Script", "Latin");
    RawArray<PrUnicodeRange> latinExtensions = rangesOf("scx", "Latn");
    RawArray<PrUnicodeRange> unknown = rangesOf("sc", "Zzzz");
    CHECK((holds(latin, 'a') && !holds(latin, 0xb7)));
    CHECK((holds(latinExtensions, 'a') && holds(latinExtensions, 0xb7)));
    CHECK((holds(unknown, 0x378) && !holds(unknown, 'a')));
    CHECK((propertyHolds("Script_Extensions", "Inherited", 0xfe00) && !propertyHolds("scx", "Zinh", 0x300)));
    latin.reset();
    latinExtensions.reset();
    unknown.reset();
}

TEST_CASE("a script found by its long name is the set that Script names, and its short name finds none") {
    PrUnicodePropertySet longName = 0;
    PrUnicodePropertySet script = 0;
    CHECK(prUnicodeScriptFind("Greek", &longName));
    CHECK(prUnicodePropertyFind("Script", "Grek", &script));
    CHECK(longName == script);
    CHECK_FALSE(prUnicodeScriptFind("Grek", &longName));
    CHECK_FALSE(prUnicodeScriptFind("greek", &longName));
    // A script whose short name is its long name is found by it.
    CHECK(prUnicodeScriptFind("Thai", &longName));
    CHECK(prUnicodePropertyFind("Script", "Thai", &script));
    CHECK(longName == script);
    // A value that Scripts.txt does not list, as the Unknown of unassigned code points, names no script.
    CHECK_FALSE(prUnicodeScriptFind("Unknown", &longName));
    CHECK_FALSE(prUnicodeScriptFind("Katakana_Or_Hiragana", &longName));
}
