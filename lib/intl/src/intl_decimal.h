// Decimals: the exact numbers that lib/intl formats, and their rounding as ECMA-402 rounds a mathematical value
// (ECMA-402 #sec-formatnumericstring).

#pragma once

#include "pr/float_convert.h"
#include "pr/intl_number.h"
#include "pr/raw_array.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A non-negative decimal whose digits another holds: the `count` digits at `data` × 10^`exponent`, ASCII with neither
// leading nor trailing zeros. No digits is zero.
//
// Shortest digits stand for a double's exact value, which they are not: they are the shortest decimal in the interval
// of the values that are nearest the double, and `finest` is the lowest power of ten whose unit is wider than that
// interval. A rounding of such digits reports whether it is the rounding of the exact value (intlDecimalRoundChecked).
struct IntlDigits {
    const char* PR_NULLABLE data;
    uint32_t count;
    int32_t exponent;
    bool shortest;
    int32_t finest;

    bool isZero() const { return count == 0; }
    // The power of ten of the first digit. The decimal is not zero.
    int32_t leading() const { return exponent + int32_t(count) - 1; }
    // Multiplies the decimal by 10^`power`.
    void scale(int32_t power) {
        exponent += power;
        finest += power;
    }
};

// A non-negative decimal: `digits` × 10^`exponent`, its digits ASCII with neither leading nor trailing zeros. No digits
// is zero.
struct IntlDecimal {
    RawArray<char> digits;
    int32_t exponent;

    void reset() { digits.reset(); }
    bool isZero() const { return digits.count == 0; }
    // The power of ten of the first digit. The decimal is not zero.
    int32_t leading() const { return exponent + int32_t(digits.count) - 1; }
    IntlDigits view() const { return IntlDigits{.data = digits.data, .count = digits.count, .exponent = exponent}; }
};

// Removes the decimal's leading and trailing zeros.
void intlDecimalNormalize(IntlDecimal* decimal);

// Returns the magnitude of a finite number, as digits that the number holds, and a decimal as a number with a sign.
IntlDigits intlDigitsOf(const PrIntlNumber& number);
PrIntlNumber intlDecimalNumber(const IntlDecimal& decimal, bool negative);

// A number rounded as ToRawPrecision or ToRawFixed rounds it: the number, its digits as text with `.` as the decimal
// separator, the number of its integer digits and of the digits after its separator, and the power of ten that it was
// rounded to.
struct IntlRounded {
    IntlDecimal value;
    RawArray<char> text;
    int32_t integerDigits;
    int32_t fractionDigits;
    int32_t magnitude;

    void reset() {
        value.reset();
        text.reset();
    }
};

// The storage that rounding reuses from one number to the next: the rounded number, the rounding that a rounding type
// of more or less precision weighs it against, the padded digits of a rounding to significant digits, and a double's
// shortest and exact digits. A rounder `withoutText` may leave the rounded number's text unwritten, for a caller that
// reads only its value and its counts of digits.
struct IntlRounder {
    IntlRounded result;
    IntlRounded other;
    RawArray<char> padded;
    char shortest[20];
    RawArray<char> exact;
    bool withoutText;

    void reset() {
        result.reset();
        other.reset();
        padded.reset();
        exact.reset();
    }
};

// Returns the magnitude of `x`, which are no shortest digits, rounded and padded as `options` say (ECMA-402
// #sec-formatnumericstring), for a number of that sign, which a directed rounding mode reads. The result is the
// rounder's, which the next rounding replaces.
const IntlRounded& intlDecimalRound(const IntlDigits& x, bool negative, const PrIntlDigitOptions& options, IntlRounder* rounder);

// Rounds `x` as intlDecimalRound does, into the rounder's result, and returns whether that is the rounding of the value
// that `x` stands for: always, unless `x` is shortest digits whose rounding cannot say.
bool intlDecimalRoundChecked(const IntlDigits& x, bool negative, const PrIntlDigitOptions& options, IntlRounder* rounder);

// Returns the digits of `magnitude`, a finite double that is not negative, as the rounder holds them: the shortest
// digits, whose rounding intlDecimalRoundChecked checks, or the exact digits if `exact`.
IntlDigits intlDigitsOfDouble(double magnitude, bool exact, IntlRounder* rounder);

// A double's magnitude rounded to fraction digits in integer arithmetic: `digits` × 10^`exponent`, with no trailing
// zeros in `digits`, and the number of fraction digits that its text writes.
struct IntlRoundedInteger {
    uint64_t digits;
    int32_t exponent;
    int32_t fractionDigits;
};

// Rounds `magnitude` × 10^`shift`, `magnitude` a finite double that is not negative, as its exact value rounds, by its
// shortest digits in integer arithmetic, and returns whether it could: where the options round to fraction digits with
// no increment, and where the shortest digits say how the exact value rounds, as roundAt decides. Otherwise the caller
// rounds the digits.
bool intlDecimalRoundInteger(double magnitude, int32_t shift, bool negative, const PrIntlDigitOptions& options,
    IntlRoundedInteger* out);

// Writes the text of a number rounded in integer arithmetic to `text`, as intlDecimalRound writes it with at least
// `minimumIntegers` integer digits.
void intlRoundedIntegerText(const IntlRoundedInteger& rounded, uint32_t minimumIntegers, RawArray<char>* text);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
