#include "pr/string.h"
#include "pr/unicode_normalization.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

String normalize(PrStringView text, PrUnicodeNormalForm form) {
    return String::adopt(prUnicodeNormalize(text, form));
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("ill-formed UTF-8 normalizes to U+FFFD and is in no form") {
    CHECK(normalize("a\xff", PrUnicodeNormalForm_Nfc) == "a\xef\xbf\xbd");
    CHECK(!prUnicodeIsNormalized("a\xff", PrUnicodeNormalForm_Nfc));
    CHECK(prUnicodeIsNormalized("", PrUnicodeNormalForm_Nfd));
}

TEST_CASE("a lone surrogate in WTF-8 stays itself, and a split pair is joined") {
    CHECK(normalize("e\xCC\x81\xED\xA0\x80", PrUnicodeNormalForm_Nfc) == "\xC3\xA9\xED\xA0\x80");
    CHECK(normalize("\xED\xA0\xBD\xED\xB8\x80", PrUnicodeNormalForm_Nfd) == "\xF0\x9F\x98\x80");
    CHECK(prUnicodeIsNormalized("a\xED\xA0\x80", PrUnicodeNormalForm_Nfc));
    CHECK(!prUnicodeIsNormalized("\xED\xA0\xBD\xED\xB8\x80", PrUnicodeNormalForm_Nfc));
}

TEST_CASE("a code point decomposes in full, and two compose to their primary composite") {
    uint32_t parts[kPrUnicodeDecompositionMax] = {};
    REQUIRE(prUnicodeDecompose(0x1d8, parts) == 3);
    CHECK(parts[0] == 'u');
    CHECK(parts[1] == 0x308);
    CHECK(parts[2] == 0x301);
    CHECK(prUnicodeDecompose('u', parts) == 1);
    CHECK(parts[0] == 'u');
    CHECK(prUnicodeDecompose(0xac01, parts) == 3);
    uint32_t composite = 0;
    CHECK(prUnicodeCompose('u', 0x308, &composite));
    CHECK(composite == 0xfc);
    CHECK(prUnicodeCompose(0xfc, 0x301, &composite));
    CHECK(composite == 0x1d8);
    CHECK(prUnicodeCompose(0xac00, 0x11a8, &composite));
    CHECK(composite == 0xac01);
    CHECK(!prUnicodeCompose('u', 'u', &composite));
    // A composition exclusion.
    CHECK(!prUnicodeCompose(0x915, 0x93c, &composite));
}
