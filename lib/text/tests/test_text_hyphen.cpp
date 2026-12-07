// Hyphenation: finding breaks by each kind of rules, and the built-in rules of each locale. The build compiles the
// rules (tools/gen/hyphen_rules.py), whose own tests check how it reads each format.

#include "pr/array.h"
#include "pr/string.h"
#include "pr/text_hyphen.h"
#include "pr/utf8.h"

#include "text/tests/text_hyphen_fixtures.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace pr;

namespace {

// Returns `word` with a hyphen-minus at each break.
String hyphenate(const PrTextHyphenator* hyphenator, const char* word, uint32_t before = 0, uint32_t after = 0) {
    PrStringView view(word);
    Array<uint32_t> codePoints;
    for (size_t at = 0; at < view.size;) {
        uint32_t codePoint = 0;
        at += prUtf8Decode(view, at, &codePoint);
        codePoints.push(codePoint);
    }
    uint32_t count = codePoints.count();
    Array<uint32_t> breaks(count);
    uint32_t found = prTextHyphenatorFind(hyphenator, codePoints.data(), count, before, after, breaks.data());
    CHECK(found < (count > 0 ? count : 1));
    String out;
    uint32_t next = 0;
    for (uint32_t i = 0; i < count; ++i) {
        char bytes[kPrUtf8MaxBytes];
        out.append(PrStringView(bytes, prUtf8Encode(codePoints[i], bytes)));
        if (next < found && breaks[next] == i + 1) {
            out.append("-");
            ++next;
        }
    }
    CHECK(next == found);
    return out;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("TeX's patterns break where the largest number between letters is odd") {
    const PrTextHyphenator* h = kTextHyphenFixtureTexOdd;
    CHECK(hyphenate(h, "abcde") == "a-bc-de");
    // A later pattern's even number at the same place outweighs an odd one.
    const PrTextHyphenator* even = kTextHyphenFixtureTexEven;
    CHECK(hyphenate(even, "abab") == "abab");
}

TEST_CASE("A dot anchors a pattern to an end of the word") {
    const PrTextHyphenator* h = kTextHyphenFixtureTexDots;
    CHECK(hyphenate(h, "aaazz") == "a-aaz-z");
    CHECK(hyphenate(h, "baz") == "ba-z");
}

TEST_CASE("Patterns read the word in lowercase") {
    const PrTextHyphenator* h = kTextHyphenFixtureTexA1b;
    CHECK(hyphenate(h, "ABAB") == "A-BA-B");
    CHECK(hyphenate(h, "ÄB") == "ÄB");
}

TEST_CASE("Minimums keep letters at each end of the word") {
    const PrTextHyphenator* h = kTextHyphenFixtureTexMinimums;
    CHECK(prTextHyphenatorBefore(h) == 2);
    CHECK(prTextHyphenatorAfter(h) == 2);
    CHECK(hyphenate(h, "abcdef") == "ab-c-d-ef");
    CHECK(hyphenate(h, "abcdef", 3, 1) == "abc-d-ef");
    CHECK(hyphenate(h, "abcd", 3, 3) == "abcd");
    CHECK(hyphenate(h, "") == "");
    CHECK(hyphenate(h, "a") == "a");
}

TEST_CASE("An exception breaks its word where it says alone") {
    const PrTextHyphenator* h = kTextHyphenFixtureTexExceptions;
    CHECK(hyphenate(h, "abc") == "ab-c");
    CHECK(hyphenate(h, "abcb") == "a-b-c-b");
    CHECK(hyphenate(h, "table") == "ta-ble");
    CHECK(hyphenate(h, "Table") == "Ta-ble");
    // A word listed without a hyphen does not break.
    const PrTextHyphenator* whole = kTextHyphenFixtureTexWhole;
    CHECK(hyphenate(whole, "abab") == "abab");
}

TEST_CASE("A libhyphen dictionary reads its charset and options") {
    const PrTextHyphenator* h = kTextHyphenFixtureDictionaryCharset;
    CHECK(prTextHyphenatorBefore(h) == 1);
    CHECK(prTextHyphenatorAfter(h) == 1);
    CHECK(hyphenate(h, "äbäb") == "ä-bä-b");
    // Without options, a dictionary leaves two letters at each end.
    const PrTextHyphenator* plain = kTextHyphenFixtureDictionaryPlain;
    CHECK(hyphenate(plain, "ababab") == "aba-bab");
}

TEST_CASE("A libhyphen dictionary breaks the parts of a compound word apart") {
    // The compound level breaks at the hyphen-minus, and no word breaks next to one.
    const PrTextHyphenator* h = kTextHyphenFixtureDictionaryCompound;
    CHECK(hyphenate(h, "abab-abab") == "a-ba-b-a-ba-b");
    // The compound level splits `abcabab` after `c`, and the word level breaks each part, leaving two letters on each
    // side of the compound's own break: `abc` breaks after its first letter, where the word starts, and `abab` does
    // not.
    const PrTextHyphenator* levels = kTextHyphenFixtureDictionaryLevels;
    CHECK(hyphenate(levels, "abcabab") == "a-bc-aba-b");
}

TEST_CASE("Compiled rules say whether a word that starts with a capital letter hyphenates") {
    const PrTextHyphenator* lower = kTextHyphenFixtureTexB;
    const PrTextHyphenator* capital = kTextHyphenFixtureTexCapitalized;
    CHECK(!prTextHyphenatorCapitalized(lower));
    CHECK(prTextHyphenatorCapitalized(capital));
}

TEST_CASE("Every built-in language has its tag") {
    uint32_t count = prTextHyphenBuiltInCount();
    CHECK(prTextHyphenBuiltInTag(count).size == 0);
    for (uint32_t i = 0; i < count; ++i) {
        PrStringView tag = prTextHyphenBuiltInTag(i);
        CAPTURE(String(tag));
        const PrTextHyphenator* h = prTextHyphenatorFromTag(tag);
        REQUIRE(h != nullptr);
        CHECK(prTextHyphenatorBefore(h) > 0);
        CHECK(prTextHyphenatorAfter(h) > 0);
    }
    CHECK(prTextHyphenatorFromTag(PR_SV("EN-US")) == prTextHyphenatorFromTag(PR_SV("en-us")));
    CHECK(prTextHyphenatorFromTag(PR_SV("en")) == nullptr);
}

TEST_CASE("A locale finds the built-in rules of its language, by its region, then its script") {
    const PrTextHyphenator* en = prTextHyphenatorFromLocale(prLocaleFromTag(PR_SV("en-US")));
    REQUIRE(en != nullptr);
    CHECK(hyphenate(en, "hyphenation") == "hy-phen-ation");
    CHECK(hyphenate(en, "table") == "ta-ble");
    CHECK(!prTextHyphenatorCapitalized(en));
    CHECK(prTextHyphenatorFromLocale(prLocaleFromTag(PR_SV("en-GB"))) != en);
    if (prTextHyphenatorFromTag(PR_SV("de-1996")) != nullptr) {
        const PrTextHyphenator* de = prTextHyphenatorFromLocale(prLocaleFromTag(PR_SV("de-CH")));
        REQUIRE(de != nullptr);
        CHECK(prTextHyphenatorCapitalized(de));
        CHECK(hyphenate(de, "Silbentrennung") == "Sil-ben-tren-nung");
    }
    if (prTextHyphenatorFromTag(PR_SV("sh-latn")) != nullptr) {
        const PrTextHyphenator* latin = prTextHyphenatorFromLocale(prLocaleFromTag(PR_SV("sr-Latn")));
        const PrTextHyphenator* cyrillic = prTextHyphenatorFromLocale(prLocaleFromTag(PR_SV("sr")));
        REQUIRE(latin != nullptr);
        REQUIRE(cyrillic != nullptr);
        CHECK(latin != cyrillic);
    }
    if (prTextHyphenatorFromTag(PR_SV("nb")) != nullptr) {
        CHECK(prTextHyphenatorFromLocale(prLocaleFromTag(PR_SV("nb"))) != nullptr);
        CHECK(prTextHyphenatorFromLocale(prLocaleFromTag(PR_SV("no"))) != nullptr);
    }
    if (prTextHyphenatorFromTag(PR_SV("mul-ethi")) != nullptr)
        CHECK(prTextHyphenatorFromLocale(prLocaleFromTag(PR_SV("am"))) != nullptr);
    // Pinyin's rules are for Chinese in the Latin script alone.
    CHECK(prTextHyphenatorFromLocale(prLocaleFromTag(PR_SV("zh"))) == nullptr);
    if (prTextHyphenatorFromTag(PR_SV("zh-latn-pinyin")) != nullptr)
        CHECK(prTextHyphenatorFromLocale(prLocaleFromTag(PR_SV("zh-Latn"))) != nullptr);
}
