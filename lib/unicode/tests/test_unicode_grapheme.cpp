#include "pr/locale.h"
#include "pr/unicode.h"
#include "pr/unicode_grapheme.h"
#include "pr/utf8.h"

#include "tools/harness/test.h"

TEST_CASE("a printable ASCII character begins a cluster in the state of all zeros") {
    // A terminal relies on this to begin a run of ASCII clusters without reading their properties.
    for (uint32_t codePoint = 0x20; codePoint < 0x7f; ++codePoint) {
        PrUnicodeGraphemeState state = prUnicodeGraphemeStateBegin(codePoint);
        INFO(codePoint);
        CHECK(state.regional == 0);
        CHECK(state.before == PrUnicodeGraphemeBreak_Other);
        CHECK(!state.pictographic);
        CHECK(!state.pictographicZwj);
        CHECK(!state.linked);
    }
}

TEST_CASE("a cluster starts at a byte as it does when every cluster is found in turn") {
    // Flags, a joined emoji, conjuncts, with and without a consonant before them or an extending linker, a carriage
    // return with its line feed, jamo and ill-formed bytes.
    const char* const texts[] = {
        "a\xcc\x81" "b\r\nc", "\U0001F1EB\U0001F1F7\U0001F1E9\U0001F1EA\U0001F1EF", "\U0001F469\u200D\U0001F52Cx",
        "\u0915\u094D\u0937\u093F\u0915", "a\u094D\u0308\u0915\u0915", "\u1B05\u1B44\u1B33",
        "\u1100\u1161\u11A8\uAC00", "a\x80\xe0\xa4z", "\u0915\u1CF5\u0915",
    };
    for (const char* bytes : texts) {
        PrStringView text(bytes);
        CAPTURE(bytes);
        size_t next = 0;
        PrUnicodeGraphemeCursor cursor{};
        for (size_t at = 0; at < text.size;) {
            bool starts = at == next;
            if (starts)
                next = prUnicodeGraphemeNext(text, at);
            CAPTURE(at);
            CHECK(prUnicodeGraphemeStartsAt(text, at, &cursor) == starts);
            uint32_t codePoint = 0;
            at += prWtf8Decode(text, at, &codePoint);
        }
        CHECK(prUnicodeGraphemeStartsAt(text, text.size, &cursor));
        // A caller may pass over code points, as it does those that joined a cluster of glyphs.
        for (uint32_t passed = 0; passed < 3; ++passed) {
            PrUnicodeGraphemeCursor other{};
            uint32_t k = 0;
            next = 0;
            for (size_t at = 0; at < text.size; ++k) {
                bool starts = at == next;
                if (starts)
                    next = prUnicodeGraphemeNext(text, at);
                CAPTURE(at);
                if (k % 3 != passed)
                    CHECK(prUnicodeGraphemeStartsAt(text, at, &other) == starts);
                uint32_t codePoint = 0;
                at += prWtf8Decode(text, at, &codePoint);
            }
        }
    }
}

TEST_CASE("joining types read from the database") {
    CHECK(prUnicodeJoiningType(0x0628) == PrUnicodeJoiningType_Dual);           // ARABIC LETTER BEH
    CHECK(prUnicodeJoiningType(0x0627) == PrUnicodeJoiningType_Right);          // ARABIC LETTER ALEF
    CHECK(prUnicodeJoiningType(0x0640) == PrUnicodeJoiningType_JoinCausing);    // ARABIC TATWEEL
    CHECK(prUnicodeJoiningType(0x064E) == PrUnicodeJoiningType_Transparent);    // ARABIC FATHA
    CHECK(prUnicodeJoiningType('a') == PrUnicodeJoiningType_NonJoining);
}

TEST_CASE("vertical orientations read from the database") {
    CHECK(prUnicodeVerticalOrientation('A') == PrUnicodeVerticalOrientation_Rotated);
    CHECK(prUnicodeVerticalOrientation(0x65E5) == PrUnicodeVerticalOrientation_Upright);              // CJK 日
    CHECK(prUnicodeVerticalOrientation(0x3001) == PrUnicodeVerticalOrientation_TransformedUpright);   // CJK 、
    CHECK(prUnicodeVerticalOrientation(0x3008) == PrUnicodeVerticalOrientation_TransformedRotated);   // CJK 〈
    CHECK(prUnicodeVerticalOrientation(0x10FFFF) == PrUnicodeVerticalOrientation_Rotated);
}

TEST_CASE("character properties read from the database") {
    CHECK(prUnicodeScript('a') == PrScript_Latn);
    CHECK(prUnicodeScript(0x0627) == PrScript_Arab);
    CHECK(prUnicodeScript(' ') == PrScript_Zyyy);
    CHECK(prUnicodeScript(0x0301) == PrScript_Zinh);
    CHECK((prUnicodeFlags(0x1F600) & PrUnicodeFlag_EmojiPresentation) != 0);
    CHECK((prUnicodeFlags(0x2764) & PrUnicodeFlag_EmojiPresentation) == 0);
    CHECK((prUnicodeFlags(0x2764) & PrUnicodeFlag_Emoji) != 0);
    CHECK((prUnicodeFlags('q') & PrUnicodeFlag_Lowercase) != 0);
    CHECK((prUnicodeFlags('Q') & PrUnicodeFlag_Lowercase) == 0);
    CHECK((prUnicodeFlags(0x200e) & PrUnicodeFlag_DefaultIgnorable) != 0);
    CHECK((prUnicodeFlags(0x00ad) & PrUnicodeFlag_DefaultIgnorable) != 0);
    CHECK((prUnicodeFlags(' ') & PrUnicodeFlag_DefaultIgnorable) == 0);
    const uint32_t selectors[] = {0x180Bu, 0x180Fu, 0xFE00u, 0xFE0Fu, 0xE0100u, 0xE01EFu};
    for (uint32_t selector : selectors)
        CHECK((prUnicodeFlags(selector) & PrUnicodeFlag_VariationSelector) != 0);
    const uint32_t others[] = {0x180Eu, 0xFE10u, 0xE00FFu, 0xE01F0u, uint32_t('A')};
    for (uint32_t other : others)
        CHECK((prUnicodeFlags(other) & PrUnicodeFlag_VariationSelector) == 0);
    // Wide (CJK, an emoji presentation) and Fullwidth (a fullwidth A) are wide; Halfwidth, Ambiguous and Neutral are
    // not.
    const uint32_t wides[] = {0x4E2Du, 0x1F600u, 0xFF21u};
    for (uint32_t wide : wides)
        CHECK((prUnicodeFlags(wide) & PrUnicodeFlag_EastAsianWide) != 0);
    const uint32_t narrows[] = {0xFF61u, 0x00A1u, uint32_t('A'), 0x2764u};
    for (uint32_t narrow : narrows)
        CHECK((prUnicodeFlags(narrow) & PrUnicodeFlag_EastAsianWide) == 0);
    // An arrow is used with no script, a Latin letter with its own, and the danda with each script that writes it.
    PrScript scripts[kPrUnicodeMaxScriptExtensions];
    CHECK(prUnicodeScriptExtensions(0x2190, scripts) == 1);
    CHECK(scripts[0] == PrScript_Zyyy);
    CHECK(prUnicodeScriptExtensions('a', scripts) == 1);
    CHECK(scripts[0] == PrScript_Latn);
    uint32_t danda = prUnicodeScriptExtensions(0x0964, scripts);
    CHECK(danda > 10);
    bool bengali = false;
    bool devanagari = false;
    for (uint32_t i = 0; i < danda; ++i) {
        bengali = bengali || scripts[i] == PrScript_Beng;
        devanagari = devanagari || scripts[i] == PrScript_Deva;
    }
    CHECK(bengali);
    CHECK(devanagari);
    uint32_t upper[3];
    CHECK(prUnicodeUppercase('q', upper) == 1);
    CHECK(upper[0] == 'Q');
    CHECK(prUnicodeUppercase(0x00DF, upper) == 2);     // sharp s to SS
    CHECK((upper[0] == 'S' && upper[1] == 'S'));
    CHECK(prUnicodeUppercase('7', upper) == 1);
    CHECK(upper[0] == '7');
}

TEST_CASE("general categories read from the database") {
    CHECK(prUnicodeGeneralCategory('A') == PrUnicodeGeneralCategory_UppercaseLetter);
    CHECK(prUnicodeGeneralCategory('a') == PrUnicodeGeneralCategory_LowercaseLetter);
    CHECK(prUnicodeGeneralCategory(0x01C5) == PrUnicodeGeneralCategory_TitlecaseLetter);      // Dž
    CHECK(prUnicodeGeneralCategory(0x65E5) == PrUnicodeGeneralCategory_OtherLetter);          // CJK 日
    CHECK(prUnicodeGeneralCategory(0x0301) == PrUnicodeGeneralCategory_NonspacingMark);
    CHECK(prUnicodeGeneralCategory('7') == PrUnicodeGeneralCategory_DecimalNumber);
    CHECK(prUnicodeGeneralCategory('_') == PrUnicodeGeneralCategory_ConnectorPunctuation);
    CHECK(prUnicodeGeneralCategory('-') == PrUnicodeGeneralCategory_DashPunctuation);
    CHECK(prUnicodeGeneralCategory('(') == PrUnicodeGeneralCategory_OpenPunctuation);
    CHECK(prUnicodeGeneralCategory(0x00AB) == PrUnicodeGeneralCategory_InitialPunctuation);   // «
    CHECK(prUnicodeGeneralCategory('!') == PrUnicodeGeneralCategory_OtherPunctuation);
    CHECK(prUnicodeGeneralCategory('+') == PrUnicodeGeneralCategory_MathSymbol);
    CHECK(prUnicodeGeneralCategory('$') == PrUnicodeGeneralCategory_CurrencySymbol);
    CHECK(prUnicodeGeneralCategory('^') == PrUnicodeGeneralCategory_ModifierSymbol);
    CHECK(prUnicodeGeneralCategory(0x1F600) == PrUnicodeGeneralCategory_OtherSymbol);
    CHECK(prUnicodeGeneralCategory(' ') == PrUnicodeGeneralCategory_SpaceSeparator);
    CHECK(prUnicodeGeneralCategory(0x00A0) == PrUnicodeGeneralCategory_SpaceSeparator);
    CHECK(prUnicodeGeneralCategory(0x2028) == PrUnicodeGeneralCategory_LineSeparator);
    CHECK(prUnicodeGeneralCategory('\n') == PrUnicodeGeneralCategory_Control);
    CHECK(prUnicodeGeneralCategory(0x200D) == PrUnicodeGeneralCategory_Format);
    CHECK(prUnicodeGeneralCategory(0xD800) == PrUnicodeGeneralCategory_Surrogate);
    CHECK(prUnicodeGeneralCategory(0xE000) == PrUnicodeGeneralCategory_PrivateUse);
    CHECK(prUnicodeGeneralCategory(0x0378) == PrUnicodeGeneralCategory_Unassigned);
    CHECK(prUnicodeGeneralCategory(0x110000) == PrUnicodeGeneralCategory_Unassigned);
}

TEST_CASE("case folding is the full folding, without the Turkic mappings") {
    uint32_t folded[3];
    CHECK(prUnicodeFold('A', folded) == 1);
    CHECK(folded[0] == 'a');
    CHECK(prUnicodeFold('a', folded) == 1);
    CHECK(folded[0] == 'a');
    CHECK(prUnicodeFold('7', folded) == 1);
    CHECK(folded[0] == '7');
    CHECK(prUnicodeFold(0x00DF, folded) == 2);     // sharp s
    CHECK((folded[0] == 's' && folded[1] == 's'));
    CHECK(prUnicodeFold(0x1E9E, folded) == 2);     // capital sharp s
    CHECK((folded[0] == 's' && folded[1] == 's'));
    CHECK(prUnicodeFold(0x0130, folded) == 2);     // capital I with dot above
    CHECK((folded[0] == 'i' && folded[1] == 0x0307));
    CHECK(prUnicodeFold('I', folded) == 1);
    CHECK(folded[0] == 'i');
    CHECK(prUnicodeFold(0x03C2, folded) == 1);     // final sigma
    CHECK(folded[0] == 0x03C3);
    CHECK(prUnicodeFold(0x03A3, folded) == 1);     // capital sigma
    CHECK(folded[0] == 0x03C3);
    CHECK(prUnicodeFold(0x0390, folded) == 3);     // iota with dialytika and tonos
    CHECK((folded[0] == 0x03B9 && folded[1] == 0x0308 && folded[2] == 0x0301));
    CHECK(prUnicodeFold(0x10400, folded) == 1);    // Deseret capital long i
    CHECK(folded[0] == 0x10428);
}

TEST_CASE("lowercase is the unconditional full mapping, which keeps the sharp s") {
    uint32_t lower[3];
    CHECK(prUnicodeLowercase('A', lower) == 1);
    CHECK(lower[0] == 'a');
    CHECK(prUnicodeLowercase('7', lower) == 1);
    CHECK(lower[0] == '7');
    CHECK(prUnicodeLowercase(0x00DF, lower) == 1);     // sharp s
    CHECK(lower[0] == 0x00DF);
    CHECK(prUnicodeLowercase(0x1E9E, lower) == 1);     // capital sharp s
    CHECK(lower[0] == 0x00DF);
    CHECK(prUnicodeLowercase(0x0130, lower) == 2);     // capital I with dot above
    CHECK((lower[0] == 'i' && lower[1] == 0x0307));
    CHECK(prUnicodeLowercase(0x03A3, lower) == 1);     // capital sigma
    CHECK(lower[0] == 0x03C3);
}
