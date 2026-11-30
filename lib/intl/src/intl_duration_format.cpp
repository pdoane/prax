// Durations formatted for a locale: each unit a NumberFormat of the unit, the clock's units joined by the locale's time
// separator, and the units joined by a ListFormat of units (ECMA-402 #sec-partitiondurationformatpattern).

#include "pr/intl_duration_format.h"

#include "pr/alloc.h"
#include "pr/float.h"
#include "pr/intl_list_format.h"
#include "pr/intl_number.h"
#include "pr/intl_unit.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/text_buffer.h"

#include "intl/src/intl.h"
#include "intl/src/intl_number_data.h"
#include "intl/src/intl_number_format.h"

// A duration format: its locale, its data locale, and its options.
struct PrIntlDurationFormat {
    PrIntlLocale locale;
    uint16_t data;
    PrIntlDurationFormatOptions options;
};

namespace pr_impl {
namespace {

// The NumberFormat unit of each duration unit, and the unit of its parts.
constexpr PrIntlUnit kNumberUnits[] = {
    PrIntlUnit_Year, PrIntlUnit_Month, PrIntlUnit_Week, PrIntlUnit_Day, PrIntlUnit_Hour, PrIntlUnit_Minute,
    PrIntlUnit_Second, PrIntlUnit_Millisecond, PrIntlUnit_Microsecond, PrIntlUnit_Nanosecond,
};
constexpr PrIntlTimeUnit kPartUnits[] = {
    PrIntlTimeUnit_Year, PrIntlTimeUnit_Month, PrIntlTimeUnit_Week, PrIntlTimeUnit_Day, PrIntlTimeUnit_Hour,
    PrIntlTimeUnit_Minute, PrIntlTimeUnit_Second, PrIntlTimeUnit_Millisecond, PrIntlTimeUnit_Microsecond,
    PrIntlTimeUnit_Nanosecond,
};

bool isNumeric(PrIntlDurationUnitStyle style) {
    return style == PrIntlDurationUnitStyle_Numeric || style == PrIntlDurationUnitStyle_TwoDigit;
}

// Returns the exact value of `unit` with the units below it through nanoseconds as its fraction: the unit and each
// smaller one at a thousandth of the one above (ECMA-402 #sec-computefractionaldigits). The values are integers of one
// sign, so their magnitudes add.
PrIntlNumber fractionalValue(const PrIntlDuration& duration, PrIntlDurationUnit unit) {
    // Each value's digits, little-endian, at the scale of nanoseconds.
    RawArray<uint8_t> sum = {};
    bool negative = false;
    for (uint32_t u = unit; u <= PrIntlDurationUnit_Nanoseconds; ++u) {
        double value = duration.values[u];
        if (value == 0)
            continue;
        negative = value < 0;
        PrIntlNumber number = prIntlNumberFromDouble(value);
        PrStringView digits = prRawStringView(&number.digits);
        // The value's lowest digit is at 10^(exponent + the unit's nanoseconds' scale).
        uint32_t shift = uint32_t(number.exponent) + 3 * (PrIntlDurationUnit_Nanoseconds - u);
        uint32_t size = shift + uint32_t(digits.size) + 1;
        while (sum.count < size)
            sum.push(0);
        uint32_t carry = 0;
        for (uint32_t i = shift; i < sum.count; ++i) {
            size_t from = digits.size - 1 - (i - shift);
            uint32_t digit = i - shift < digits.size ? uint32_t(digits.data[from] - '0') : 0;
            uint32_t total = sum.data[i] + digit + carry;
            sum.data[i] = uint8_t(total % 10);
            carry = total / 10;
        }
        prIntlNumberReset(&number);
    }
    // The digits, most significant first, without zeros at either end, scaled back to the unit.
    PrTextBuffer text = {};
    int32_t low = 0;
    while (low < int32_t(sum.count) && sum.data[low] == 0)
        ++low;
    int32_t high = int32_t(sum.count) - 1;
    while (high >= low && sum.data[high] == 0)
        --high;
    for (int32_t i = high; i >= low; --i)
        prTextBufferAppendChar(&text, char('0' + sum.data[i]));
    PrIntlNumber out = {};
    out.digits = prTextBufferTake(&text);
    out.exponent = low - 3 * int32_t(PrIntlDurationUnit_Nanoseconds - unit);
    out.negative = negative;
    sum.reset();
    return out;
}

// Appends `value` of a unit written in `style`, with `number`'s options, its parts of the unit.
void appendUnit(const PrIntlDurationFormat& format, PrIntlDurationUnit unit, PrIntlDurationUnitStyle style,
        const PrIntlNumberFormatOptions& number, const PrIntlNumber& value, PrIntlFormatted* out) {
    PrIntlNumberFormat* numbers = nullptr;
    if (isNumeric(style)) {
        numbers = prIntlNumberFormatCreate(format.locale, &number);
    } else {
        static const PrIntlUnitDisplay kDisplays[] = {
            PrIntlUnitDisplay_Long, PrIntlUnitDisplay_Short,
            PrIntlUnitDisplay_Narrow,
        };
        PrIntlMeasureUnit measure = {
            .unit = kNumberUnits[unit],
            .perUnit = PrIntlUnit_None,
            .display = kDisplays[style],
        };
        numbers = prIntlNumberFormatCreateUnit(format.locale, &number, &measure);
    }
    PrIntlFormatted parts = {};
    prIntlNumberFormatAppend(numbers, &value, &parts);
    prIntlFormattedAppendParts(out, &parts, PrIntlPartSource_Shared, kPartUnits[unit]);
    prIntlFormattedReset(&parts);
    prIntlNumberFormatDestroy(numbers);
}

// Adds `value`'s magnitude times `factor` times 10^`shift` to `sum`, a decimal's digits, least significant first.
void addScaled(RawArray<uint8_t>* sum, double value, uint32_t factor, uint32_t shift) {
    PrIntlNumber number = prIntlNumberFromDouble(value);
    PrStringView digits = prRawStringView(&number.digits);
    uint32_t low = shift + uint32_t(number.exponent);
    // The digits times the factor, least significant first.
    RawArray<uint32_t> product = {};
    uint64_t carry = 0;
    for (size_t i = digits.size; i-- > 0;) {
        uint64_t total = uint64_t(digits.data[i] - '0') * factor + carry;
        product.push(uint32_t(total % 10));
        carry = total / 10;
    }
    while (carry != 0) {
        product.push(uint32_t(carry % 10));
        carry /= 10;
    }
    while (sum->count < low + product.count + 1)
        sum->push(0);
    uint32_t add = 0;
    for (uint32_t i = low; i < sum->count; ++i) {
        uint32_t total = sum->data[i] + (i - low < product.count ? product.data[i - low] : 0) + add;
        sum->data[i] = uint8_t(total % 10);
        add = total / 10;
    }
    product.reset();
    prIntlNumberReset(&number);
}

} // namespace
} // namespace pr_impl

using namespace pr_impl;

bool prIntlDurationIsValid(const PrIntlDuration* duration) {
    bool positive = false;
    bool negative = false;
    for (double value : duration->values) {
        if (!prF64IsFinite(value) || prF64Trunc(value) != value || prF64Abs(value) >= 1e40)
            return false;
        positive = positive || value > 0;
        negative = negative || value < 0;
    }
    if (positive && negative)
        return false;
    for (uint32_t u = PrIntlDurationUnit_Years; u <= PrIntlDurationUnit_Weeks; ++u) {
        if (prF64Abs(duration->values[u]) >= 4294967296.0)
            return false;
    }
    // The days through nanoseconds in nanoseconds, exactly: each unit's length is a small factor times a power of ten.
    static const uint32_t kFactors[] = {864, 36, 6, 1, 1, 1, 1};
    static const uint32_t kShifts[] = {11, 11, 10, 9, 6, 3, 0};
    RawArray<uint8_t> sum = {};
    for (uint32_t u = PrIntlDurationUnit_Days; u < PrIntlDurationUnit_Count; ++u) {
        double value = duration->values[u];
        if (value != 0)
            addScaled(&sum, value, kFactors[u - PrIntlDurationUnit_Days], kShifts[u - PrIntlDurationUnit_Days]);
    }
    // 2^53 seconds: 9007199254740992 followed by nine zeros, most significant first.
    constexpr PrStringView kLimit = "9007199254740992000000000";
    uint32_t size = sum.count;
    while (size > 0 && sum.data[size - 1] == 0)
        --size;
    bool below = size < kLimit.size;
    if (size == kLimit.size) {
        below = true;
        for (uint32_t i = 0; i < size; ++i) {
            uint8_t digit = sum.data[size - 1 - i];
            uint8_t limit = uint8_t(kLimit.data[i] - '0');
            if (digit != limit) {
                below = digit < limit;
                break;
            }
            if (i + 1 == size)
                below = false;
        }
    }
    sum.reset();
    return below;
}

PrIntlDurationFormat* prIntlDurationFormatCreate(PrIntlLocale locale, const PrIntlDurationFormatOptions* options) {
    PrIntlDurationFormat* format = allocZeroed<PrIntlDurationFormat>();
    format->locale = locale;
    format->data = intlDataLocale(locale);
    format->options = *options;
    format->options.numbering = prIntlNumberingSystem(locale, options->numbering);
    return format;
}

void prIntlDurationFormatDestroy(PrIntlDurationFormat* PR_NULLABLE format) {
    prMemoryFree(format);
}

PrIntlLocale prIntlDurationFormatLocale(const PrIntlDurationFormat* format) {
    return format->locale;
}

const PrIntlDurationFormatOptions* prIntlDurationFormatOptions(const PrIntlDurationFormat* format) {
    return &format->options;
}

void prIntlDurationFormatAppend(const PrIntlDurationFormat* format, const PrIntlDuration* duration, PrIntlFormatted* out) {
    const PrIntlDurationFormatOptions& o = format->options;
    bool negative = false;
    for (double value : duration->values)
        negative = negative || value < 0;
    uint16_t symbols = intlNumberComponent(format->data, o.numbering, IntlNumberComponent_Symbols);
    PrStringView separator = intlNumberText(kIntlNumberSymbols[symbols].symbols[IntlNumberSymbol_TimeSeparator]);
    if (separator.size == 0)
        separator = ":";
    // Each element of the list: a unit with its name, or the units of the clock.
    RawArray<PrIntlFormatted> elements = {};
    bool needSeparator = false;
    bool signShown = false;
    for (uint32_t u = 0; u < PrIntlDurationUnit_Count; ++u) {
        PrIntlDurationUnit unit = PrIntlDurationUnit(u);
        PrIntlDurationUnitStyle style = o.units[u].style;
        PrIntlNumber value = prIntlNumberFromDouble(duration->values[u]);
        PrIntlNumberFormatOptions number = prIntlNumberFormatOptionsDefault();
        number.numbering = o.numbering;
        // Seconds, milliseconds and microseconds before a fractional unit carry the smaller units as their fraction.
        bool done = false;
        if (unit >= PrIntlDurationUnit_Seconds && unit <= PrIntlDurationUnit_Microseconds &&
                o.units[u + 1].style == PrIntlDurationUnitStyle_Fractional) {
            prIntlNumberReset(&value);
            value = fractionalValue(*duration, unit);
            uint8_t fraction = o.fractionalDigits < 0 ? 9 : uint8_t(o.fractionalDigits);
            number.digits.maximumFractionDigits = fraction;
            number.digits.minimumFractionDigits = o.fractionalDigits < 0 ? 0 : fraction;
            number.digits.roundingMode = PrIntlRoundingMode_Trunc;
            done = true;
        }
        // Zero minutes of a clock show where the clock's seconds do.
        bool required = false;
        if (unit == PrIntlDurationUnit_Minutes && needSeparator) {
            required = o.units[PrIntlDurationUnit_Seconds].display == PrIntlDurationDisplay_Always;
            for (uint32_t s = PrIntlDurationUnit_Seconds; s < PrIntlDurationUnit_Count; ++s)
                required = required || duration->values[s] != 0;
        }
        bool zero = prRawStringView(&value.digits).size == 0;
        if (!zero || o.units[u].display == PrIntlDurationDisplay_Always || required) {
            // Only the first unit written shows the sign, a zero of a negative duration as -0.
            if (!signShown) {
                signShown = true;
                if (zero && negative)
                    value.negative = true;
            } else {
                number.signDisplay = PrIntlSignDisplay_Never;
            }
            if (style == PrIntlDurationUnitStyle_TwoDigit)
                number.digits.minimumIntegerDigits = 2;
            if (isNumeric(style))
                number.grouping = PrIntlGrouping_Never;
            if (needSeparator) {
                PrIntlFormatted& clock = elements.data[elements.count - 1];
                prIntlFormattedAppend(&clock, PrIntlPartKind_Literal, separator);
                appendUnit(*format, unit, style, number, value, &clock);
            } else {
                PrIntlFormatted element = {};
                appendUnit(*format, unit, style, number, value, &element);
                elements.push(element);
                needSeparator = isNumeric(style);
            }
        }
        prIntlNumberReset(&value);
        if (done)
            break;
    }
    // The elements joined as a list of units, in the style's lengths, a digital duration's short (ECMA-402
    // #sec-listformatparts).
    PrIntlListFormatOptions listOptions = {
        .type = PrIntlListType_Unit,
        .style = PrIntlListStyle(o.style == PrIntlDurationStyle_Digital ? PrIntlListStyle_Short : o.style),
    };
    PrIntlListFormat* lists = prIntlListFormatCreate(format->locale, &listOptions);
    RawArray<PrStringView> texts = {};
    for (const PrIntlFormatted& element : elements.span())
        texts.push(prTextBufferView(&element.text));
    PrIntlFormatted joined = {};
    prIntlListFormatAppend(lists, texts.data, texts.count, &joined);
    uint32_t next = 0;
    for (uint32_t i = 0; i < joined.partCount; ++i) {
        if (joined.parts[i].kind == PrIntlPartKind_Element && next < elements.count) {
            prIntlFormattedAppendParts(out, &elements.data[next++], PrIntlPartSource_Shared, PrIntlTimeUnit_None);
        } else {
            prIntlFormattedAppend(out, joined.parts[i].kind, prIntlFormattedPart(&joined, i));
        }
    }
    prIntlFormattedReset(&joined);
    prIntlListFormatDestroy(lists);
    texts.reset();
    for (PrIntlFormatted& element : elements.span())
        prIntlFormattedReset(&element);
    elements.reset();
}
