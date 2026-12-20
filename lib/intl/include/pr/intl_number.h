// Numbers formatted for a locale (ECMA-402 #numberformat-objects): exact decimals, rounded as ECMA-402's digit options
// say, and written with a locale's symbols, patterns and digits in standard, scientific, engineering or compact
// notation.
//
// ECMA-402 - https://tc39.es/ecma402/
// uts35 - https://www.unicode.org/reports/tr35/tr35-numbers.html

#pragma once

#include "pr/base.h"
#include "pr/intl.h"
#include "pr/locale_preferences.h"
#include "pr/raw_string.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Numbers

// What a number is: a finite decimal, an infinity or not a number.
enum {
    PrIntlNumberKind_Finite,
    PrIntlNumberKind_Infinity,
    PrIntlNumberKind_Nan,
};
typedef uint8_t PrIntlNumberKind;

// A number exactly as given (ECMA-402 #intl-mathematical-value): a finite number's magnitude is `digits` ×
// 10^`exponent`. The digits are ASCII, with neither leading nor trailing zeros, and none for zero. A negative zero is
// negative. Zero is positive zero. The number owns its digits.
typedef struct PrIntlNumber {
    PrRawString digits;
    int32_t exponent;
    PrIntlNumberKind kind;
    bool negative;
} PrIntlNumber;

// Returns the exact value of `value`: every digit of its binary fraction's decimal expansion.
PrIntlNumber prIntlNumberFromDouble(double value);

// Returns the value that `text` denotes as ECMAScript's StringNumericLiteral (ECMA-262
// #sec-tonumber-applied-to-the-string-type), with all of its digits rather than the nearest double (ECMA-402
// #sec-tointlmathematicalvalue): a decimal with an optional sign and exponent, a binary, octal or hexadecimal integer,
// or Infinity, between white space and line terminators. Empty text is zero. Any other text is not a number.
PrIntlNumber prIntlNumberFromString(PrStringView text);

// Frees the number's digits, and makes it zero.
void prIntlNumberReset(PrIntlNumber* number);

// Returns the double nearest `number`.
double prIntlNumberToDouble(const PrIntlNumber* number);

// ---------------------------------------------------------------------------------------------------------------------
// Digit options (ECMA-402 #sec-setnfdigitoptions)

// Which digits a number is rounded to: its fraction digits, its significant digits, or whichever of the two keeps more,
// or less, precision.
enum {
    PrIntlRoundingType_FractionDigits,
    PrIntlRoundingType_SignificantDigits,
    PrIntlRoundingType_MorePrecision,
    PrIntlRoundingType_LessPrecision,
};
typedef uint8_t PrIntlRoundingType;

// How a number is rounded to the digits that it keeps (ECMA-402 #sec-intl.numberformat-internal-slots).
enum {
    PrIntlRoundingMode_Ceil,
    PrIntlRoundingMode_Floor,
    PrIntlRoundingMode_Expand,
    PrIntlRoundingMode_Trunc,
    PrIntlRoundingMode_HalfCeil,
    PrIntlRoundingMode_HalfFloor,
    PrIntlRoundingMode_HalfExpand,
    PrIntlRoundingMode_HalfTrunc,
    PrIntlRoundingMode_HalfEven,
};
typedef uint8_t PrIntlRoundingMode;

// Whether a number that rounds to an integer keeps the fraction digits that the least of them pads it with.
enum {
    PrIntlTrailingZeroDisplay_Auto,
    PrIntlTrailingZeroDisplay_StripIfInteger,
};
typedef uint8_t PrIntlTrailingZeroDisplay;

// How a number is rounded and padded. A number keeps at least `minimumIntegerDigits` before its decimal separator, and
// the fraction or significant digits that `roundingType` chooses within their bounds. `roundingIncrement` rounds to a
// multiple of itself in the last fraction digit, and is 1 unless the rounding type is FractionDigits and the fraction
// digits are fixed.
typedef struct PrIntlDigitOptions {
    uint8_t minimumIntegerDigits;       // 1 through 21
    uint8_t minimumFractionDigits;      // 0 through 100
    uint8_t maximumFractionDigits;
    uint8_t minimumSignificantDigits;   // 1 through 21
    uint8_t maximumSignificantDigits;
    PrIntlRoundingType roundingType;
    PrIntlRoundingMode roundingMode;
    PrIntlTrailingZeroDisplay trailingZeroDisplay;
    uint16_t roundingIncrement;         // 1, 2, 5, 10, 20, 25, 50, 100, 200, 250, 500, 1000, 2000, 2500 or 5000
} PrIntlDigitOptions;

// Returns the options of a decimal in standard notation: 0 through 3 fraction digits, rounded half away from zero.
PrIntlDigitOptions prIntlDigitOptionsDefault(void);

// Appends the magnitude of `number`, a finite number, rounded and padded as `options` say, to `out` as ASCII digits
// with `.` as its decimal separator, such as `001.50` (ECMA-402 #sec-formatnumericstring). The number's sign chooses
// the direction of a directed rounding mode. Returns the number rounded, with the number's sign, which the caller
// resets.
PrIntlNumber prIntlNumberRound(const PrIntlNumber* number, const PrIntlDigitOptions* options, PrTextBuffer* out);

// ---------------------------------------------------------------------------------------------------------------------
// Number formats

// What a number is formatted as: a decimal, or a percent of it. A currency and a unit are formats of their own
// (pr/intl_currency.h, pr/intl_unit.h).
enum {
    PrIntlNumberStyle_Decimal,
    PrIntlNumberStyle_Percent,
};
typedef uint8_t PrIntlNumberStyle;

// How a number's magnitude is written: whole, with an exponent of any power of ten or of a multiple of 3, or with the
// locale's word or abbreviation for its power of ten.
enum {
    PrIntlNotation_Standard,
    PrIntlNotation_Scientific,
    PrIntlNotation_Engineering,
    PrIntlNotation_Compact,
};
typedef uint8_t PrIntlNotation;

// The length of a compact notation's name of a power of ten, as "K" or "thousand".
enum {
    PrIntlCompactDisplay_Short,
    PrIntlCompactDisplay_Long,
};
typedef uint8_t PrIntlCompactDisplay;

// Which numbers are written with a sign (ECMA-402 #sec-getnumberformatpattern). Auto signs negative numbers, negative
// zero among them. Always signs every number, ExceptZero every number but zero, and Negative every negative number but
// negative zero.
enum {
    PrIntlSignDisplay_Auto,
    PrIntlSignDisplay_Never,
    PrIntlSignDisplay_Always,
    PrIntlSignDisplay_ExceptZero,
    PrIntlSignDisplay_Negative,
};
typedef uint8_t PrIntlSignDisplay;

// When the integer digits are grouped: as the locale groups them, which needs as many digits before the first separator
// as its minimum grouping digits say; always; only with at least two digits before the first separator; or never.
enum {
    PrIntlGrouping_Auto,
    PrIntlGrouping_Always,
    PrIntlGrouping_Min2,
    PrIntlGrouping_Never,
};
typedef uint8_t PrIntlGrouping;

// How numbers are formatted, with every option resolved (ECMA-402 #sec-initializenumberformat).
typedef struct PrIntlNumberFormatOptions {
    PrIntlDigitOptions digits;
    PrNumberingSystem numbering;        // the digits to write, or None for the locale's own
    PrIntlNumberStyle style;
    PrIntlNotation notation;
    PrIntlCompactDisplay compactDisplay;
    PrIntlSignDisplay signDisplay;
    PrIntlGrouping grouping;
} PrIntlNumberFormatOptions;

// Returns the options of a decimal in standard notation, in the locale's numbering system, grouped as the locale groups
// it.
PrIntlNumberFormatOptions prIntlNumberFormatOptionsDefault(void);

// Returns true if `numbering` writes numbers with ten decimal digits of its own, which a format can write.
bool prIntlNumberingSystemIsNumeric(PrNumberingSystem numbering);

// Returns the numbering system that a format of `locale` writes its digits in: `numbering` if it has decimal digits of
// its own (ECMA-402 #table-numbering-system-digits), or else the locale's default.
PrNumberingSystem prIntlNumberingSystem(PrIntlLocale locale, PrNumberingSystem numbering);

// Returns the power of ten that a number of `magnitude`, the power of its first digit, is written with in a notation
// (ECMA-402 #sec-computeexponentformagnitude): the magnitude for scientific notation, the multiple of 3 below it for
// engineering, the exponent of the locale's compact pattern for compact notation, and zero for standard notation.
int32_t prIntlNumberExponentForMagnitude(PrIntlLocale locale, const PrIntlNumberFormatOptions* options,
    int32_t magnitude);

// Returns the power of ten that `number`, a finite number, is written with (ECMA-402 #sec-computeexponent), which
// accounts for a rounding that carries it to the next magnitude.
int32_t prIntlNumberExponent(PrIntlLocale locale, const PrIntlNumberFormatOptions* options, const PrIntlNumber* number);

// A number format: a locale and options, with the locale data that they choose resolved, for a decimal or a percent, a
// currency (pr/intl_currency.h) or a unit (pr/intl_unit.h), and the buffers that its formatting reuses. Its options are
// fixed when it is created, and one thread formats with it at a time.
typedef struct PrIntlNumberFormat PrIntlNumberFormat;

// Creates a format of decimals or percents, as `options` choose.
PrIntlNumberFormat* prIntlNumberFormatCreate(PrIntlLocale locale, const PrIntlNumberFormatOptions* options);

// Destroys a format.
void prIntlNumberFormatDestroy(PrIntlNumberFormat* PR_NULLABLE format);

// Returns the locale and the options of a format.
PrIntlLocale prIntlNumberFormatLocale(const PrIntlNumberFormat* format);
const PrIntlNumberFormatOptions* prIntlNumberFormatOptions(const PrIntlNumberFormat* format);

// Appends `number` formatted to `out` (ECMA-402 #sec-partitionnumberpattern).
void prIntlNumberFormatAppend(PrIntlNumberFormat* format, const PrIntlNumber* number, PrIntlFormatted* out);

// Appends `value` as prIntlNumberFormatAppend appends the number of its exact value, prIntlNumberFromDouble's.
void prIntlNumberFormatAppendDouble(PrIntlNumberFormat* format, double value, PrIntlFormatted* out);

// Reads `text` as a number that a person writes for a format of decimals or percents, in standard notation, and writes
// it to `out`, in place of what it held. The text is the number's digits, in the format's numbering system or ASCII,
// with its decimal separator, or a full stop where the locale's separators are others, its group separators among the
// integer digits, which the read skips, a minus or a plus sign, the locale's or ASCII, before or after the digits, and
// a percent format's percent sign, between white space and marks of direction anywhere. A percent format's number is
// the fraction that the text writes the percent of, with or without its sign. Returns false, leaving `out` as it was,
// for text that is no such number.
bool prIntlNumberFormatParse(const PrIntlNumberFormat* format, PrStringView text, PrIntlNumber* out);

// Appends the range from `start` to `end`, numbers that are not NaN, formatted to `out` (ECMA-402
// #sec-partitionnumberrangepattern), each part with the end of the range that it belongs to, or Shared. Two ends that
// format alike are one number, approximately. The ends share what they would repeat outside their numbers: an outer
// pattern, such as a unit's, that they write alike, and then the affixes of their pattern, such as a sign and a
// currency, where those are more than one character.
void prIntlNumberFormatAppendRange(PrIntlNumberFormat* format, const PrIntlNumber* start,
    const PrIntlNumber* end, PrIntlFormatted* out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
