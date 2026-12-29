#include "pr/array.h"
#include "pr/float.h"
#include "pr/intl.h"
#include "pr/intl_currency.h"
#include "pr/intl_number.h"
#include "pr/intl_plural.h"
#include "pr/intl_unit.h"
#include "pr/locale_preferences.h"

#include "intl/tests/intl_test.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

PrIntlLocale localeOf(const char* tag) {
    PrIntlLocale locale = prIntlLocaleFromId(tag);
    REQUIRE(locale != kPrIntlLocaleMissing);
    return locale;
}

// Returns the text of `number` as `format` writes it, and destroys the format.
String written(PrIntlNumberFormat* format, PrIntlNumber number) {
    PrIntlFormatted out = {};
    prIntlNumberFormatAppend(format, &number, &out);
    String text(prTextBufferView(&out.text));
    prIntlFormattedReset(&out);
    prIntlNumberReset(&number);
    prIntlNumberFormatDestroy(format);
    return text;
}

String formatted(const char* tag, const PrIntlNumberFormatOptions& options, PrIntlNumber number) {
    return written(prIntlNumberFormatCreate(localeOf(tag), &options), number);
}

// Returns the text of an amount of `code` displayed as `display`, in a format with `digits` fraction digits.
String amount(const char* tag, const char* code, PrIntlCurrencyDisplay display, double value,
        PrIntlCurrencySign sign = PrIntlCurrencySign_Standard) {
    PrIntlNumberFormatOptions options = prIntlNumberFormatOptionsDefault();
    uint8_t digits = uint8_t(prIntlCurrencyDigits(code));
    options.digits.minimumFractionDigits = digits;
    options.digits.maximumFractionDigits = digits;
    PrIntlCurrency currency = {{code[0], code[1], code[2]}, display, sign};
    return written(prIntlNumberFormatCreateCurrency(localeOf(tag), &options, &currency), prIntlNumberFromDouble(value));
}

String measure(const char* tag, const char* identifier, PrIntlUnitDisplay display, double value) {
    PrIntlMeasureUnit unit = {};
    REQUIRE(prIntlMeasureUnitFromIdentifier(identifier, &unit));
    unit.display = display;
    PrIntlNumberFormatOptions options = prIntlNumberFormatOptionsDefault();
    return written(prIntlNumberFormatCreateUnit(localeOf(tag), &options, &unit), prIntlNumberFromDouble(value));
}

// Returns the text of a range and the sources of its parts, each a letter: s for Shared, a for the start, b for the
// end.
String range(PrIntlNumberFormat* format, double start, double end, String* sources = nullptr) {
    PrIntlNumber first = prIntlNumberFromDouble(start);
    PrIntlNumber last = prIntlNumberFromDouble(end);
    PrIntlFormatted out = {};
    prIntlNumberFormatAppendRange(format, &first, &last, &out);
    String text(prTextBufferView(&out.text));
    if (sources != nullptr) {
        String letters;
        const char kLetters[] = {'s', 'a', 'b'};
        for (uint32_t i = 0; i < out.partCount; ++i)
            letters.append(kLetters[out.parts[i].source]);
        *sources = letters;
    }
    prIntlFormattedReset(&out);
    prIntlNumberReset(&first);
    prIntlNumberReset(&last);
    return text;
}

String formatted(const char* tag, const PrIntlNumberFormatOptions& options, double value) {
    return formatted(tag, options, prIntlNumberFromDouble(value));
}

String formatted(const char* tag, double value) {
    return formatted(tag, prIntlNumberFormatOptionsDefault(), value);
}

String rounded(const char* text, const PrIntlDigitOptions& options) {
    PrIntlNumber number = prIntlNumberFromString(text);
    PrTextBuffer out = {};
    PrIntlNumber result = prIntlNumberRound(&number, &options, &out);
    String digits(prTextBufferView(&out));
    prTextBufferReset(&out);
    prIntlNumberReset(&result);
    prIntlNumberReset(&number);
    return digits;
}

// The options of a compact notation as Intl.NumberFormat resolves them: whole numbers or two significant digits,
// whichever keeps more, grouped only with two digits before the first separator.
PrIntlNumberFormatOptions compact(PrIntlCompactDisplay display) {
    PrIntlNumberFormatOptions options = prIntlNumberFormatOptionsDefault();
    options.notation = PrIntlNotation_Compact;
    options.compactDisplay = display;
    options.grouping = PrIntlGrouping_Min2;
    options.digits.maximumFractionDigits = 0;
    options.digits.maximumSignificantDigits = 2;
    options.digits.roundingType = PrIntlRoundingType_MorePrecision;
    return options;
}

String category(const char* tag, PrIntlPluralType type, const char* digits) {
    return String(prIntlPluralCategoryName(prIntlPluralSelect(localeOf(tag), type, digits, 0)));
}

// Returns the double that `text` reads as in a format of `tag` in `style`, or NaN if it reads as no number.
double parsed(const char* tag, const char* text, PrIntlNumberStyle style = PrIntlNumberStyle_Decimal) {
    PrIntlNumberFormatOptions options = prIntlNumberFormatOptionsDefault();
    options.style = style;
    PrIntlNumberFormat* format = prIntlNumberFormatCreate(localeOf(tag), &options);
    PrIntlNumber number = {};
    double value = kPrF64Nan;
    if (prIntlNumberFormatParse(format, text, &number))
        value = prIntlNumberToDouble(&number);
    prIntlNumberReset(&number);
    prIntlNumberFormatDestroy(format);
    return value;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a number is exact: a double's every digit, and a string's digits beyond any double") {
    PrIntlNumber tenth = prIntlNumberFromDouble(0.1);
    CHECK(prRawStringView(&tenth.digits) == "1000000000000000055511151231257827021181583404541015625");
    CHECK(tenth.exponent == -55);
    prIntlNumberReset(&tenth);
    PrIntlNumber big = prIntlNumberFromString("  -12345678901234567890.1230e3\n");
    CHECK(prRawStringView(&big.digits) == "12345678901234567890123");
    CHECK(big.exponent == 0);
    CHECK(big.negative);
    prIntlNumberReset(&big);
    PrIntlNumber hex = prIntlNumberFromString("0xFFFFFFFFFFFFFFFFFF");
    CHECK(prRawStringView(&hex.digits) == "4722366482869645213695");
    prIntlNumberReset(&hex);
    CHECK(prIntlNumberFromString("1e").kind == PrIntlNumberKind_Nan);
    CHECK(prIntlNumberFromString("-Infinity").kind == PrIntlNumberKind_Infinity);
    CHECK(prIntlNumberFromString("").kind == PrIntlNumberKind_Finite);
}

TEST_CASE("a string's exponent saturates at the bound by the place of its first digit, not by its literal exponent") {
    PrIntlNumber near = prIntlNumberFromString("1.23e-99999");
    CHECK(prRawStringView(&near.digits) == "123");
    CHECK(near.exponent == -100001);
    prIntlNumberReset(&near);
    PrIntlNumber beyond = prIntlNumberFromString("12e100005");
    CHECK(prRawStringView(&beyond.digits) == "12");
    CHECK(beyond.exponent == 99999);
    prIntlNumberReset(&beyond);
}

TEST_CASE("rounding works on the exact digits, by the rounding mode, the increment and the priority") {
    PrIntlDigitOptions options = prIntlDigitOptionsDefault();
    options.maximumFractionDigits = 2;
    CHECK(rounded("1.005", options) == "1.01");
    options.roundingMode = PrIntlRoundingMode_HalfEven;
    CHECK(rounded("1.005", options) == "1");
    CHECK(rounded("1.015", options) == "1.02");
    options.roundingMode = PrIntlRoundingMode_Floor;
    CHECK(rounded("-1.001", options) == "1.01");
    options.roundingMode = PrIntlRoundingMode_HalfExpand;
    options.minimumFractionDigits = 2;
    options.roundingIncrement = 25;
    CHECK(rounded("1.13", options) == "1.25");
    CHECK(rounded("1.12", options) == "1.00");
    options = prIntlDigitOptionsDefault();
    options.roundingType = PrIntlRoundingType_SignificantDigits;
    options.maximumSignificantDigits = 2;
    CHECK(rounded("123456", options) == "120000");
    CHECK(rounded("0.0009876", options) == "0.00099");
    CHECK(rounded("9.99", options) == "10");
    options.minimumSignificantDigits = 3;
    options.maximumSignificantDigits = 3;
    CHECK(rounded("1", options) == "1.00");
    options = prIntlDigitOptionsDefault();
    options.maximumFractionDigits = 2;
    options.maximumSignificantDigits = 2;
    options.roundingType = PrIntlRoundingType_MorePrecision;
    CHECK(rounded("1.23456", options) == "1.23");
    options.roundingType = PrIntlRoundingType_LessPrecision;
    CHECK(rounded("1.23456", options) == "1.2");
    options = prIntlDigitOptionsDefault();
    options.minimumIntegerDigits = 3;
    options.minimumFractionDigits = 2;
    options.trailingZeroDisplay = PrIntlTrailingZeroDisplay_StripIfInteger;
    CHECK(rounded("5", options) == "005");
    CHECK(rounded("5.1", options) == "005.10");
}

TEST_CASE("a number is grouped and written with the symbols and digits of its locale" * intlNeeds("ar", "de", "fr")) {
    CHECK(formatted("en", 1234567.891) == "1,234,567.891");
    CHECK(formatted("de", 1234567.891) == "1.234.567,891");
    CHECK(formatted("en-IN", 1234567) == "12,34,567");
    CHECK(formatted("es", 1234) == "1234");
    CHECK(formatted("es", 12345) == "12.345");
    CHECK(formatted("fr", 1234.5) == "1 234,5");
    CHECK(formatted("ar-EG", -123) == "؜-١٢٣");
    CHECK(formatted("en", 0.0) == "0");
    CHECK(formatted("en", -0.0) == "-0");
    CHECK(formatted("en", kPrF64Infinity) == "∞");
    CHECK(formatted("en", prIntlNumberFormatOptionsDefault(), prIntlNumberFromString("not a number")) == "NaN");
    PrIntlNumberFormatOptions options = prIntlNumberFormatOptionsDefault();
    options.numbering = PrNumberingSystem_Arab;
    CHECK(formatted("en", options, 1234.5) == "١٬٢٣٤٫٥");
    options = prIntlNumberFormatOptionsDefault();
    options.grouping = PrIntlGrouping_Never;
    CHECK(formatted("en", options, 1234567.0) == "1234567");
}

TEST_CASE("the sign display chooses which numbers carry a sign") {
    PrIntlNumberFormatOptions options = prIntlNumberFormatOptionsDefault();
    options.signDisplay = PrIntlSignDisplay_Always;
    CHECK(formatted("en", options, 5) == "+5");
    CHECK(formatted("en", options, 0.0) == "+0");
    CHECK(formatted("en", options, -0.0) == "-0");
    options.signDisplay = PrIntlSignDisplay_ExceptZero;
    CHECK(formatted("en", options, 0.0) == "0");
    CHECK(formatted("en", options, -0.0001) == "0");
    CHECK(formatted("en", options, -5) == "-5");
    options.signDisplay = PrIntlSignDisplay_Negative;
    CHECK(formatted("en", options, -0.0) == "0");
    CHECK(formatted("en", options, -5) == "-5");
    options.signDisplay = PrIntlSignDisplay_Never;
    CHECK(formatted("en", options, -5) == "5");
}

TEST_CASE("percents, scientific and engineering notation, and compact notation in each locale's words" * intlNeeds("de", "ja")) {
    PrIntlNumberFormatOptions options = prIntlNumberFormatOptionsDefault();
    options.style = PrIntlNumberStyle_Percent;
    options.digits.maximumFractionDigits = 0;
    CHECK(formatted("en", options, 0.256) == "26%");
    CHECK(formatted("de", options, 0.256) == "26 %");
    options = prIntlNumberFormatOptionsDefault();
    options.notation = PrIntlNotation_Scientific;
    CHECK(formatted("en", options, 123456) == "1.235E5");
    CHECK(formatted("en", options, 0.00012) == "1.2E-4");
    options.notation = PrIntlNotation_Engineering;
    CHECK(formatted("en", options, 123456) == "123.456E3");
    CHECK(formatted("en", compact(PrIntlCompactDisplay_Short), 1234) == "1.2K");
    CHECK(formatted("en", compact(PrIntlCompactDisplay_Short), 999999) == "1M");
    CHECK(formatted("en", compact(PrIntlCompactDisplay_Short), 123) == "123");
    CHECK(formatted("en", compact(PrIntlCompactDisplay_Long), 1500000) == "1.5 million");
    CHECK(formatted("de", compact(PrIntlCompactDisplay_Short), 1234) == "1234");
    CHECK(formatted("ja", compact(PrIntlCompactDisplay_Short), 12345) == "1.2万");
    PrIntlFormatted parts = {};
    PrIntlNumber number = prIntlNumberFromDouble(-1500000);
    PrIntlNumberFormatOptions longCompact = compact(PrIntlCompactDisplay_Long);
    PrIntlNumberFormat* format = prIntlNumberFormatCreate(localeOf("en"), &longCompact);
    prIntlNumberFormatAppend(format, &number, &parts);
    prIntlNumberFormatDestroy(format);
    REQUIRE(parts.partCount == 6);
    const PrIntlPartKind kinds[] = {
        PrIntlPartKind_MinusSign, PrIntlPartKind_Integer, PrIntlPartKind_Decimal,
        PrIntlPartKind_Fraction, PrIntlPartKind_Literal, PrIntlPartKind_Compact,
    };
    for (uint32_t i = 0; i < 6; ++i)
        CHECK(parts.parts[i].kind == kinds[i]);
    CHECK(prIntlFormattedPart(&parts, 5) == "million");
    prIntlFormattedReset(&parts);
    prIntlNumberReset(&number);
}

TEST_CASE("plural rules select by CLDR's rules of each locale, from the digits that a number is written with" *
        intlNeeds("ar", "fr", "ja", "pl")) {
    CHECK(category("en", PrIntlPluralType_Cardinal, "1") == "one");
    CHECK(category("en", PrIntlPluralType_Cardinal, "1.0") == "other");
    CHECK(category("fr", PrIntlPluralType_Cardinal, "0") == "one");
    CHECK(category("fr", PrIntlPluralType_Cardinal, "1.5") == "one");
    CHECK(category("fr", PrIntlPluralType_Cardinal, "1000000") == "many");
    CHECK(category("fr", PrIntlPluralType_Cardinal, "2") == "other");
    CHECK(category("en", PrIntlPluralType_Ordinal, "1") == "one");
    CHECK(category("en", PrIntlPluralType_Ordinal, "22") == "two");
    CHECK(category("en", PrIntlPluralType_Ordinal, "103") == "few");
    CHECK(category("en", PrIntlPluralType_Ordinal, "11") == "other");
    CHECK(category("ar", PrIntlPluralType_Cardinal, "0") == "zero");
    CHECK(category("ar", PrIntlPluralType_Cardinal, "2") == "two");
    CHECK(category("ar", PrIntlPluralType_Cardinal, "3") == "few");
    CHECK(category("ar", PrIntlPluralType_Cardinal, "11") == "many");
    CHECK(category("ar", PrIntlPluralType_Cardinal, "100") == "other");
    CHECK(category("pl", PrIntlPluralType_Cardinal, "22") == "few");
    CHECK(category("pl", PrIntlPluralType_Cardinal, "25") == "many");
    CHECK(category("pl", PrIntlPluralType_Cardinal, "1.5") == "other");
    CHECK(category("ja", PrIntlPluralType_Cardinal, "1") == "other");
    PrIntlPluralCategory categories[6] = {};
    CHECK(prIntlPluralCategories(localeOf("ar"), PrIntlPluralType_Cardinal, categories, 6) == 6);
    CHECK(prIntlPluralCategories(localeOf("ja"), PrIntlPluralType_Cardinal, categories, 6) == 1);
    CHECK(categories[0] == PrIntlPluralCategory_Other);
    CHECK(prIntlPluralSelectRange(localeOf("en"), PrIntlPluralCategory_One, PrIntlPluralCategory_Other) ==
        PrIntlPluralCategory_Other);
}

TEST_CASE("a notation's exponent is an operand: compact millions in French are many" * intlNeeds("fr")) {
    PrIntlNumberFormatOptions standard = prIntlNumberFormatOptionsDefault();
    PrIntlNumberFormatOptions compactOptions = compact(PrIntlCompactDisplay_Short);
    PrIntlPluralRules* plain = prIntlPluralRulesCreate(localeOf("fr"), PrIntlPluralType_Cardinal, &standard);
    PrIntlPluralRules* compacted = prIntlPluralRulesCreate(localeOf("fr"), PrIntlPluralType_Cardinal, &compactOptions);
    PrIntlNumber number = prIntlNumberFromDouble(1.5e6);
    CHECK(prIntlPluralRulesSelect(plain, &number) == PrIntlPluralCategory_Other);
    CHECK(prIntlPluralRulesSelect(compacted, &number) == PrIntlPluralCategory_Many);
    // Each selection reuses the rules' storage, and a smaller number after a larger one reads only its own digits.
    PrIntlNumber one = prIntlNumberFromDouble(1);
    CHECK(prIntlPluralRulesSelect(plain, &one) == PrIntlPluralCategory_One);
    CHECK(prIntlPluralRulesSelect(compacted, &one) == PrIntlPluralCategory_One);
    prIntlNumberReset(&one);
    prIntlNumberReset(&number);
    prIntlPluralRulesDestroy(compacted);
    prIntlPluralRulesDestroy(plain);
}

TEST_CASE("an amount is written in the locale's currency pattern, with the currency's code, symbol or name" *
        intlNeeds("de", "ja")) {
    CHECK(prIntlCurrencyDigits("JPY") == 0);
    CHECK(prIntlCurrencyDigits("BHD") == 3);
    CHECK(prIntlCurrencyDigits("XYZ") == 2);
    CHECK(amount("en", "USD", PrIntlCurrencyDisplay_Symbol, 1234.5) == "$1,234.50");
    CHECK(amount("en", "USD", PrIntlCurrencyDisplay_Code, 1234.5) == "USD\u00a01,234.50");
    CHECK(amount("en", "USD", PrIntlCurrencyDisplay_Name, 1234.5) == "1,234.50 US dollars");
    CHECK(amount("en", "USD", PrIntlCurrencyDisplay_Name, 1) == "1.00 US dollars");
    CHECK(amount("en", "CAD", PrIntlCurrencyDisplay_Symbol, 3) == "CA$3.00");
    CHECK(amount("en", "CAD", PrIntlCurrencyDisplay_NarrowSymbol, 3) == "$3.00");
    CHECK(amount("de", "EUR", PrIntlCurrencyDisplay_Symbol, 1234.5) == "1.234,50\u00a0\u20ac");
    CHECK(amount("ja", "JPY", PrIntlCurrencyDisplay_Symbol, 1234) == "\uffe51,234");
    CHECK(amount("en", "USD", PrIntlCurrencyDisplay_Symbol, -5, PrIntlCurrencySign_Accounting) == "($5.00)");
    CHECK(amount("en", "USD", PrIntlCurrencyDisplay_Symbol, -5) == "-$5.00");
}

TEST_CASE("a measurement is written in its unit's pattern of a length, which agrees with it in plural" * intlNeeds("de")) {
    CHECK(measure("en", "meter", PrIntlUnitDisplay_Long, 1) == "1 meter");
    CHECK(measure("en", "meter", PrIntlUnitDisplay_Long, 2) == "2 meters");
    CHECK(measure("en", "meter", PrIntlUnitDisplay_Short, 2) == "2 m");
    CHECK(measure("en", "meter", PrIntlUnitDisplay_Narrow, 2) == "2m");
    CHECK(measure("en", "kilometer-per-hour", PrIntlUnitDisplay_Long, 50) == "50 kilometers per hour");
    CHECK(measure("en", "liter-per-kilometer", PrIntlUnitDisplay_Long, 2) == "2 liters per kilometer");
    CHECK(measure("en", "percent", PrIntlUnitDisplay_Short, 50) == "50%");
    CHECK(measure("de", "meter", PrIntlUnitDisplay_Long, 2) == "2 Meter");
    PrIntlMeasureUnit unit = {};
    CHECK(!prIntlMeasureUnitFromIdentifier("meter-per-furlong", &unit));
    CHECK(!prIntlMeasureUnitFromIdentifier("lightyear", &unit));
    CHECK(prIntlUnitFromName("mile-scandinavian") == PrIntlUnit_MileScandinavian);
    CHECK(prIntlUnitName(PrIntlUnit_FluidOunce) == "fluid-ounce");
}

TEST_CASE("a range shares what its ends write alike, and ends that format alike are one number, approximately" *
        intlNeeds("pt")) {
    PrIntlNumberFormatOptions options = prIntlNumberFormatOptionsDefault();
    PrIntlNumberFormat* plain = prIntlNumberFormatCreate(localeOf("en"), &options);
    String sources;
    CHECK(range(plain, 3, 5, &sources) == "3\u20135");
    CHECK(sources == "asb");
    CHECK(range(plain, 3, 3) == "~3");
    prIntlNumberFormatDestroy(plain);
    options.digits.maximumFractionDigits = 0;
    PrIntlCurrency dollars = {{'U', 'S', 'D'}, PrIntlCurrencyDisplay_Symbol, PrIntlCurrencySign_Standard};
    PrIntlNumberFormat* whole = prIntlNumberFormatCreateCurrency(localeOf("en"), &options, &dollars);
    CHECK(range(whole, 3, 5, &sources) == "$3 \u2013 $5");
    CHECK(sources == "aasbb");
    CHECK(range(whole, 2.9, 3.1) == "~$3");
    prIntlNumberFormatDestroy(whole);
    options = prIntlNumberFormatOptionsDefault();
    options.digits.minimumFractionDigits = 2;
    options.digits.maximumFractionDigits = 2;
    options.signDisplay = PrIntlSignDisplay_Always;
    PrIntlNumberFormat* signedDollars = prIntlNumberFormatCreateCurrency(localeOf("en"), &options, &dollars);
    CHECK(range(signedDollars, 2.9, 3.1) == "+$2.90\u20133.10");
    prIntlNumberFormatDestroy(signedDollars);
    options.signDisplay = PrIntlSignDisplay_Auto;
    PrIntlCurrency euros = {{'E', 'U', 'R'}, PrIntlCurrencyDisplay_Symbol, PrIntlCurrencySign_Standard};
    PrIntlNumberFormat* portugal = prIntlNumberFormatCreateCurrency(localeOf("pt-PT"), &options, &euros);
    CHECK(range(portugal, 3, 5) == "3,00 - 5,00\u00a0\u20ac");
    prIntlNumberFormatDestroy(portugal);
}

TEST_CASE("a double formats and selects as its exact value does, however its digits round" * intlNeeds("ar", "pl")) {
    // Doubles round by their shortest digits where those say how the exact value rounds, and by the exact digits
    // otherwise. Each value here is checked against the exact digits that prIntlNumberFromDouble gives.
    const double values[] = {
        // Decimals near the halfway points of their roundings: 1.0005 and 2.675 are just below them, 1.0015 and 0.0005
        // just above, and 8.345 and 1.005 below at two places.
        1.0005, 1.0015, 0.0005, 2.675, 8.345, 1.005, 0.1, 0.3,
        // Halves and eighths, which are on them.
        0.5, 2.5, 3.5, 0.125, 0.375, 1234.5, 99.5,
        // Integers past 2^53, whose units are wider than a place, and around 10^21, where shortest digits turn to
        // exponents.
        9007199254740994.0, 18014398509481988.0, 123456789012345680000.0, 1e21, 9.999999999999999e22,
        // The extremes of the exponent: the least subnormal and normal, and the greatest finite.
        5e-324, 2.2250738585072014e-308, 1.7976931348623157e308, 1e-7, 1e300,
    };
    Array<PrIntlNumberFormatOptions> options;
    for (PrIntlRoundingMode mode = PrIntlRoundingMode_Ceil; mode <= PrIntlRoundingMode_HalfEven; ++mode) {
        const uint8_t fractions[] = {0, 1, 3, 6};
        for (uint8_t fraction : fractions) {
            PrIntlNumberFormatOptions o = prIntlNumberFormatOptionsDefault();
            o.digits.roundingMode = mode;
            o.digits.minimumFractionDigits = 0;
            o.digits.maximumFractionDigits = fraction;
            options.push(o);
        }
        const uint8_t significants[] = {1, 2, 6, 17, 21};
        for (uint8_t significant : significants) {
            PrIntlNumberFormatOptions o = prIntlNumberFormatOptionsDefault();
            o.digits.roundingMode = mode;
            o.digits.roundingType = PrIntlRoundingType_SignificantDigits;
            o.digits.minimumSignificantDigits = 1;
            o.digits.maximumSignificantDigits = significant;
            options.push(o);
        }
        PrIntlNumberFormatOptions increment = prIntlNumberFormatOptionsDefault();
        increment.digits.roundingMode = mode;
        increment.digits.minimumFractionDigits = 2;
        increment.digits.maximumFractionDigits = 2;
        increment.digits.roundingIncrement = 25;
        options.push(increment);
        PrIntlNumberFormatOptions precision = prIntlNumberFormatOptionsDefault();
        precision.digits.roundingMode = mode;
        precision.digits.roundingType = PrIntlRoundingType_MorePrecision;
        precision.digits.maximumSignificantDigits = 2;
        options.push(precision);
        precision.digits.roundingType = PrIntlRoundingType_LessPrecision;
        options.push(precision);
    }
    PrIntlNumberFormatOptions percent = prIntlNumberFormatOptionsDefault();
    percent.style = PrIntlNumberStyle_Percent;
    percent.digits.maximumFractionDigits = 1;
    options.push(percent);
    options.push(compact(PrIntlCompactDisplay_Short));
    PrIntlNumberFormatOptions scientific = prIntlNumberFormatOptionsDefault();
    scientific.notation = PrIntlNotation_Scientific;
    options.push(scientific);
    PrIntlLocale english = localeOf("en");
    for (const PrIntlNumberFormatOptions& o : options) {
        PrIntlNumberFormat* format = prIntlNumberFormatCreate(english, &o);
        PrIntlPluralRules* rules = prIntlPluralRulesCreate(english, PrIntlPluralType_Cardinal, &o);
        PrIntlFormatted ofDouble = {};
        PrIntlFormatted ofExact = {};
        for (double magnitude : values) {
            const double signs[] = {magnitude, -magnitude};
            for (double value : signs) {
                prIntlFormattedClear(&ofDouble);
                prIntlFormattedClear(&ofExact);
                PrIntlNumber exact = prIntlNumberFromDouble(value);
                prIntlNumberFormatAppendDouble(format, value, &ofDouble);
                prIntlNumberFormatAppend(format, &exact, &ofExact);
                INFO(value, " mode ", int(o.digits.roundingMode), " type ", int(o.digits.roundingType));
                REQUIRE(String(prTextBufferView(&ofDouble.text)) == String(prTextBufferView(&ofExact.text)));
                REQUIRE(prIntlPluralRulesSelectDouble(rules, value) == prIntlPluralRulesSelect(rules, &exact));
                prIntlNumberReset(&exact);
            }
        }
        prIntlFormattedReset(&ofDouble);
        prIntlFormattedReset(&ofExact);
        prIntlPluralRulesDestroy(rules);
        prIntlNumberFormatDestroy(format);
    }
    // A unit's long name follows the number's plural category, which a double's rounding selects as well.
    const char* tags[] = {"ar", "en", "pl"};
    for (const char* tag : tags) {
        PrIntlMeasureUnit unit = {};
        REQUIRE(prIntlMeasureUnitFromIdentifier("meter", &unit));
        unit.display = PrIntlUnitDisplay_Long;
        PrIntlNumberFormatOptions o = prIntlNumberFormatOptionsDefault();
        PrIntlNumberFormat* format = prIntlNumberFormatCreateUnit(localeOf(tag), &o, &unit);
        PrIntlFormatted ofDouble = {};
        PrIntlFormatted ofExact = {};
        for (double value : values) {
            prIntlFormattedClear(&ofDouble);
            prIntlFormattedClear(&ofExact);
            PrIntlNumber exact = prIntlNumberFromDouble(value);
            prIntlNumberFormatAppendDouble(format, value, &ofDouble);
            prIntlNumberFormatAppend(format, &exact, &ofExact);
            INFO(tag, " ", value);
            REQUIRE(String(prTextBufferView(&ofDouble.text)) == String(prTextBufferView(&ofExact.text)));
            prIntlNumberReset(&exact);
        }
        prIntlFormattedReset(&ofDouble);
        prIntlFormattedReset(&ofExact);
        prIntlNumberFormatDestroy(format);
    }
}

TEST_CASE("plural rules read a rounded number's operands as its written digits give them" *
        intlNeeds("ar", "br", "fr", "lv", "pl", "ru", "sl")) {
    // The rules read the operands from the rounded decimal and the count of its fraction digits, where the text that
    // prIntlNumberRound writes gives them to prIntlPluralSelect: these locales' rules read i, v, w, f and t.
    const char* tags[] = {"ar", "br", "en", "fr", "lv", "pl", "ru", "sl"};
    const double values[] = {0, 1, 1.5, 2, 11, 21.25, 100, 101.05, 0.0001, 1.000001, 1234567.891, 1e19, 1.5e-7, 3.14159};
    for (const char* tag : tags) {
        for (uint8_t minimum = 0; minimum <= 3; ++minimum) {
            PrIntlNumberFormatOptions o = prIntlNumberFormatOptionsDefault();
            o.digits.minimumFractionDigits = minimum;
            o.digits.maximumFractionDigits = uint8_t(minimum + 3);
            for (PrIntlPluralType type = PrIntlPluralType_Cardinal; type <= PrIntlPluralType_Ordinal; ++type) {
                PrIntlPluralRules* rules = prIntlPluralRulesCreate(localeOf(tag), type, &o);
                for (double value : values) {
                    PrIntlNumber number = prIntlNumberFromDouble(value);
                    PrTextBuffer digits = {};
                    PrIntlNumber rounded = prIntlNumberRound(&number, &o.digits, &digits);
                    INFO(tag, " ", value, " minimum ", int(minimum), " type ", int(type));
                    PrIntlPluralCategory written = prIntlPluralSelect(localeOf(tag), type, prTextBufferView(&digits), 0);
                    CHECK(prIntlPluralRulesSelect(rules, &number) == written);
                    CHECK(prIntlPluralRulesSelectDouble(rules, value) == written);
                    prIntlNumberReset(&rounded);
                    prTextBufferReset(&digits);
                    prIntlNumberReset(&number);
                }
                prIntlPluralRulesDestroy(rules);
            }
        }
    }
}

TEST_CASE("a format reads a number as a person writes it in its locale, with its separators, signs and digits") {
    CHECK(parsed("en", "1,234.5") == 1234.5);
    CHECK(parsed("en", " -1234 ") == -1234);
    CHECK(parsed("en", "+.5") == 0.5);
    CHECK(parsed("en", "12-") == -12);
    CHECK(parsed("en", "\xe2\x88\x92" "3") == -3);
    // A German full stop groups, and a comma separates the fraction.
    CHECK(parsed("de", "1.234,5") == 1234.5);
    CHECK(parsed("de", "1.5") == 15);
    // A French group is a narrow no-break space, and a full stop separates the fraction as its comma does.
    CHECK(parsed("fr", "1\xe2\x80\xaf" "234,5") == 1234.5);
    CHECK(parsed("fr", "2.25") == 2.25);
    // Arabic digits, with the locale's decimal separator and its minus sign, which carries a mark of direction.
    CHECK(parsed("ar-EG", "\xd9\xa1\xd9\xa2\xd9\xab\xd9\xa5") == 12.5);
    CHECK(parsed("ar-EG", "\xd8\x9c-\xd9\xa3") == -3);
    // A percent is the fraction that it writes, with or without its sign.
    CHECK(parsed("en", "50%", PrIntlNumberStyle_Percent) == 0.5);
    CHECK(parsed("en", "12.5", PrIntlNumberStyle_Percent) == 0.125);

    // Text that is no number.
    CHECK(prF64IsNan(parsed("en", "")));
    CHECK(prF64IsNan(parsed("en", "-")));
    CHECK(prF64IsNan(parsed("en", "1.2.3")));
    CHECK(prF64IsNan(parsed("en", "--1")));
    CHECK(prF64IsNan(parsed("en", "1-2")));
    CHECK(prF64IsNan(parsed("en", "1.5,000")));
    CHECK(prF64IsNan(parsed("en", "12abc")));
    CHECK(prF64IsNan(parsed("en", "50%")));
}

TEST_CASE("a number converts to the nearest double") {
    PrIntlNumber number = prIntlNumberFromString("0.1");
    CHECK(prIntlNumberToDouble(&number) == 0.1);
    prIntlNumberReset(&number);
    number = prIntlNumberFromString("-2.5e-3");
    CHECK(prIntlNumberToDouble(&number) == -0.0025);
    prIntlNumberReset(&number);
    number = prIntlNumberFromString("Infinity");
    CHECK(prIntlNumberToDouble(&number) == kPrF64Infinity);
    prIntlNumberReset(&number);
    number = prIntlNumberFromString("0");
    CHECK(prIntlNumberToDouble(&number) == 0);
    prIntlNumberReset(&number);
}
