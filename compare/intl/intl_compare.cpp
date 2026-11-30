// intl_compare: what lib/intl's services cost, beside ICU's C API on the same inputs, with no engine of JavaScript
// between them. ./dev.sh compare intl runs it.
//
// A case runs one service on inputs that a fixed seed makes, so that every run and both libraries see the same values:
// comparisons and sorts of generated words, in several scripts and with the options that change how they weigh, formats
// of numbers in each notation and style, of moments, ranges of them and their parts, of lists and relative times,
// plural rules, a paragraph's graphemes, words and sentences, and a paragraph in Turkish uppercase. A row is one
// library's cost of one operation: {"engine", "name", "time", "counts"}, written as a JSON array. Before the sorts are
// measured, each library's order of the words is checked against the other's, and a difference is reported, which fails
// the run.
//
// ICU is the platform's: Apple's libicucore, with the headers of the release that it is
// (compare/cmake/dependencies.cmake). Its strings are UTF-16 where its API takes no UTF-8, and those are made before
// the measurement.
//
// Usage: intl_compare [--repeat CASE [--engine NAME]] [CASE]...
//
// Measures the cases whose names start with one of the CASE arguments, or every case. --repeat runs one case on the
// named engine, prax by default, over and over for kHarnessRepeatSeconds, so that a profiler can sample it.

#include "pr/assert.h"
#include "pr/intl.h"
#include "pr/intl_collator.h"
#include "pr/intl_currency.h"
#include "pr/intl_date_format.h"
#include "pr/intl_list_format.h"
#include "pr/intl_number.h"
#include "pr/intl_plural.h"
#include "pr/intl_relative_time_format.h"
#include "pr/intl_segmenter.h"
#include "pr/intl_unit.h"
#include "pr/locale.h"
#include "pr/text_buffer.h"
#include "pr/time_zones.h"
#include "pr/unicode.h"
#include "pr/utf8.h"

#include "tools/harness/harness.h"

#define U_DISABLE_RENAMING 1
#define U_SHOW_CPLUSPLUS_API 0
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <unicode/ubrk.h>
#include <unicode/ucasemap.h>
#include <unicode/ucol.h>
#include <unicode/udat.h>
#include <unicode/udateintervalformat.h>
#include <unicode/ufieldpositer.h>
#include <unicode/ulistformatter.h>
#include <unicode/unum.h>
#include <unicode/unumberformatter.h>
#include <unicode/upluralrules.h>
#include <unicode/ureldatefmt.h>
#include <unicode/utext.h>
#include <vector>

using namespace harness;
using namespace pr;

namespace {

// The results of every operation are summed here, so that no operation is optimized away.
volatile uint64_t gSink;

bool gFailed = false;

// SplitMix64, for inputs that are the same on every platform.
struct SplitMix {
    uint64_t state;

    uint64_t next() {
        uint64_t z = (state += 0x9e3779b97f4a7c15ull);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        return z ^ (z >> 31);
    }
};

// Returns `count` words of 3 to 10 letters drawn from `letters`, each a code point, as UTF-8.
std::vector<std::string> words(uint32_t count, const std::vector<uint32_t>& letters) {
    SplitMix random{12345};
    std::vector<std::string> out;
    for (uint32_t i = 0; i < count; ++i) {
        std::string word;
        uint32_t length = 3 + uint32_t(random.next() % 8);
        for (uint32_t j = 0; j < length; ++j) {
            char bytes[kPrUtf8MaxBytes];
            word.append(bytes, prUtf8Encode(letters[random.next() % letters.size()], bytes));
        }
        out.push_back(word);
    }
    return out;
}

// Returns the code points of the UTF-8 `text`.
std::vector<uint32_t> codePoints(const char* text) {
    std::vector<uint32_t> out;
    PrStringView view(text);
    for (size_t at = 0; at < view.size;) {
        uint32_t codePoint = 0;
        at += prUtf8Decode(view, at, &codePoint);
        out.push_back(codePoint);
    }
    return out;
}

// Returns `text` as UTF-16.
std::vector<UChar> utf16(const std::string& text) {
    std::vector<UChar> out;
    PrStringView view(text.data(), text.size());
    for (size_t at = 0; at < view.size;) {
        uint32_t codePoint = 0;
        at += prUtf8Decode(view, at, &codePoint);
        if (codePoint >= 0x10000) {
            out.push_back(UChar(0xd800 + ((codePoint - 0x10000) >> 10)));
            out.push_back(UChar(0xdc00 + ((codePoint - 0x10000) & 0x3ff)));
        } else {
            out.push_back(UChar(codePoint));
        }
    }
    return out;
}

// A case: its name, the number of operations that one run performs, and each library's run.
struct Case {
    std::string name;
    uint32_t count;
    std::function<void()> prax;
    std::function<void()> icu;
};

// The libraries' collators of a locale, as Intl.Collator's default options make them.
struct Collators {
    PrIntlCollator* prax;
    UCollator* icu;
};

// The options of a collator that the cases vary: whether it ignores punctuation, as the alternate shifted does,
// compares numbers, and orders for searching.
struct CollatorKind {
    bool shifted;
    bool numeric;
    bool search;
    bool caseLevel;
    const char* type;           // a collation of the locale, its BCP 47 type, or null for its standard one
    const char* icuType;        // ICU's name of the type
};

Collators collatorsOf(const char* locale, CollatorKind kind = {}) {
    PrIntlCollatorOptions options = prIntlCollatorOptionsDefault();
    if (kind.shifted)
        options.alternate = PrIntlCollationAlternate_Shifted;
    if (kind.numeric)
        options.numeric = PrCollationNumeric_On;
    if (kind.search)
        options.collation = PrCollation_Search;
    if (kind.caseLevel)
        options.caseLevel = true;
    if (kind.type != nullptr)
        options.collation = prCollationFromType(kind.type);
    UErrorCode status = U_ZERO_ERROR;
    std::string id = std::string(locale) + (kind.search ? "@collation=search" : "");
    if (kind.type != nullptr)
        id += std::string("@collation=") + kind.icuType;
    UCollator* icu = ucol_open(id.c_str(), &status);
    if (kind.shifted)
        ucol_setAttribute(icu, UCOL_ALTERNATE_HANDLING, UCOL_SHIFTED, &status);
    if (kind.numeric)
        ucol_setAttribute(icu, UCOL_NUMERIC_COLLATION, UCOL_ON, &status);
    if (kind.caseLevel)
        ucol_setAttribute(icu, UCOL_CASE_LEVEL, UCOL_ON, &status);
    return {prIntlCollatorCreate(prIntlLocaleFromId(locale), &options), icu};
}

// Reports where the libraries' orders of `list` differ.
void checkOrders(const char* name, Collators collators, std::vector<std::string> list) {
    std::vector<std::string> ours = list;
    std::stable_sort(ours.begin(), ours.end(), [&](const std::string& a, const std::string& b) {
        return prIntlCollatorCompare(collators.prax, a, b) < 0;
    });
    std::vector<std::string> theirs = list;
    std::stable_sort(theirs.begin(), theirs.end(), [&](const std::string& a, const std::string& b) {
        UErrorCode status = U_ZERO_ERROR;
        return ucol_strcollUTF8(collators.icu, a.data(), int32_t(a.size()), b.data(), int32_t(b.size()), &status) == UCOL_LESS;
    });
    for (size_t i = 0; i < ours.size(); ++i) {
        if (ours[i] != theirs[i]) {
            fprintf(stderr, "%s: the orders differ at %zu: %s and %s\n", name, i, ours[i].c_str(), theirs[i].c_str());
            gFailed = true;
            return;
        }
    }
}

// The cases of a collator: the comparisons of each word with the next, and a sort of the words.
void collatorCases(std::vector<Case>* out, const char* script, const char* locale, std::vector<std::string> list,
        CollatorKind kind = {}) {
    Collators collators = collatorsOf(locale, kind);
    std::string name = std::string("collator ") + script;
    checkOrders(name.c_str(), collators, list);
    uint32_t pairs = uint32_t(list.size() - 1);
    out->push_back({
        name + " compare",
        pairs,
        [=] {
            int sum = 0;
            for (uint32_t i = 0; i < pairs; ++i)
                sum += prIntlCollatorCompare(collators.prax, list[i], list[i + 1]);
            gSink = gSink + uint64_t(sum);
        },
        [=] {
            int sum = 0;
            for (uint32_t i = 0; i < pairs; ++i) {
                UErrorCode status = U_ZERO_ERROR;
                sum += ucol_strcollUTF8(collators.icu, list[i].data(), int32_t(list[i].size()), list[i + 1].data(),
                    int32_t(list[i + 1].size()), &status);
            }
            gSink = gSink + uint64_t(sum);
        },
    });
    out->push_back({
        name + " sort",
        1,
        [=] {
            std::vector<std::string> copy = list;
            std::sort(copy.begin(), copy.end(), [&](const std::string& a, const std::string& b) {
                return prIntlCollatorCompare(collators.prax, a, b) < 0;
            });
            gSink = gSink + copy[0].size();
        },
        [=] {
            std::vector<std::string> copy = list;
            std::sort(copy.begin(), copy.end(), [&](const std::string& a, const std::string& b) {
                UErrorCode status = U_ZERO_ERROR;
                return ucol_strcollUTF8(collators.icu, a.data(), int32_t(a.size()), b.data(), int32_t(b.size()),
                    &status) == UCOL_LESS;
            });
            gSink = gSink + copy[0].size();
        },
    });
}

std::vector<Case> cases() {
    std::vector<Case> out;
    collatorCases(&out, "latin", "en", words(1000, codePoints("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ")));
    collatorCases(&out, "accented", "de", words(1000, codePoints("aäåbcçdeéèfghiíjklmnñoöpqrsßtuüvwxyz")));
    collatorCases(&out, "han", "zh", words(500, codePoints("中文字一二三阿爱波安了吧人大小日月山水火木金土天地上下左右東西南北")));
    // Hangul syllables, which NFD decomposes; kana, which a prefix of Japanese's tailoring follows in the length mark;
    // and Cyrillic, past the table of fast comparisons.
    collatorCases(&out, "hangul", "ko", words(500, codePoints("가나다라마바사아자차카타파하각난닫랄맘밥삿앙잦찿캌탙팦핳")));
    collatorCases(&out, "kana", "ja", words(500, codePoints("あいうえおかきくけこさしすアイウエオカキクケコーゃゅょっ")));
    collatorCases(&out, "cyrillic", "ru", words(1000, codePoints("абвгдеёжзийклмнопрстуфхцчшщъыьэюяАБВГДЕЁЖЗ")));
    // Words with punctuation that the comparison ignores, numbers that it compares by value, and an order for search.
    collatorCases(&out, "ignore punctuation", "en", words(1000, codePoints("abcdefghijklmnop-.,' ")), {.shifted = true});
    collatorCases(&out, "numeric", "en", words(1000, codePoints("abcde 0123456789")), {.numeric = true});
    collatorCases(&out, "search", "en", words(1000, codePoints("abcdefghijklmnopqrstuvwxyzéèàâ")), {.search = true});
    // The text that the comparison weighs by each character's elements: accents as their own combining marks, as NFD
    // writes them; Czech's ch and traditional Spanish's ch and ll, contractions of common letters; Canadian French,
    // whose accents weigh from the end; and a case level.
    collatorCases(&out, "decomposed", "de",
        words(1000, codePoints("abcdefghijklmnopqrstuvwxyz\u0301\u0300\u0308\u0302")));
    collatorCases(&out, "czech", "cs", words(1000, codePoints("abcdefghijklmnopqrstuvwxyzčřšžáéíý")));
    collatorCases(&out, "traditional spanish", "es", words(1000, codePoints("abcdeghilmnopqrstuvñ")),
        {.type = "trad", .icuType = "traditional"});
    collatorCases(&out, "canadian french", "fr-CA", words(1000, codePoints("abcdefghijklmnopqrstuéèàâêç")));
    collatorCases(&out, "case level", "en", words(1000, codePoints("abcdefghijABCDEFGHIJ")), {.caseLevel = true});
    {
        // Two paragraphs that differ only at their ends.
        std::string paragraph;
        for (uint32_t i = 0; i < 20; ++i)
            paragraph += "The quick brown fox jumps over the lazy dog, and then it runs into the forest to find its den. ";
        std::string other = paragraph.substr(0, paragraph.size() - 2) + "x.";
        Collators collators = collatorsOf("en");
        out.push_back({
            "collator compare long",
            1,
            [=] {
                gSink = gSink + uint64_t(prIntlCollatorCompare(collators.prax, paragraph, other));
            },
            [=] {
                UErrorCode status = U_ZERO_ERROR;
                gSink = gSink + uint64_t(ucol_strcollUTF8(collators.icu, paragraph.data(), int32_t(paragraph.size()),
                    other.data(), int32_t(other.size()), &status));
            },
        });
    }
    out.push_back({
        "collator create",
        1,
        [] {
            PrIntlCollatorOptions options = prIntlCollatorOptionsDefault();
            PrIntlCollator* collator = prIntlCollatorCreate(prIntlLocaleFromId("de"), &options);
            gSink = gSink + uint64_t(prIntlCollatorOptions(collator)->strength);
            prIntlCollatorDestroy(collator);
        },
        [] {
            UErrorCode status = U_ZERO_ERROR;
            UCollator* collator = ucol_open("de", &status);
            gSink = gSink + uint64_t(ucol_getStrength(collator));
            ucol_close(collator);
        },
    });

    // Numbers of the magnitudes that pages write, with fractions.
    constexpr uint32_t kNumbers = 1024;
    std::vector<double> numbers;
    SplitMix random{6789};
    for (uint32_t i = 0; i < kNumbers; ++i)
        numbers.push_back(double(random.next() % 10000000) / 100.0);
    {
        PrIntlNumberFormatOptions options = prIntlNumberFormatOptionsDefault();
        PrIntlNumberFormat* format = prIntlNumberFormatCreate(prIntlLocaleFromId("en"), &options);
        UErrorCode status = U_ZERO_ERROR;
        UNumberFormat* theirs = unum_open(UNUM_DECIMAL, nullptr, 0, "en", nullptr, &status);
        // ICU rounds a double's shortest digits, and lib/intl its exact value, as ECMA-402 does. They round alike but
        // where the shortest digits are halfway between two roundings, as the selection of ties measures.
        auto icuFormat = [=] {
            UChar text[64];
            for (double value : numbers) {
                UErrorCode error = U_ZERO_ERROR;
                gSink = gSink + uint64_t(unum_formatDouble(theirs, value, text, 64, nullptr, &error));
            }
        };
        out.push_back({
            "number format",
            kNumbers,
            [=] {
                PrIntlFormatted formatted = {};
                for (double value : numbers) {
                    prIntlFormattedClear(&formatted);
                    prIntlNumberFormatAppendDouble(format, value, &formatted);
                    gSink = gSink + formatted.text.size;
                }
                prIntlFormattedReset(&formatted);
            },
            icuFormat,
        });
        // The formats of each notation and style, beside ICU's of the same skeleton: compact, percent, currency and
        // unit.
        struct Variant {
            const char* name;
            PrIntlNumberFormat* prax;
            const char16_t* skeleton;
        };
        PrIntlNumberFormatOptions compact = prIntlNumberFormatOptionsDefault();
        compact.notation = PrIntlNotation_Compact;
        compact.compactDisplay = PrIntlCompactDisplay_Short;
        compact.grouping = PrIntlGrouping_Min2;
        compact.digits.maximumFractionDigits = 0;
        compact.digits.maximumSignificantDigits = 2;
        compact.digits.roundingType = PrIntlRoundingType_MorePrecision;
        PrIntlNumberFormatOptions percent = prIntlNumberFormatOptionsDefault();
        percent.style = PrIntlNumberStyle_Percent;
        percent.digits.maximumFractionDigits = 0;
        PrIntlNumberFormatOptions money = prIntlNumberFormatOptionsDefault();
        money.digits.minimumFractionDigits = 2;
        money.digits.maximumFractionDigits = 2;
        PrIntlCurrency dollars = {{'U', 'S', 'D'}, PrIntlCurrencyDisplay_Symbol, PrIntlCurrencySign_Standard};
        PrIntlMeasureUnit meters = {};
        prIntlMeasureUnitFromIdentifier("meter", &meters);
        meters.display = PrIntlUnitDisplay_Long;
        const Variant variants[] = {
            {"number format compact", prIntlNumberFormatCreate(prIntlLocaleFromId("en"), &compact), u"compact-short"},
            {"number format percent", prIntlNumberFormatCreate(prIntlLocaleFromId("en"), &percent), u"percent scale/100 precision-integer"},
            {
                "number format currency", prIntlNumberFormatCreateCurrency(prIntlLocaleFromId("en"), &money, &dollars),
                u"currency/USD .00",
            },
            {
                "number format unit", prIntlNumberFormatCreateUnit(prIntlLocaleFromId("en"), &options, &meters),
                u"measure-unit/length-meter unit-width-full-name .###",
            },
        };
        for (const Variant& variant : variants) {
            UNumberFormatter* theirsVariant = unumf_openForSkeletonAndLocale(variant.skeleton, -1, "en", &status);
            PrIntlNumberFormat* ours = variant.prax;
            out.push_back({
                variant.name,
                kNumbers,
                [=] {
                    PrIntlFormatted formatted = {};
                    for (double value : numbers) {
                        prIntlFormattedClear(&formatted);
                        prIntlNumberFormatAppendDouble(ours, value, &formatted);
                        gSink = gSink + formatted.text.size;
                    }
                    prIntlFormattedReset(&formatted);
                },
                [=] {
                    UErrorCode error = U_ZERO_ERROR;
                    UFormattedNumber* result = unumf_openResult(&error);
                    UChar text[96];
                    for (double value : numbers) {
                        unumf_formatDouble(theirsVariant, value, result, &error);
                        gSink = gSink + uint64_t(unumf_resultToString(result, text, 96, &error));
                    }
                    unumf_closeResult(result);
                },
            });
        }
        // Decimals of more digits than a double holds, as a string or a BigInt gives them: exact on both sides.
        std::vector<std::string> decimals;
        for (uint32_t i = 0; i < kNumbers; ++i)
            decimals.push_back(std::to_string(random.next() % 1000000000) + "." + std::to_string(random.next()));
        UNumberFormatter* theirsDecimal = unumf_openForSkeletonAndLocale(u".###", -1, "en", &status);
        out.push_back({
            "number format decimal string",
            kNumbers,
            [=] {
                PrIntlFormatted formatted = {};
                for (const std::string& decimal : decimals) {
                    PrIntlNumber number = prIntlNumberFromString(decimal);
                    prIntlFormattedClear(&formatted);
                    prIntlNumberFormatAppend(format, &number, &formatted);
                    gSink = gSink + formatted.text.size;
                    prIntlNumberReset(&number);
                }
                prIntlFormattedReset(&formatted);
            },
            [=] {
                UErrorCode error = U_ZERO_ERROR;
                UFormattedNumber* result = unumf_openResult(&error);
                UChar text[96];
                for (const std::string& decimal : decimals) {
                    unumf_formatDecimal(theirsDecimal, decimal.data(), int32_t(decimal.size()), result, &error);
                    gSink = gSink + uint64_t(unumf_resultToString(result, text, 96, &error));
                }
                unumf_closeResult(result);
            },
        });
        UPluralRules* rules = uplrules_open("en", &status);
        PrIntlLocale english = prIntlLocaleFromId("en");
        PrIntlPluralRules* plurals = prIntlPluralRulesCreate(english, PrIntlPluralType_Cardinal, &options);
        // Counts, as a page selects a plural for, the numbers with fractions above, and numbers whose shortest digits
        // are halfway between two roundings to three places, which lib/intl rounds by their exact digits and ICU by the
        // shortest, to another result where the exact value is on the other side.
        std::vector<double> counts;
        std::vector<double> ties;
        for (uint32_t k = 0; k < kNumbers; ++k) {
            counts.push_back(double(random.next() % 1000));
            ties.push_back(double(random.next() % 1000000) / 1000.0 + 0.0005);
        }
        for (const auto& [name, values] : {std::pair{"plural select count", counts},
            std::pair{"plural select", numbers}, std::pair{"plural select ties", ties}}) {
            out.push_back({
                name,
                kNumbers,
                [=] {
                    for (double value : values)
                        gSink = gSink + prIntlPluralRulesSelectDouble(plurals, value);
                },
                [=] {
                    UChar keyword[16];
                    for (double value : values) {
                        UErrorCode error = U_ZERO_ERROR;
                        gSink = gSink + uint64_t(uplrules_select(rules, value, keyword, 16, &error));
                    }
                },
            });
        }
    }

    // Moments across the years around now, in a zone of daylight saving time.
    {
        std::vector<double> moments;
        for (uint32_t i = 0; i < kNumbers; ++i)
            moments.push_back(1.7e12 + double(random.next() % 1000000000) * 1000.0);
        PrIntlDateTimeFormatOptions options = {};
        options.dateStyle = PrIntlDateStyle_Medium;
        options.timeStyle = PrIntlDateStyle_Short;
        options.timeZone = PrTimeZone_America_New_York;
        PrIntlDateTimeFormat* format = prIntlDateTimeFormatCreate(prIntlLocaleFromId("en"), &options);
        const std::vector<UChar> zone = utf16("America/New_York");
        UErrorCode status = U_ZERO_ERROR;
        UDateFormat* theirs = udat_open(UDAT_SHORT, UDAT_MEDIUM, "en", zone.data(), int32_t(zone.size()), nullptr, 0, &status);
        out.push_back({
            "date format",
            kNumbers,
            [=] {
                PrIntlFormatted formatted = {};
                for (double moment : moments) {
                    prIntlFormattedClear(&formatted);
                    prIntlDateTimeFormatAppend(format, moment, &formatted);
                    gSink = gSink + formatted.text.size;
                }
                prIntlFormattedReset(&formatted);
            },
            [=] {
                UChar text[64];
                for (double moment : moments) {
                    UErrorCode error = U_ZERO_ERROR;
                    gSink = gSink + uint64_t(udat_format(theirs, moment, text, 64, nullptr, &error));
                }
            },
        });
        // The parts of each moment, as formatToParts reads them: lib/intl writes them with the text.
        out.push_back({
            "date parts",
            kNumbers,
            [=] {
                PrIntlFormatted formatted = {};
                for (double moment : moments) {
                    prIntlFormattedClear(&formatted);
                    prIntlDateTimeFormatAppend(format, moment, &formatted);
                    gSink = gSink + formatted.partCount;
                }
                prIntlFormattedReset(&formatted);
            },
            [=] {
                UChar text[64];
                UErrorCode error = U_ZERO_ERROR;
                UFieldPositionIterator* fields = ufieldpositer_open(&error);
                for (double moment : moments) {
                    gSink = gSink + uint64_t(udat_formatForFields(theirs, moment, text, 64, fields, &error));
                    int32_t begin = 0;
                    int32_t end = 0;
                    while (ufieldpositer_next(fields, &begin, &end) >= 0)
                        gSink = gSink + uint64_t(end - begin);
                }
                ufieldpositer_close(fields);
            },
        });
        // Ranges of a few days, in the year, month and day.
        PrIntlDateTimeFormatOptions dayOptions = {};
        dayOptions.year = PrIntlDateNumeric_Numeric;
        dayOptions.month = PrIntlDateMonth_Short;
        dayOptions.day = PrIntlDateNumeric_Numeric;
        dayOptions.timeZone = options.timeZone;
        PrIntlDateTimeFormat* days = prIntlDateTimeFormatCreate(prIntlLocaleFromId("en"), &dayOptions);
        UDateIntervalFormat* theirsDays = udtitvfmt_open("en", u"yMMMd", -1, zone.data(), int32_t(zone.size()), &status);
        out.push_back({
            "date range",
            kNumbers,
            [=] {
                PrIntlFormatted formatted = {};
                for (double moment : moments) {
                    prIntlFormattedClear(&formatted);
                    prIntlDateTimeFormatAppendRange(days, moment, moment + 3 * 86400000.0, &formatted);
                    gSink = gSink + formatted.text.size;
                }
                prIntlFormattedReset(&formatted);
            },
            [=] {
                UChar text[96];
                for (double moment : moments) {
                    UErrorCode error = U_ZERO_ERROR;
                    gSink = gSink + uint64_t(udtitvfmt_format(theirsDays, moment, moment + 3 * 86400000.0, text, 96,
                        nullptr, &error));
                }
            },
        });
        // A long date in Japanese's imperial calendar, whose eras the year counts in.
        PrIntlDateTimeFormatOptions japaneseOptions = {};
        japaneseOptions.calendar = PrCalendar_Japanese;
        japaneseOptions.dateStyle = PrIntlDateStyle_Long;
        japaneseOptions.timeZone = options.timeZone;
        PrIntlDateTimeFormat* japanese = prIntlDateTimeFormatCreate(prIntlLocaleFromId("ja"), &japaneseOptions);
        UDateFormat* theirsJapanese = udat_open(UDAT_NONE, UDAT_LONG, "ja@calendar=japanese", zone.data(),
            int32_t(zone.size()), nullptr, 0, &status);
        out.push_back({
            "date format japanese",
            kNumbers,
            [=] {
                PrIntlFormatted formatted = {};
                for (double moment : moments) {
                    prIntlFormattedClear(&formatted);
                    prIntlDateTimeFormatAppend(japanese, moment, &formatted);
                    gSink = gSink + formatted.text.size;
                }
                prIntlFormattedReset(&formatted);
            },
            [=] {
                UChar text[64];
                for (double moment : moments) {
                    UErrorCode error = U_ZERO_ERROR;
                    gSink = gSink + uint64_t(udat_format(theirsJapanese, moment, text, 64, nullptr, &error));
                }
            },
        });
        out.push_back({
            "date create",
            1,
            [=] {
                PrIntlDateTimeFormat* made = prIntlDateTimeFormatCreate(prIntlLocaleFromId("en"), &options);
                gSink = gSink + uint64_t(prIntlDateTimeFormatOptions(made)->dateStyle);
                prIntlDateTimeFormatDestroy(made);
            },
            [=] {
                UErrorCode error = U_ZERO_ERROR;
                UDateFormat* made =
                    udat_open(UDAT_SHORT, UDAT_MEDIUM, "en", zone.data(), int32_t(zone.size()), nullptr, 0, &error);
                gSink = gSink + uint64_t(error);
                udat_close(made);
            },
        });
    }

    // A list of three items, and a relative time.
    {
        PrIntlListFormatOptions options = {.type = PrIntlListType_Conjunction, .style = PrIntlListStyle_Long};
        PrIntlListFormat* format = prIntlListFormatCreate(prIntlLocaleFromId("en"), &options);
        UErrorCode status = U_ZERO_ERROR;
        UListFormatter* theirs = ulistfmt_open("en", &status);
        std::vector<std::vector<UChar>> items = {utf16("apples"), utf16("pears"), utf16("plums")};
        out.push_back({
            "list format",
            1,
            [=] {
                const PrStringView views[] = {"apples", "pears", "plums"};
                PrIntlFormatted formatted = {};
                prIntlListFormatAppend(format, views, 3, &formatted);
                gSink = gSink + formatted.text.size;
                prIntlFormattedReset(&formatted);
            },
            [=] {
                const UChar* strings[] = {items[0].data(), items[1].data(), items[2].data()};
                const int32_t lengths[] =
                    {int32_t(items[0].size()), int32_t(items[1].size()), int32_t(items[2].size())};
                UChar text[64];
                UErrorCode error = U_ZERO_ERROR;
                gSink = gSink + uint64_t(ulistfmt_format(theirs, strings, lengths, 3, text, 64, &error));
            },
        });
        PrIntlRelativeTimeFormatOptions relativeOptions = {
            .style = PrIntlRelativeStyle_Long,
            .numeric = PrIntlRelativeNumeric_Always,
        };
        PrIntlRelativeTimeFormat* relative = prIntlRelativeTimeFormatCreate(prIntlLocaleFromId("en"), &relativeOptions);
        URelativeDateTimeFormatter* theirsRelative =
            ureldatefmt_open("en", nullptr, UDAT_STYLE_LONG, UDISPCTX_CAPITALIZATION_NONE, &status);
        out.push_back({
            "relative format",
            1,
            [=] {
                PrIntlFormatted formatted = {};
                prIntlRelativeTimeFormatAppend(relative, -3, PrIntlTimeUnit_Day, &formatted);
                gSink = gSink + formatted.text.size;
                prIntlFormattedReset(&formatted);
            },
            [=] {
                UChar text[64];
                UErrorCode error = U_ZERO_ERROR;
                gSink = gSink + uint64_t(ureldatefmt_formatNumeric(theirsRelative, -3, UDAT_REL_UNIT_DAY, text, 64, &error));
            },
        });
    }

    // The words of a paragraph, and the paragraph in Turkish uppercase.
    {
        std::string paragraph;
        for (uint32_t i = 0; i < 4; ++i)
            paragraph += "The quick brown fox jumps over the lazy dog, and then it runs into the forest to find its den. ";
        PrIntlSegmenter* segmenter = prIntlSegmenterCreate(prIntlLocaleFromId("en"), PrIntlGranularity_Word);
        UErrorCode status = U_ZERO_ERROR;
        UBreakIterator* breaks = ubrk_open(UBRK_WORD, "en", nullptr, 0, &status);
        out.push_back({
            "segmenter words",
            1,
            [=] {
                PrStringView text(paragraph.data(), paragraph.size());
                uint32_t words = 0;
                for (size_t at = 0; at < text.size;) {
                    size_t end = prIntlSegmenterNext(segmenter, text, at);
                    words += prIntlSegmentIsWordLike(PrStringView(text.data + at, end - at)) ? 1 : 0;
                    at = end;
                }
                gSink = gSink + words;
            },
            [=] {
                UErrorCode error = U_ZERO_ERROR;
                UText* text = utext_openUTF8(nullptr, paragraph.data(), int64_t(paragraph.size()), &error);
                ubrk_setUText(breaks, text, &error);
                uint32_t words = 0;
                for (int32_t end = ubrk_next(breaks); end != UBRK_DONE; end = ubrk_next(breaks))
                    words += ubrk_getRuleStatus(breaks) >= UBRK_WORD_LETTER ? 1 : 0;
                utext_close(text);
                gSink = gSink + words;
            },
        });
        // Graphemes of text with marks and emoji, and the paragraph's sentences.
        std::string marked;
        for (uint32_t i = 0; i < 8; ++i)
            marked += "Cafe\u0301 na\u00efve \U0001F469\u200D\U0001F4BB \U0001F44D\U0001F3FD \u0939\u093F\u0928\u094D\u0926\u0940 ";
        struct Breaks {
            const char* name;
            PrIntlGranularity granularity;
            UBreakIteratorType type;
            const std::string* text;
        };
        const Breaks breaking[] = {
            {"segmenter graphemes", PrIntlGranularity_Grapheme, UBRK_CHARACTER, &marked},
            {"segmenter sentences", PrIntlGranularity_Sentence, UBRK_SENTENCE, &paragraph},
        };
        for (const Breaks& kind : breaking) {
            PrIntlSegmenter* ours = prIntlSegmenterCreate(prIntlLocaleFromId("en"), kind.granularity);
            UBreakIterator* theirs = ubrk_open(kind.type, "en", nullptr, 0, &status);
            std::string text = *kind.text;
            out.push_back({
                kind.name,
                1,
                [=] {
                    PrStringView view(text.data(), text.size());
                    uint32_t segments = 0;
                    for (size_t at = 0; at < view.size; ++segments)
                        at = prIntlSegmenterNext(ours, view, at);
                    gSink = gSink + segments;
                },
                [=] {
                    UErrorCode error = U_ZERO_ERROR;
                    UText* utext = utext_openUTF8(nullptr, text.data(), int64_t(text.size()), &error);
                    ubrk_setUText(theirs, utext, &error);
                    uint32_t segments = 0;
                    for (int32_t end = ubrk_next(theirs); end != UBRK_DONE; end = ubrk_next(theirs))
                        ++segments;
                    utext_close(utext);
                    gSink = gSink + segments;
                },
            });
        }
        UCaseMap* caseMap = ucasemap_open("tr", 0, &status);
        out.push_back({
            "upper tr",
            1,
            [=] {
                PrTextBuffer upper = {};
                prUnicodeAppendCase(paragraph, PrUnicodeCase_Upper, prLanguageFromSubtag("tr"), &upper);
                gSink = gSink + upper.size;
                prTextBufferReset(&upper);
            },
            [=] {
                char upper[1024];
                UErrorCode error = U_ZERO_ERROR;
                gSink = gSink + uint64_t(ucasemap_utf8ToUpper(caseMap, upper, int32_t(sizeof(upper)), paragraph.data(),
                    int32_t(paragraph.size()), &error));
            },
        });
    }
    return out;
}

bool selected(const std::string& name, const std::vector<const char*>& prefixes) {
    if (prefixes.empty())
        return true;
    for (const char* prefix : prefixes) {
        if (name.compare(0, strlen(prefix), prefix) == 0)
            return true;
    }
    return false;
}

void writeRow(bool first, const char* engine, const std::string& name, const HarnessCounters& cost) {
    PrTextBuffer row{};
    prTextBufferAppend(&row, first ? "\n  {\"engine\": " : ",\n  {\"engine\": ");
    harnessWriteString(&row, engine);
    prTextBufferAppend(&row, ", \"name\": ");
    harnessWriteString(&row, name);
    harnessAppendFormat(&row, ", \"time\": %.9g", cost.millis);
    HarnessCounts counts{};
    harnessCountsAdd(&counts, "time", cost);
    harnessCountsWrite(&counts, &row);
    prTextBufferAppend(&row, "}");
    printf("%.*s", int(row.size), row.data);
    prTextBufferReset(&row);
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    const char* repeated = nullptr;
    const char* repeatedEngine = "prax";
    std::vector<const char*> prefixes;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--repeat") == 0 && i + 1 < argc)
            repeated = argv[++i];
        else if (strcmp(argv[i], "--engine") == 0 && i + 1 < argc)
            repeatedEngine = argv[++i];
        else
            prefixes.push_back(argv[i]);
    }
    std::vector<Case> all = cases();
    if (repeated != nullptr) {
        for (Case& test : all) {
            if (test.name == repeated) {
                harnessRepeat(strcmp(repeatedEngine, "icu") == 0 ? test.icu : test.prax);
                return 0;
            }
        }
        fprintf(stderr, "no case named %s\n", repeated);
        return 1;
    }
    printf("[");
    bool first = true;
    for (Case& test : all) {
        if (!selected(test.name, prefixes))
            continue;
        writeRow(first, "prax", test.name, harnessEach(harnessMeasure(test.prax), test.count));
        writeRow(false, "icu", test.name, harnessEach(harnessMeasure(test.icu), test.count));
        first = false;
    }
    printf("\n]\n");
    return gFailed ? 1 : 0;
}
