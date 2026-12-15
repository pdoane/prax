// The units of a text's bytes: clusters, words and paragraphs.

#include "pr/text_unit.h"

#include "tools/harness/test.h"

TEST_CASE("the units follow a text's clusters, words and paragraphs") {
    PrStringView text = "one two\nthree";
    CHECK(prTextWordAfter(text, 0) == 3);
    CHECK(prTextWordAfter(text, 3) == 7);
    CHECK(prTextWordBefore(text, 7) == 4);
    CHECK(prTextParagraphStart(text, 10) == 8);
    CHECK(prTextParagraphEnd(text, 2) == 7);
    uint32_t low = 0;
    uint32_t high = 0;
    prTextUnitAround(text, 5, PrTextUnit_Word, &low, &high);
    CHECK(low == 4);
    CHECK(high == 7);
    prTextUnitAround(text, 9, PrTextUnit_Paragraph, &low, &high);
    CHECK(low == 8);
    CHECK(high == 13);
    PrStringView accent = "e\xcc\x81x";
    CHECK(prTextClusterAfter(accent, 0) == 3);
    CHECK(prTextClusterBefore(accent, 3) == 0);
}

TEST_CASE("words are UAX #29's, with runs of Han and of Hiragana whole") {
    uint32_t low = 0;
    uint32_t high = 0;
    PrStringView english = "don't stop, 3.14 now";
    prTextUnitAround(english, 1, PrTextUnit_Word, &low, &high);
    CHECK(low == 0);
    CHECK(high == 5);
    prTextUnitAround(english, 13, PrTextUnit_Word, &low, &high);
    CHECK(low == 12);
    CHECK(high == 16);
    CHECK(prTextWordAfter(english, 0) == 5);
    CHECK(prTextWordBefore(english, 12) == 6);
    // Katakana, then Han, then Hiragana: each script's run is its own word.
    PrStringView japanese = "\xe3\x82\xab\xe3\x82\xbf\xe6\xbc\xa2\xe5\xad\x97\xe3\x81\xb2\xe3\x82\x89";
    prTextUnitAround(japanese, 0, PrTextUnit_Word, &low, &high);
    CHECK(low == 0);
    CHECK(high == 6);
    prTextUnitAround(japanese, 6, PrTextUnit_Word, &low, &high);
    CHECK(low == 6);
    CHECK(high == 12);
    CHECK(prTextWordAfter(japanese, 12) == 18);
    CHECK(prTextWordBefore(japanese, 18) == 12);
}
