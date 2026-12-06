// Relative times formatted for a locale, from each locale's phrases and patterns of the units of time
// (intl_relative_data.h), with the number written as a NumberFormat of the locale writes it.

#include "pr/intl_relative_time_format.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/float.h"
#include "pr/intl_number.h"
#include "pr/intl_plural.h"
#include "pr/memory.h"
#include "pr/string_ops.h"

#include "intl/src/intl.h"
#include "intl/src/intl_entry.h"
#include "intl/src/intl_relative_data.h"

// A resolved relative time format, the number format that writes its numbers, and the plural rules that choose their
// pattern.
struct PrIntlRelativeTimeFormat {
    PrIntlLocale locale;
    uint16_t data;
    PrIntlRelativeTimeFormatOptions options;
    PrIntlNumberFormatOptions numberOptions;
    PrIntlNumberFormat* numbers;
    PrIntlPluralRules* plurals;
};

namespace pr_impl {
namespace {

// Returns the locale's text of an entry of a unit in a style, or the null view.
PrStringView relativeText(const PrIntlRelativeTimeFormat& format, PrIntlTimeUnit unit, uint32_t which) {
    uint32_t key = uint32_t(unit) << 12 | uint32_t(format.options.style) << 8 | which;
    PrStringView text = intlLocaleText(kIntlRelativeTable, format.data, key);
    return text.size > 0 ? text : PrStringView{};
}

} // namespace
} // namespace pr_impl

using namespace pr_impl;

PrIntlRelativeTimeFormat* prIntlRelativeTimeFormatCreate(PrIntlLocale locale, const PrIntlRelativeTimeFormatOptions* options) {
    PrIntlRelativeTimeFormat* format = allocZeroed<PrIntlRelativeTimeFormat>();
    format->locale = locale;
    format->data = intlDataLocale(locale);
    format->options = *options;
    format->options.numbering = prIntlNumberingSystem(locale, options->numbering);
    format->numberOptions = prIntlNumberFormatOptionsDefault();
    format->numberOptions.numbering = format->options.numbering;
    format->numbers = prIntlNumberFormatCreate(locale, &format->numberOptions);
    format->plurals = prIntlPluralRulesCreate(locale, PrIntlPluralType_Cardinal, &format->numberOptions);
    return format;
}

void prIntlRelativeTimeFormatDestroy(PrIntlRelativeTimeFormat* PR_NULLABLE format) {
    if (format == nullptr)
        return;
    prIntlNumberFormatDestroy(format->numbers);
    prIntlPluralRulesDestroy(format->plurals);
    prMemoryFree(format);
}

PrIntlLocale prIntlRelativeTimeFormatLocale(const PrIntlRelativeTimeFormat* format) {
    return format->locale;
}

const PrIntlRelativeTimeFormatOptions* prIntlRelativeTimeFormatOptions(const PrIntlRelativeTimeFormat* format) {
    return &format->options;
}

void prIntlRelativeTimeFormatAppend(const PrIntlRelativeTimeFormat* format, double value, PrIntlTimeUnit unit,
        PrIntlFormatted* out) {
    PR_ASSERT(prF64IsFinite(value) && unit >= PrIntlTimeUnit_Year && unit <= PrIntlTimeUnit_Second);
    // A whole number from -2 through 2 is the locale's phrase, where it has one, as ToString writes it: -0 as 0.
    if (format->options.numeric == PrIntlRelativeNumeric_Auto && value == prF64Trunc(value) && prF64Abs(value) <= 2) {
        PrStringView phrase = relativeText(*format, unit, kIntlRelativePhrase + uint32_t(int32_t(value) + 2));
        if (phrase.data != nullptr) {
            prIntlFormattedAppend(out, PrIntlPartKind_Literal, phrase);
            return;
        }
    }
    bool past = value < 0 || prF64SignBit(value);
    double magnitude = past ? -value : value;
    PrIntlPluralCategory category = prIntlPluralRulesSelectDouble(format->plurals, magnitude);
    uint32_t base = past ? kIntlRelativePast : kIntlRelativeFuture;
    PrStringView pattern = relativeText(*format, unit, base + category);
    if (pattern.data == nullptr)
        pattern = relativeText(*format, unit, base + PrIntlPluralCategory_Other);
    PrIntlFormatted written = {};
    prIntlNumberFormatAppendDouble(format->numbers, magnitude, &written);
    // The pattern's text around {0} is literal, and the number's parts are of the unit (ECMA-402 #sec-makepartslist).
    size_t at = prStringFind(pattern, "{0}");
    prIntlFormattedAppend(out, PrIntlPartKind_Literal, prStringSlice(pattern, 0, at));
    if (at < pattern.size) {
        prIntlFormattedAppendParts(out, &written, PrIntlPartSource_Shared, unit);
        prIntlFormattedAppend(out, PrIntlPartKind_Literal, prStringSlice(pattern, at + 3, pattern.size - at - 3));
    }
    prIntlFormattedReset(&written);
}
