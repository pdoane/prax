// Number formats as lib/intl resolves them: a locale's data for a numbering system, and the patterns that a decimal, a
// percent, a currency or a unit is written in. The currency and unit formats (intl_currency.cpp, intl_unit.cpp) set
// what they write around the number.

#pragma once

#include "pr/intl.h"
#include "pr/intl_number.h"
#include "pr/intl_plural.h"
#include "pr/raw_string.h"

#include "intl/src/intl.h"
#include "intl/src/intl_decimal.h"
#include "intl/src/intl_number_data.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The layers of a formatted number's parts, from the outside in on each side of its digits.
constexpr uint32_t kIntlNumberLayerCount = 7;

// A resolved number format.
//
// A number is written in three layers around its digits, which a range shares where its ends write them alike. The
// inner layer is a compact notation's name or a scientific notation's exponent. The middle layer is `pattern`'s
// affixes: the sign, the percent sign and the currency. The outer layer is the pattern of the number's plural category
// that `outer` holds, "{0}" the number, such as a unit's pattern, whose words are parts of `outerKind`.
struct IntlNumberFormat {
    PrIntlLocale locale;
    PrIntlNumberFormatOptions options;
    PrNumberingSystem numbering;
    uint32_t minimumGrouping;
    const IntlNumberSymbols* symbols;
    const IntlNumberPatterns* patterns;
    const IntlNumberPattern* pattern;
    const IntlCompactSet* compact;          // the compact patterns of compact notation
    PrRawString currency;                   // the text that a currency token writes, null for none

    // Whether a no-break space sets a currency token apart from the number, where the currency's text next to the
    // number is no symbol and the locale has no pattern of its own for that (UTS #35, "Currencies", currencySpacing).
    bool spaceAfterCurrency;
    bool spaceBeforeCurrency;

    bool percent;                           // the number is a fraction that the format writes as a percent of it
    PrRawString outer[PrIntlPluralCategory_Count];
    PrIntlPartKind outerKind;

    // The buffers that formatting reuses from one number to the next: the rounding, and the layers of the parts.
    IntlRounder rounder;
    PrIntlFormatted layers[kIntlNumberLayerCount];
};

// Returns a text of the number data's strings.
PrStringView intlNumberText(IntlText text);

// Returns the index of a component of a data locale's numbers for a numbering system.
uint16_t intlNumberComponent(uint16_t locale, PrNumberingSystem numbering, IntlNumberComponent component);

// Returns the compact pattern of `magnitude` and `category`, or of Other where the category has none: of the greatest
// magnitude that the set has at or below `magnitude`. Returns null below the least.
const IntlCompactPattern* PR_NULLABLE intlCompactPattern(const IntlCompactSet& set, int32_t magnitude,
    PrIntlPluralCategory category);

// Resolves a format of decimals or percents. The caller resets it.
void intlNumberFormatInit(IntlNumberFormat* format, PrIntlLocale locale, const PrIntlNumberFormatOptions* options);

// Frees what a format holds.
void intlNumberFormatReset(IntlNumberFormat* format);

// Returns the power of ten that a number of `magnitude` is written with in the format's notation (ECMA-402
// #sec-computeexponentformagnitude), and the power that `x` is written with, for a number of that sign (ECMA-402
// #sec-computeexponent), which clears `*exact` where `x` is shortest digits whose rounding cannot say it
// (intlDecimalRoundChecked).
int32_t intlNumberFormatExponentForMagnitude(const IntlNumberFormat& format, int32_t magnitude);
int32_t intlNumberFormatExponent(const IntlNumberFormat& format, const IntlDigits& x, bool negative,
    IntlRounder* rounder, bool* exact);

// A number that a format writes: a number's digits, or a double's magnitude, which rounds by its shortest digits where
// those round as its exact value does.
struct IntlNumberSource {
    PrIntlNumberKind kind;
    bool negative;
    const PrIntlNumber* PR_NULLABLE number;   // the digits, or null for a double
    double magnitude;
};

// Returns the source of a number, and of a double.
IntlNumberSource intlNumberSourceOf(const PrIntlNumber& number);
IntlNumberSource intlNumberSourceOfDouble(double value);

// Returns the digits of a finite source: a number's, or a double's shortest digits if `shortest` and its exact digits
// otherwise, which the rounder holds (intlDigitsOfDouble).
IntlDigits intlNumberSourceDigits(const IntlNumberSource& number, bool shortest, IntlRounder* rounder);

// Appends a number formatted, and a range formatted (pr/intl_number.h).
void intlNumberFormatAppend(IntlNumberFormat& format, const IntlNumberSource& number, PrIntlFormatted* out);
void intlNumberFormatAppendRange(IntlNumberFormat& format, const PrIntlNumber& start, const PrIntlNumber& end,
    PrIntlFormatted* out);

} // namespace pr_impl

// A number format's handle.
struct PrIntlNumberFormat : pr_impl::IntlNumberFormat {};

PR_ASSUME_NONNULL_END
