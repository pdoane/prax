#include "pr/intl_collator.h"
#include "pr/string_ops.h"

#include "intl/src/intl_collator.h"
#include "intl/tests/intl_test.h"

#include "tools/harness/test.h"

namespace pr_impl {
namespace {

// Returns the words of `text`, separated by spaces and by the relations "<" and "=" between them, with the relation of
// each to the one before it in the collation of `locale`: " < ", " = " or " > ".
String order(const char* locale, const PrIntlCollatorOptions& options, const char* text) {
    PrIntlCollator* collator = prIntlCollatorCreate(prIntlLocaleFromId(locale), &options);
    String out;
    PrStringView last = {};
    for (PrStringView rest = text; !rest.isEmpty();) {
        PrStringView word = {};
        prStringCutByte(rest, ' ', &word, &rest);
        if (word == "<" || word == "=")
            continue;
        if (!last.isNull()) {
            int result = prIntlCollatorCompare(collator, last, word);
            out.append(result < 0 ? " < " : result == 0 ? " = " : " > ");
        }
        out.append(word);
        last = word;
    }
    prIntlCollatorDestroy(collator);
    return out;
}

String order(const char* locale, const char* text) {
    return order(locale, prIntlCollatorOptionsDefault(), text);
}

} // namespace
} // namespace pr_impl

using namespace pr_impl;

// Each order is the one that the locale's rules in CLDR give.
TEST_CASE("a locale's tailoring orders its letters" * intlNeeds("da", "de", "sv", "es", "cs", "pl", "tr", "hu", "ru")) {
    CHECK(order("da", "ab < y < ü < z < Æ < æ < ä < Ø < ø < ö < Å < Aa < å < aa") ==
        "ab < y < ü < z < Æ < æ < ä < Ø < ø < ö < Å < Aa < å < aa");
    CHECK(order("de", "a < ä < ae < af < b < o < ö < oe < of < ss < ß < st") ==
        "a < ä < ae < af < b < o < ö < oe < of < ss < ß < st");
    CHECK(order("sv", "v < w < y < ü < z < å < ä < æ < ö < ø") == "v < w < y < ü < z < å < ä < æ < ö < ø");
    CHECK(order("es", "cg < ch < ci < lk < ll < lm < n < ñ < o") == "cg < ch < ci < lk < ll < lm < n < ñ < o");
    CHECK(order("cs", "c < č < d < h < ch < i < r < ř < s < š") == "c < č < d < h < ch < i < r < ř < s < š");
    CHECK(order("pl", "a < ą < b < l < ł < m < s < ś < t < z < ź < ż") == "a < ą < b < l < ł < m < s < ś < t < z < ź < ż");
    CHECK(order("tr", "c < ç < d < g < ğ < h < ı < I < i < İ < o < ö < p < s < ş < t < u < ü < v") ==
        "c < ç < d < g < ğ < h < ı < I < i < İ < o < ö < p < s < ş < t < u < ü < v");
    CHECK(order("hu", "ct < cz < cs < dz < dzz < dzs < gz < gy < ggy < tz < ty < tty") ==
        "ct < cz < cs < dz < dzz < dzs < gz < gy < ggy < tz < ty < tty");
    CHECK(order("ru", "а < б < е < ё < ж < a") == "а < б < е < ё < ж < a");
}

TEST_CASE("a locale's other collations order as their types say" * intlNeeds("de", "es", "zh")) {
    PrIntlCollatorOptions options = prIntlCollatorOptionsDefault();
    options.collation = PrCollation_Phonebk;
    CHECK(order("de", options, "a < ae < ä < af < b < o < oe < ö < of < ue < ü < uf") ==
        "a < ae < ä < af < b < o < oe < ö < of < ue < ü < uf");
    options.collation = PrCollation_Trad;
    CHECK(order("es", options, "cg < ci < ch < lk < lm < ll < n < ñ < o") == "cg < ci < ch < lk < lm < ll < n < ñ < o");
    options.collation = PrCollation_Stroke;
    CHECK(order("zh", options, "一 < 了 < 二 < 三 < 中 < 文 < 字 < 安 < 吧 < 波 < 阿 < 爱") ==
        "一 < 了 < 二 < 三 < 中 < 文 < 字 < 安 < 吧 < 波 < 阿 < 爱");
    options.collation = PrCollation_Zhuyin;
    CHECK(order("zh", options, "吧 < 波 < 了 < 中 < 字 < 三 < 阿 < 爱 < 安 < 二 < 一 < 文") ==
        "吧 < 波 < 了 < 中 < 字 < 三 < 阿 < 爱 < 安 < 二 < 一 < 文");
    // A type that the locale lacks is its standard collation.
    options.collation = PrCollation_Phonebk;
    CHECK(order("es", options, "cg < ch < ci") == "cg < ch < ci");
}

TEST_CASE("a tailoring orders scripts, prefixes and accents as its rules say" * intlNeeds("fr", "th", "ja", "zh", "ko", "ar")) {
    // Canadian French weighs accents from the end of the string.
    CHECK(order("fr-CA", "cote < côte < coté < côté") == "cote < côte < coté < côté");
    CHECK(order("fr", "cote < coté < côte < côté") == "cote < coté < côte < côté");
    // U+FFFE separates parts that are weighed in turn, each from its end.
    CHECK(order("fr-CA", "cote\uFFFEcôté < coté\uFFFEcote") == "cote\uFFFEcôté < coté\uFFFEcote");
    CHECK(order("fr-CA", "a\uFFFEcôte < a\uFFFEcoté < á\uFFFEcote") == "a\uFFFEcôte < a\uFFFEcoté < á\uFFFEcote");
    // Thai ignores punctuation, and puts its script before Latin.
    CHECK(order("th", "1 < ก < ก-ข = กข < กา < เก < แก < ข < ค < a") == "1 < ก < ก-ข = กข < กา < เก < แก < ข < ค < a");
    // The prolonged sound mark weighs as the vowel of the kana before it.
    CHECK(order("ja", "ぁ < あ < か < が < かー < かあ < 亜 < 一") == "ぁ < あ < か < が < かー < かあ < 亜 < 一");
    CHECK(order("zh", "阿 < 爱 < 安 < 吧 < 波 < 二 < 了 < 三 < 文 < 一 < 中 < 字") == "阿 < 爱 < 安 < 吧 < 波 < 二 < 了 < 三 < 文 < 一 < 中 < 字");
    CHECK(order("zh-Hant", "一 < 了 < 二 < 三 < 中 < 文 < 字 < 安 < 吧 < 波 < 阿 < 爱") == "一 < 了 < 二 < 三 < 中 < 文 < 字 < 安 < 吧 < 波 < 阿 < 爱");
    CHECK(order("ko", "1 < 가 < 伽 < 각 < 刻 < 나 < 다 < a") == "1 < 가 < 伽 < 각 < 刻 < 나 < 다 < a");
    CHECK(order("ar", "ء < أ < ا < ب < ة < ت < ث < ى < ي") == "ء < أ < ا < ب < ة < ت < ث < ى < ي");
}

TEST_CASE("a collator's options weigh the levels, case, digits and punctuation that they say") {
    PrIntlCollatorOptions options = prIntlCollatorOptionsDefault();
    options.strength = PrIntlCollationStrength_Primary;
    CHECK(order("en", options, "a = A = á < b") == "a = A = á < b");
    options.strength = PrIntlCollationStrength_Secondary;
    CHECK(order("en", options, "a = A < á < b") == "a = A < á < b");
    options.strength = PrIntlCollationStrength_Primary;
    options.caseLevel = true;
    CHECK(order("en", options, "a = á < A < b") == "a = á < A < b");
    options = prIntlCollatorOptionsDefault();
    options.caseFirst = PrCaseFirst_Upper;
    CHECK(order("en", options, "A < a < B < b") == "A < a < B < b");
    options = prIntlCollatorOptionsDefault();
    options.numeric = PrCollationNumeric_On;
    CHECK(order("en", options, "a1 < a2 = a02 < a10 < b") == "a1 < a2 = a02 < a10 < b");
    options = prIntlCollatorOptionsDefault();
    options.alternate = PrIntlCollationAlternate_Shifted;
    CHECK(order("en", options, "a < a-b = ab < a_c < b") == "a < a-b = ab < a_c < b");
}

TEST_CASE("a search collation matches the letters that a locale's searches equate" * intlNeeds("da")) {
    PrIntlCollatorOptions options = prIntlCollatorOptionsDefault();
    options.collation = PrCollation_Search;
    options.strength = PrIntlCollationStrength_Primary;
    CHECK(order("en", options, "a = á = ä < æ = ae") == "a = á = ä < æ = ae");
    CHECK(order("da", options, "a = á < ae < ä = æ < å = aa") == "a = á < ae < ä = æ < å = aa");
}

// Strings that share a prefix up to a character whose weights depend on the characters before it.
TEST_CASE("a comparison after a shared prefix weighs as the whole strings do" *
        intlNeeds("hu", "es", "ca", "fr", "ja", "da", "cs")) {
    CHECK(order("hu", "kádza < kádzz < kádzsa") == "kádza < kádzz < kádzsa");
    PrIntlCollatorOptions options = prIntlCollatorOptionsDefault();
    options.collation = PrCollation_Trad;
    CHECK(order("es", options, "cg < cima < chico") == "cg < cima < chico");
    CHECK(order("ca", "colla < col·la < colza") == "colla < col·la < colza");
    CHECK(order("fr-CA", "cote < côte < coté < côté") == "cote < côte < coté < côté");
    CHECK(order("ja", "かー < かあ < かい") == "かー < かあ < かい");
    CHECK(order("da", "bab < baz < baa") == "bab < baz < baa");
    CHECK(order("cs", "cizí < chata < cheb") == "cizí < chata < cheb");
    options = prIntlCollatorOptionsDefault();
    options.numeric = PrCollationNumeric_On;
    CHECK(order("en", options, "a1x < a19 < a100") == "a1x < a19 < a100");
    options = prIntlCollatorOptionsDefault();
    options.alternate = PrIntlCollationAlternate_Shifted;
    CHECK(order("en", options, "ab- < ab-c = abc") == "ab- < ab-c = abc");
}

TEST_CASE("a comparison by the table or the cache of characters is one by their elements" *
        intlNeeds("cs", "de", "es", "fr", "ja", "ko", "ru", "zh")) {
    // Each pair of random words compares as their elements do, in scripts whose characters decompose, follow a prefix
    // or take several elements; with contractions of common letters, combining marks of their own, accents weighed from
    // the end, a case level and uppercase first; with digits read as numbers; and with punctuation shifted. Some pairs
    // share their start, and the characters that share a slot of the cache meet.
    struct Kind {
        const char* locale;
        const char* letters;
        PrIntlCollatorOptions options;
    };
    PrIntlCollatorOptions base = prIntlCollatorOptionsDefault();
    PrIntlCollatorOptions numeric = base;
    numeric.numeric = PrCollationNumeric_On;
    PrIntlCollatorOptions shifted = base;
    shifted.alternate = PrIntlCollationAlternate_Shifted;
    PrIntlCollatorOptions caseLevel = base;
    caseLevel.caseLevel = true;
    PrIntlCollatorOptions upper = base;
    upper.caseFirst = PrCaseFirst_Upper;
    PrIntlCollatorOptions traditional = base;
    traditional.collation = prCollationFromType("trad");
    PrIntlCollatorOptions quaternary = shifted;
    quaternary.strength = PrIntlCollationStrength_Quaternary;
    const Kind kinds[] = {
        {"zh", "中文字一二三阿爱波安了吧人大小日月", base},
        {"ko", "가나다라각난닫랄맘밥삿앙ᄀᄁ", base},
        {"ja", "あいうえおかがきくけこアイウカガーゃゅょっゝゞ", base},
        {"ru", "абвгдеёжзийклмнопрстуфхАБЁ", base},
        {"en", "abcde 0123456789", numeric},
        {"ja", "かがーあア0123456789", numeric},
        {"en", "abcdefghij-.,' ", shifted},
        {"en", "abcdefghij-.,' AB", quaternary},
        {"und", "a\u0301e\u0308\u00e9!\U00016E96\u2083", base},
        {"cs", "abchrsczčřšžCHáí", base},
        {"es", "abcdhllnñoCHLL", traditional},
        {"fr-CA", "aeéèêcôoCÉ", base},
        {"en", "abcdeABCDEéÉ", caseLevel},
        {"en", "abcdeABCDEéÉ", upper},
        {"de", "aeouAEOU\u0301\u0300\u0308\u0323\u0302äöü", base},
        {"vi", "aeoăâêôơưu\u0300\u0301\u0303\u0309\u0323", base},
        {"ru", "иеаИЕ\u0306\u0308\u0301\u0323йё", base},
    };
    uint64_t state = 0x3c6ef372fe94f82bull;
    auto next = [&] {
        state += 0x9e3779b97f4a7c15ull;
        uint64_t z = state;
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        return z ^ (z >> 31);
    };
    for (const Kind& kind : kinds) {
        PrIntlCollator* collator = prIntlCollatorCreate(prIntlLocaleFromId(kind.locale), &kind.options);
        // The letters, each a code point.
        Array<String> letters;
        PrStringView text = kind.letters;
        for (size_t at = 0; at < text.size;) {
            uint32_t codePoint = 0;
            size_t length = prUtf8Decode(text, at, &codePoint);
            letters.push(String(prStringSlice(text, at, length)));
            at += length;
        }
        for (uint32_t i = 0; i < 4000; ++i) {
            String a;
            String b;
            uint32_t shared = uint32_t(next() % 3);
            for (uint32_t k = 0; k < shared; ++k) {
                const String& letter = letters[uint32_t(next() % letters.count())];
                a.append(letter);
                b.append(letter);
            }
            for (uint32_t k = uint32_t(next() % 6); k > 0; --k)
                a.append(letters[uint32_t(next() % letters.count())]);
            for (uint32_t k = uint32_t(next() % 6); k > 0; --k)
                b.append(letters[uint32_t(next() % letters.count())]);
            int x = prIntlCollatorCompare(collator, a, b);
            int y = intlCollatorCompareElements(intlCollatorOf(collator), a, b);
            INFO(kind.locale, " [", a, "] [", b, "]");
            REQUIRE((x > 0) - (x < 0) == (y > 0) - (y < 0));
        }
        prIntlCollatorDestroy(collator);
    }
}
