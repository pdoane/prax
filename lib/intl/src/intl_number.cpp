// Numbers, and their rounding and exponents. A number is an exact decimal of any length (intl/src/intl_decimal.h).
//
// ECMA-402 - https://tc39.es/ecma402/

#include "pr/intl_number.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/assert.h"
#include "pr/float.h"
#include "pr/float_convert.h"
#include "pr/integer.h"
#include "pr/min_max.h"
#include "pr/string_ops.h"
#include "pr/utf8.h"

#include "intl/src/intl_decimal.h"
#include "intl/src/intl_number_format.h"

namespace pr_impl {

namespace {

// Returns the size of the white space or line terminator at the start of `text`, or zero (ECMA-262
// #prod-StrWhiteSpaceChar).
size_t whiteSpaceAt(PrStringView text) {
    if (text.size == 0)
        return 0;
    char c = text.data[0];
    if (c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r')
        return 1;
    uint32_t codePoint = 0;
    size_t size = prWtf8Decode(text, 0, &codePoint);
    if (size == 0)
        return 0;
    bool space = codePoint == 0xa0 || codePoint == 0xfeff || codePoint == 0x1680 ||
        (codePoint >= 0x2000 && codePoint <= 0x200a) || codePoint == 0x2028 || codePoint == 0x2029 ||
        codePoint == 0x202f || codePoint == 0x205f || codePoint == 0x3000;
    return space ? size : 0;
}

// The greatest power of ten of a literal's first digit, and the least, which those beyond saturate to, so that a
// number's digits are written in bounded memory.
constexpr int64_t kMaxExponent = 100000;

// Parses an integer of base 2, 8 or 16 into `out`. Returns false if `text` has a digit that is not of the base, or
// none.
bool parseRadix(PrStringView text, uint32_t base, IntlDecimal* out) {
    if (text.size == 0)
        return false;
    for (char c : text) {
        uint32_t digit = prAsciiIsDigit(c) ? uint32_t(c - '0') : prAsciiIsLetter(c) ? uint32_t(prAsciiLower(c) - 'a') + 10 : 99;
        if (digit >= base)
            return false;
        // The digits times the base, plus the digit.
        uint32_t carry = digit;
        for (uint32_t i = out->digits.count; i > 0; --i) {
            uint32_t product = uint32_t(out->digits.data[i - 1] - '0') * base + carry;
            out->digits.data[i - 1] = char('0' + product % 10);
            carry = product / 10;
        }
        while (carry > 0) {
            out->digits.insert(0, char('0' + carry % 10));
            carry /= 10;
        }
    }
    intlDecimalNormalize(out);
    return true;
}

// Parses an unsigned decimal literal (ECMA-262 #prod-StrUnsignedDecimalLiteral) into `out`. Returns false if `text` is
// not one.
bool parseDecimal(PrStringView text, IntlDecimal* out) {
    size_t at = 0;
    size_t integerDigits = 0;
    size_t fractionDigits = 0;
    while (at < text.size && prAsciiIsDigit(text.data[at])) {
        out->digits.push(text.data[at++]);
        ++integerDigits;
    }
    if (at < text.size && text.data[at] == '.') {
        ++at;
        while (at < text.size && prAsciiIsDigit(text.data[at])) {
            out->digits.push(text.data[at++]);
            ++fractionDigits;
        }
    }
    if (integerDigits + fractionDigits == 0)
        return false;
    int64_t exponent = -int64_t(fractionDigits);
    if (at < text.size && (text.data[at] == 'e' || text.data[at] == 'E')) {
        ++at;
        bool negative = false;
        if (at < text.size && (text.data[at] == '+' || text.data[at] == '-'))
            negative = text.data[at++] == '-';
        size_t first = at;
        int64_t value = 0;
        while (at < text.size && prAsciiIsDigit(text.data[at])) {
            value = min(value * 10 + (text.data[at] - '0'), kMaxExponent);
            ++at;
        }
        if (at == first)
            return false;
        exponent += negative ? -value : value;
    }
    if (at != text.size)
        return false;
    // The bound is on the power of ten of the first digit that is not zero, so a value within it keeps its digits'
    // places however many of them the literal writes.
    out->exponent = 0;
    intlDecimalNormalize(out);
    if (out->isZero())
        return true;
    exponent += out->exponent;
    int64_t leading = exponent + int64_t(out->digits.count) - 1;
    out->exponent = int32_t(exponent - leading + clamp(leading, -kMaxExponent, kMaxExponent));
    return true;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrIntlNumber prIntlNumberFromDouble(double value) {
    PrIntlNumber out = {};
    out.negative = prF64SignBit(value);
    if (prF64IsNan(value)) {
        out.kind = PrIntlNumberKind_Nan;
        out.negative = false;
        return out;
    }
    if (!prF64IsFinite(value)) {
        out.kind = PrIntlNumberKind_Infinity;
        return out;
    }
    if (value == 0)
        return out;
    // The exact digits have neither leading nor trailing zeros, as a decimal's do.
    char digits[kPrF64MaxExactDigits + 1];
    PrF64Digits written = prF64ExactDigits(value, digits, sizeof(digits));
    out.digits = prRawStringCopy(PrStringView{digits, written.count});
    out.exponent = written.exponent - int32_t(written.count);
    return out;
}

PrIntlNumber prIntlNumberFromString(PrStringView text) {
    while (size_t size = whiteSpaceAt(text))
        text = prStringFrom(text, size);
    while (text.size > 0) {
        size_t end = text.size;
        size_t last = 0;
        // The white space at the end, one code point at a time from the last UTF-8 lead byte.
        for (size_t i = end; i > 0; --i) {
            if ((uint8_t(text.data[i - 1]) & 0xc0) != 0x80) {
                last = i - 1;
                break;
            }
        }
        size_t size = whiteSpaceAt(prStringFrom(text, last));
        if (size == 0 || last + size != end)
            break;
        text = prStringSlice(text, 0, last);
    }
    PrIntlNumber out = {};
    if (text.size == 0)
        return out;
    IntlDecimal decimal = {};
    bool ok = false;
    if (text.size > 2 && text.data[0] == '0' && (prAsciiLower(text.data[1]) == 'x' || prAsciiLower(text.data[1]) == 'o' ||
            prAsciiLower(text.data[1]) == 'b')) {
        char kind = prAsciiLower(text.data[1]);
        ok = parseRadix(prStringFrom(text, 2), kind == 'x' ? 16 : kind == 'o' ? 8 : 2, &decimal);
    } else {
        bool negative = text.data[0] == '-';
        PrStringView rest = text.data[0] == '-' || text.data[0] == '+' ? prStringFrom(text, 1) : text;
        if (rest == "Infinity") {
            decimal.reset();
            out.kind = PrIntlNumberKind_Infinity;
            out.negative = negative;
            return out;
        }
        ok = parseDecimal(rest, &decimal);
        out.negative = negative;
    }
    if (!ok) {
        decimal.reset();
        out = {};
        out.kind = PrIntlNumberKind_Nan;
        return out;
    }
    PrIntlNumber number = intlDecimalNumber(decimal, out.negative);
    decimal.reset();
    return number;
}

void prIntlNumberReset(PrIntlNumber* number) {
    prRawStringReset(&number->digits);
    *number = {};
}

PrIntlDigitOptions prIntlDigitOptionsDefault(void) {
    return PrIntlDigitOptions{
        .minimumIntegerDigits = 1,
        .minimumFractionDigits = 0,
        .maximumFractionDigits = 3,
        .minimumSignificantDigits = 1,
        .maximumSignificantDigits = 21,
        .roundingType = PrIntlRoundingType_FractionDigits,
        .roundingMode = PrIntlRoundingMode_HalfExpand,
        .trailingZeroDisplay = PrIntlTrailingZeroDisplay_Auto,
        .roundingIncrement = 1,
    };
}

PrIntlNumber prIntlNumberRound(const PrIntlNumber* number, const PrIntlDigitOptions* options, PrTextBuffer* out) {
    PR_ASSERT(number->kind == PrIntlNumberKind_Finite);
    IntlRounder rounder = {};
    const IntlRounded& result = intlDecimalRound(intlDigitsOf(*number), number->negative, *options, &rounder);
    prTextBufferAppend(out, PrStringView{result.text.data, result.text.count});
    PrIntlNumber rounded = intlDecimalNumber(result.value, number->negative);
    rounder.reset();
    return rounded;
}

PrIntlNumberFormatOptions prIntlNumberFormatOptionsDefault(void) {
    return PrIntlNumberFormatOptions{.digits = prIntlDigitOptionsDefault()};
}

bool prIntlNumberingSystemIsNumeric(PrNumberingSystem numbering) {
    return numbering < kIntlNumberingSystemCount && kIntlNumberingDigits[numbering][0] != 0;
}

PrNumberingSystem prIntlNumberingSystem(PrIntlLocale locale, PrNumberingSystem numbering) {
    if (prIntlNumberingSystemIsNumeric(numbering))
        return numbering;
    return kIntlNumberLocales[intlDataLocale(locale)].numbering;
}

int32_t prIntlNumberExponentForMagnitude(PrIntlLocale locale, const PrIntlNumberFormatOptions* options,
        int32_t magnitude) {
    IntlNumberFormat format = {};
    intlNumberFormatInit(&format, locale, options);
    int32_t exponent = intlNumberFormatExponentForMagnitude(format, magnitude);
    intlNumberFormatReset(&format);
    return exponent;
}

int32_t prIntlNumberExponent(PrIntlLocale locale, const PrIntlNumberFormatOptions* options, const PrIntlNumber* number) {
    PR_ASSERT(number->kind == PrIntlNumberKind_Finite);
    IntlNumberFormat format = {};
    intlNumberFormatInit(&format, locale, options);
    IntlRounder rounder = {};
    bool exact = true;
    int32_t exponent = intlNumberFormatExponent(format, intlDigitsOf(*number), number->negative, &rounder, &exact);
    rounder.reset();
    intlNumberFormatReset(&format);
    return exponent;
}

PrIntlNumberFormat* prIntlNumberFormatCreate(PrIntlLocale locale, const PrIntlNumberFormatOptions* options) {
    PrIntlNumberFormat* format = allocZeroed<PrIntlNumberFormat>();
    intlNumberFormatInit(format, locale, options);
    return format;
}

void prIntlNumberFormatDestroy(PrIntlNumberFormat* PR_NULLABLE format) {
    if (format == nullptr)
        return;
    intlNumberFormatReset(format);
    prMemoryFree(format);
}

PrIntlLocale prIntlNumberFormatLocale(const PrIntlNumberFormat* format) {
    return format->locale;
}

const PrIntlNumberFormatOptions* prIntlNumberFormatOptions(const PrIntlNumberFormat* format) {
    return &format->options;
}

void prIntlNumberFormatAppend(PrIntlNumberFormat* format, const PrIntlNumber* number, PrIntlFormatted* out) {
    intlNumberFormatAppend(*format, intlNumberSourceOf(*number), out);
}

void prIntlNumberFormatAppendDouble(PrIntlNumberFormat* format, double value, PrIntlFormatted* out) {
    intlNumberFormatAppend(*format, intlNumberSourceOfDouble(value), out);
}

void prIntlNumberFormatAppendRange(PrIntlNumberFormat* format, const PrIntlNumber* start,
        const PrIntlNumber* end, PrIntlFormatted* out) {
    PR_ASSERT(start->kind != PrIntlNumberKind_Nan && end->kind != PrIntlNumberKind_Nan);
    intlNumberFormatAppendRange(*format, *start, *end, out);
}
