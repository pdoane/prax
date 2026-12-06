// Decimals, and their rounding. A number rounds on its digits, so that it rounds as ECMA-402's mathematical value does
// rather than as a double.
//
// ECMA-402 - https://tc39.es/ecma402/

#include "intl/src/intl_decimal.h"

#include "pr/assert.h"
#include "pr/bit_cast.h"
#include "pr/float.h"
#include "pr/integer.h"

namespace pr_impl {

namespace {

// Returns the remainder of the integer whose digits are `digits` divided by `divisor`.
uint32_t remainder(Span<const char> digits, uint32_t divisor) {
    uint64_t r = 0;
    for (char d : digits)
        r = (r * 10 + uint64_t(d - '0')) % divisor;
    return uint32_t(r);
}

// Adds `value` to the integer whose digits are `digits`, which grows by a digit where the sum carries past them.
void addSmall(RawArray<char>* digits, uint32_t value) {
    uint64_t carry = value;
    for (uint32_t i = digits->count; i > 0 && carry > 0; --i) {
        uint64_t sum = uint64_t(digits->data[i - 1] - '0') + carry;
        digits->data[i - 1] = char('0' + sum % 10);
        carry = sum / 10;
    }
    while (carry > 0) {
        digits->insert(0, char('0' + carry % 10));
        carry /= 10;
    }
}

// Subtracts `value`, which is no more than the integer, from the integer whose digits are `digits`.
void subtractSmall(RawArray<char>* digits, uint32_t value) {
    int64_t borrow = value;
    for (uint32_t i = digits->count; i > 0 && borrow > 0; --i) {
        int64_t d = int64_t(digits->data[i - 1] - '0') - borrow % 10;
        borrow /= 10;
        if (d < 0) {
            d += 10;
            ++borrow;
        }
        digits->data[i - 1] = char('0' + d);
    }
}

// The rounding modes as they apply to a magnitude (ECMA-402 #sec-getunsignedroundingmode).
enum {
    UnsignedRounding_Infinity,
    UnsignedRounding_Zero,
    UnsignedRounding_HalfInfinity,
    UnsignedRounding_HalfZero,
    UnsignedRounding_HalfEven,
};
typedef uint8_t UnsignedRounding;

UnsignedRounding unsignedRounding(PrIntlRoundingMode mode, bool negative) {
    switch (mode) {
        case PrIntlRoundingMode_Ceil: return negative ? UnsignedRounding_Zero : UnsignedRounding_Infinity;
        case PrIntlRoundingMode_Floor: return negative ? UnsignedRounding_Infinity : UnsignedRounding_Zero;
        case PrIntlRoundingMode_Expand: return UnsignedRounding_Infinity;
        case PrIntlRoundingMode_Trunc: return UnsignedRounding_Zero;
        case PrIntlRoundingMode_HalfCeil: return negative ? UnsignedRounding_HalfZero : UnsignedRounding_HalfInfinity;
        case PrIntlRoundingMode_HalfFloor: return negative ? UnsignedRounding_HalfInfinity : UnsignedRounding_HalfZero;
        case PrIntlRoundingMode_HalfTrunc: return UnsignedRounding_HalfZero;
        case PrIntlRoundingMode_HalfEven: return UnsignedRounding_HalfEven;
        default: return UnsignedRounding_HalfInfinity;
    }
}

// How a value lies between the multiples of an increment below and above it.
enum {
    Between_Exact,
    Between_Below,      // nearer the lower
    Between_Half,
    Between_Above,      // nearer the upper
};
typedef uint8_t Between;

// The powers of ten below 2^64.
constexpr uint64_t kPowersOfTen[20] = {
    1ull, 10ull, 100ull, 1000ull, 10000ull, 100000ull, 1000000ull, 10000000ull,
    100000000ull, 1000000000ull, 10000000000ull, 100000000000ull, 1000000000000ull, 10000000000000ull,
    100000000000000ull, 1000000000000000ull, 10000000000000000ull, 100000000000000000ull, 1000000000000000000ull,
    10000000000000000000ull,
};

// Returns the lowest power of ten whose unit is wider than the interval of the values nearest `magnitude`, a finite
// double: that interval is at most its unit in the last place wide, 2^ulp, that of its biased exponent, the subnormals'
// being the least normal one's. The power of ten above it is ten to the floor of ulp × log10(2), plus one, which 78913
// / 2^18 gives for any double's exponent.
int32_t finestPlace(double magnitude) {
    int32_t biased = int32_t(bitCast<uint64_t>(magnitude) >> 52);
    int32_t ulp = (biased != 0 ? biased : 1) - 1075;
    return (ulp * 78913 >> 18) + 1;
}

// Sets `out` to `x` rounded to a multiple of `increment` × 10^`place` (ECMA-402 #sec-applyunsignedroundingmode), and
// returns whether that is the rounding of the value that `x` stands for: always, unless `x` is shortest digits.
//
// Shortest digits round as the exact value does in a rounding to the nearest multiple, unless they are halfway between
// two, or a multiple themselves while the place is finer than `finest`. A halfway point between the multiples has no
// more digits than the place below `place`, and one with fewer digits than the shortest digits is not in the double's
// interval, since those would then not be the shortest, nor between them and the exact value with as many, since they
// would then not be the nearest. A directed rounding reads which side of the exact value the digits are, and so only
// the exact digits round as it does.
bool roundAt(const IntlDigits& x, int32_t place, uint32_t increment, UnsignedRounding rounding, IntlDecimal* out) {
    out->digits.count = 0;
    out->exponent = place;
    if (x.isZero())
        return true;
    // The digits of x at and above the place are the integer `kept`, and those below are the fraction of it that the
    // rounding weighs: how it compares with one half, and whether it is zero.
    int64_t keep = int64_t(x.leading()) - place + 1;
    Between fraction = Between_Exact;
    if (keep >= int64_t(x.count)) {
        out->digits.append(x.data, x.count);
        out->digits.resize(uint32_t(keep));
        for (uint32_t i = x.count; i < uint32_t(keep); ++i)
            out->digits.data[i] = '0';
    } else {
        uint32_t kept = keep > 0 ? uint32_t(keep) : 0;
        out->digits.append(x.data, kept);
        // The first digit below the place, which is a zero that the digits do not hold if they begin further below.
        char first = keep >= 0 ? x.data[kept] : '0';
        bool rest = keep < 0 || kept + 1 < x.count;
        if (first < '5')
            fraction = Between_Below;
        else if (first > '5' || rest)
            fraction = Between_Above;
        else
            fraction = Between_Half;
    }
    uint32_t q = increment > 1 ? remainder(out->digits.span(), increment) : 0;
    // Where the value lies between the multiples, as the remainder and the fraction together give it: twice their sum
    // is in [2q, 2q + 2), against the increment.
    Between where = fraction;
    if (increment > 1 && !(q == 0 && fraction == Between_Exact)) {
        uint32_t twice = 2 * q;
        if (twice > increment)
            where = Between_Above;
        else if (twice == increment)
            where = fraction == Between_Exact ? Between_Half : Between_Above;
        else if (twice + 1 == increment)
            where = fraction == Between_Exact || fraction == Between_Below ? Between_Below : fraction;
        else
            where = Between_Below;
    }
    bool exact = !x.shortest ||
        (rounding != UnsignedRounding_Zero && rounding != UnsignedRounding_Infinity && where != Between_Half &&
            (fraction != Between_Exact || place >= x.finest));
    if (where == Between_Exact) {
        intlDecimalNormalize(out);
        return exact;
    }
    bool up = false;
    switch (rounding) {
        case UnsignedRounding_Zero: up = false; break;
        case UnsignedRounding_Infinity: up = true; break;
        default:
            if (where != Between_Half)
                up = where == Between_Above;
            else if (rounding == UnsignedRounding_HalfZero)
                up = false;
            else if (rounding == UnsignedRounding_HalfInfinity)
                up = true;
            else
                up = remainder(out->digits.span(), 2 * increment) >= increment;
            break;
    }
    if (q > 0)
        subtractSmall(&out->digits, q);
    if (up)
        addSmall(&out->digits, increment);
    intlDecimalNormalize(out);
    return exact;
}

void appendZeros(RawArray<char>* text, int64_t count) {
    for (int64_t i = 0; i < count; ++i)
        text->push('0');
}

// Removes up to `cut` trailing zeros of a fraction, and then a decimal separator that ends the text.
void cutZeros(RawArray<char>* text, int32_t cut) {
    if (text->find('.') == kArrayMissing)
        return;
    while (cut > 0 && text->last() == '0') {
        text->pop();
        --cut;
    }
    if (text->last() == '.')
        text->pop();
}

// ECMA-402 #sec-torawprecision, into `out`, with `n` for the digits that it pads. Returns whether the rounding is that
// of the value that `x` stands for, as roundAt does. Shortest digits that are a power of ten may stand for a value
// below it, whose first digit is a place lower, and so they do not say where the significant digits begin.
bool toRawPrecision(const IntlDigits& x, uint32_t minimum, uint32_t maximum, UnsignedRounding rounding,
        IntlRounded* out, RawArray<char>* n) {
    int32_t p = int32_t(maximum);
    int32_t e = 0;
    bool exact = true;
    n->count = 0;
    out->text.count = 0;
    if (x.isZero()) {
        out->value.digits.count = 0;
        out->value.exponent = 0;
        appendZeros(n, p);
    } else {
        e = x.leading();
        exact = roundAt(x, e - p + 1, 1, rounding, &out->value) && !(x.shortest && x.count == 1 && x.data[0] == '1');
        if (!out->value.isZero() && out->value.leading() > e)
            e = out->value.leading();
        n->append(out->value.digits.data, out->value.digits.count);
        appendZeros(n, p - int32_t(n->count));
    }
    if (e >= p - 1) {
        out->text.append(n->data, n->count);
        appendZeros(&out->text, e - p + 1);
        out->integerDigits = e + 1;
    } else if (e >= 0) {
        out->text.append(n->data, uint32_t(e + 1));
        out->text.push('.');
        out->text.append(n->data + e + 1, n->count - uint32_t(e + 1));
        out->integerDigits = e + 1;
    } else {
        out->text.push('0');
        out->text.push('.');
        appendZeros(&out->text, -(e + 1));
        out->text.append(n->data, n->count);
        out->integerDigits = 1;
    }
    if (maximum > minimum)
        cutZeros(&out->text, int32_t(maximum - minimum));
    uint32_t point = out->text.find('.');
    out->fractionDigits = point != kArrayMissing ? int32_t(out->text.count - point - 1) : 0;
    out->magnitude = e - p + 1;
    return exact;
}

// ECMA-402 #sec-torawfixed, into `out`. Returns whether the rounding is that of the value that `x` stands for, as
// roundAt does.
//
// The text is written in order. The rounded value has no trailing zeros, so of the `maximum` fraction digits that
// ToRawFixed writes, those past the value's own are zeros, which it cuts down to `minimum`: the text has the larger of
// the value's fraction digits and `minimum`.
bool toRawFixed(const IntlDigits& x, uint32_t minimum, uint32_t maximum, uint32_t increment,
        UnsignedRounding rounding, IntlRounded* out, bool withoutText) {
    int32_t f = int32_t(maximum);
    bool exact = roundAt(x, -f, increment, rounding, &out->value);
    const IntlDecimal& value = out->value;
    int32_t count = int32_t(value.digits.count);
    // The digit of the value at 10^power, a zero outside its digits.
    auto digitAt = [&](int32_t power) {
        int32_t i = value.exponent + count - 1 - power;
        return i >= 0 && i < count ? value.digits.data[i] : '0';
    };
    int32_t integers = value.isZero() ? 0 : value.leading() + 1;
    int32_t fraction = value.isZero() || value.exponent >= 0 ? 0 : -value.exponent;
    if (fraction < int32_t(minimum))
        fraction = int32_t(minimum);
    out->integerDigits = integers > 0 ? integers : 1;
    out->fractionDigits = fraction;
    out->magnitude = -f;
    RawArray<char>& m = out->text;
    m.count = 0;
    if (withoutText)
        return exact;
    m.reserve(uint32_t((integers > 0 ? integers : 1) + 1 + fraction));
    char* text = m.data;
    uint32_t length = 0;
    if (integers > 0) {
        for (int32_t power = integers - 1; power >= 0; --power)
            text[length++] = digitAt(power);
    } else {
        text[length++] = '0';
    }
    if (fraction > 0) {
        text[length++] = '.';
        for (int32_t power = -1; power >= -fraction; --power)
            text[length++] = digitAt(power);
    }
    m.count = length;
    return exact;
}

// ECMA-402 #sec-formatnumericstring: the magnitude of `x` rounded and padded into the rounder's result. Returns whether
// the rounding is that of the value that `x` stands for, as roundAt does.
bool roundDigits(const IntlDigits& x, bool negative, const PrIntlDigitOptions& options, IntlRounder* rounder) {
    UnsignedRounding rounding = unsignedRounding(options.roundingMode, negative);
    IntlRounded& result = rounder->result;
    bool exact = true;
    switch (options.roundingType) {
        case PrIntlRoundingType_SignificantDigits:
            exact = toRawPrecision(x, options.minimumSignificantDigits, options.maximumSignificantDigits, rounding,
                &result, &rounder->padded);
            break;
        case PrIntlRoundingType_FractionDigits:
            exact = toRawFixed(x, options.minimumFractionDigits, options.maximumFractionDigits,
                options.roundingIncrement, rounding, &result, rounder->withoutText);
            break;
        default: {
            IntlRounded& fixed = rounder->other;
            exact = toRawPrecision(x, options.minimumSignificantDigits, options.maximumSignificantDigits, rounding,
                &result, &rounder->padded);
            exact = toRawFixed(x, options.minimumFractionDigits, options.maximumFractionDigits,
                options.roundingIncrement, rounding, &fixed, rounder->withoutText) && exact;
            // More precision is a lower power of ten to round to.
            bool significantIsMore = result.magnitude <= fixed.magnitude;
            bool more = options.roundingType == PrIntlRoundingType_MorePrecision;
            if (more != significantIsMore) {
                IntlRounded swapped = result;
                result = fixed;
                fixed = swapped;
            }
            break;
        }
    }
    bool integer = result.value.isZero() || result.value.exponent >= 0;
    if (options.trailingZeroDisplay == PrIntlTrailingZeroDisplay_StripIfInteger && integer) {
        uint32_t point = result.text.find('.');
        if (point != kArrayMissing)
            result.text.resize(point);
        result.fractionDigits = 0;
    }
    for (int32_t i = result.integerDigits; i < int32_t(options.minimumIntegerDigits) && !rounder->withoutText; ++i)
        result.text.insert(0, '0');
    return exact;
}

} // namespace

// Removes the decimal's leading and trailing zeros.
void intlDecimalNormalize(IntlDecimal* decimal) {
    uint32_t first = 0;
    while (first < decimal->digits.count && decimal->digits.data[first] == '0')
        ++first;
    if (first > 0)
        decimal->digits.erase(0, first);
    while (decimal->digits.count > 0 && decimal->digits.last() == '0') {
        decimal->digits.pop();
        ++decimal->exponent;
    }
    if (decimal->digits.count == 0)
        decimal->exponent = 0;
}

IntlDigits intlDigitsOf(const PrIntlNumber& number) {
    PrStringView digits = prRawStringView(&number.digits);
    return IntlDigits{.data = digits.data, .count = uint32_t(digits.size), .exponent = number.exponent};
}

PrIntlNumber intlDecimalNumber(const IntlDecimal& decimal, bool negative) {
    PrIntlNumber out = {};
    out.digits = prRawStringCopy(PrStringView{decimal.digits.data, decimal.digits.count});
    out.exponent = decimal.exponent;
    out.negative = negative;
    return out;
}

const IntlRounded& intlDecimalRound(const IntlDigits& x, bool negative, const PrIntlDigitOptions& options, IntlRounder* rounder) {
    PR_ASSERT(!x.shortest);
    roundDigits(x, negative, options, rounder);
    return rounder->result;
}

bool intlDecimalRoundChecked(const IntlDigits& x, bool negative, const PrIntlDigitOptions& options, IntlRounder* rounder) {
    return roundDigits(x, negative, options, rounder);
}

IntlDigits intlDigitsOfDouble(double magnitude, bool exact, IntlRounder* rounder) {
    PR_ASSERT(magnitude >= 0 && prF64IsFinite(magnitude));
    if (magnitude == 0)
        return IntlDigits{};
    if (exact) {
        rounder->exact.reserve(kPrF64MaxExactDigits + 1);
        PrF64Digits written = prF64ExactDigits(magnitude, rounder->exact.data, rounder->exact.capacity);
        return IntlDigits{
            .data = rounder->exact.data,
            .count = written.count,
            .exponent = written.exponent - int32_t(written.count),
        };
    }
    PrF64Decimal shortest = prF64ShortestDecimal(magnitude);
    uint32_t count = uint32_t(prU64Format(shortest.digits, rounder->shortest, 10));
    return IntlDigits{
        .data = rounder->shortest,
        .count = count,
        .exponent = shortest.exponent,
        .shortest = true,
        .finest = finestPlace(magnitude),
    };
}

bool intlDecimalRoundInteger(double magnitude, int32_t shift, bool negative, const PrIntlDigitOptions& options,
        IntlRoundedInteger* out) {
    PR_ASSERT(magnitude >= 0 && prF64IsFinite(magnitude));
    if (options.roundingType != PrIntlRoundingType_FractionDigits || options.roundingIncrement != 1)
        return false;
    UnsignedRounding rounding = unsignedRounding(options.roundingMode, negative);
    if (rounding == UnsignedRounding_Zero || rounding == UnsignedRounding_Infinity)
        return false;
    int32_t place = -int32_t(options.maximumFractionDigits);
    uint64_t digits = 0;
    int32_t exponent = 0;
    if (magnitude != 0) {
        PrF64Decimal shortest = prF64ShortestDecimal(magnitude);
        digits = shortest.digits;
        exponent = shortest.exponent + shift;
        if (exponent >= place) {
            // The digits are a multiple of the place, which is the exact value's rounding where the place is no finer
            // than the double's interval (roundAt).
            if (place < finestPlace(magnitude) + shift)
                return false;
        } else {
            // The digits below the place, against half of its unit. The shortest digits are below 10^17, so past 18
            // places all of them are below the place, and less than half of it.
            uint32_t dropped = uint32_t(place - exponent);
            uint64_t quotient = 0;
            uint64_t remainder = digits;
            uint64_t half = ~0ull;
            if (dropped <= 18) {
                uint64_t unit = kPowersOfTen[dropped];
                quotient = digits / unit;
                remainder = digits % unit;
                half = unit / 2;
            }
            // A rounding to the nearest multiple: halfway, which the exact value may be on either side of, is the
            // general path's, and otherwise the digits round up past half.
            if (remainder == half)
                return false;
            digits = quotient + (remainder > half ? 1 : 0);
            exponent = place;
            if (digits == 0)
                exponent = 0;
        }
        while (digits != 0 && digits % 10 == 0) {
            digits /= 10;
            ++exponent;
        }
    }
    int32_t fraction = digits != 0 && exponent < 0 ? -exponent : 0;
    if (fraction < int32_t(options.minimumFractionDigits))
        fraction = int32_t(options.minimumFractionDigits);
    if (options.trailingZeroDisplay == PrIntlTrailingZeroDisplay_StripIfInteger && (digits == 0 || exponent >= 0))
        fraction = 0;
    *out = IntlRoundedInteger{.digits = digits, .exponent = exponent, .fractionDigits = fraction};
    return true;
}

void intlRoundedIntegerText(const IntlRoundedInteger& rounded, uint32_t minimumIntegers, RawArray<char>* text) {
    // The integer and the fraction's digits of the value, the fraction's padded with zeros at each end to its count.
    uint64_t integer = rounded.digits;
    uint64_t fraction = 0;
    int32_t fractionOwn = 0;
    int32_t integerZeros = 0;
    if (rounded.digits != 0 && rounded.exponent < 0) {
        fractionOwn = -rounded.exponent;
        integer = fractionOwn < 20 ? rounded.digits / kPowersOfTen[fractionOwn] : 0;
        fraction = fractionOwn < 20 ? rounded.digits % kPowersOfTen[fractionOwn] : rounded.digits;
    } else if (rounded.digits != 0) {
        integerZeros = rounded.exponent;
    }
    char written[20];
    uint32_t integerCount = integer != 0 ? uint32_t(prU64Format(integer, written, 10)) : 0;
    uint32_t integers = integerCount + uint32_t(integerZeros);
    if (integers == 0)
        integers = 1;
    if (integers < minimumIntegers)
        integers = minimumIntegers;
    uint32_t size = integers + (rounded.fractionDigits > 0 ? uint32_t(rounded.fractionDigits) + 1 : 0);
    text->count = 0;
    text->reserve(size);
    char* out = text->data;
    uint32_t at = 0;
    for (uint32_t k = integerCount + uint32_t(integerZeros); k < integers; ++k)
        out[at++] = '0';
    for (uint32_t k = 0; k < integerCount; ++k)
        out[at++] = written[k];
    for (int32_t k = 0; k < integerZeros; ++k)
        out[at++] = '0';
    if (rounded.fractionDigits > 0) {
        out[at++] = '.';
        // The fraction's own digits, with the zeros before them, and then the zeros that pad it.
        uint32_t own = uint32_t(fractionOwn);
        for (uint32_t k = own; k-- > 0;) {
            out[at + k] = char('0' + fraction % 10);
            fraction /= 10;
        }
        at += own;
        for (int32_t k = fractionOwn; k < rounded.fractionDigits; ++k)
            out[at++] = '0';
    }
    PR_ASSERT(at == size);
    text->count = at;
}

} // namespace pr_impl
