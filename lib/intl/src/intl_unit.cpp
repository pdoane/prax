// Units, and the formats of measurements in them. A locale's unit data is what it changes of its parent's, read through
// the parents (kIntlDataParents).
//
// uts35 - https://www.unicode.org/reports/tr35/tr35-general.html#Unit_Elements

#include "pr/intl_unit.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/count_of.h"
#include "pr/search.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/utf8.h"

#include "intl/src/intl_locale_data.h"
#include "intl/src/intl_number_format.h"
#include "intl/src/intl_unit_data.h"

namespace pr_impl {

namespace {

// The identifiers of the units, by PrIntlUnit, which are in order.
constexpr const char* kNames[] = {
    "", "acre", "bit", "byte", "celsius", "centimeter", "day", "degree", "fahrenheit", "fluid-ounce", "foot", "gallon",
    "gigabit", "gigabyte", "gram", "hectare", "hour", "inch", "kilobit", "kilobyte", "kilogram", "kilometer", "liter",
    "megabit", "megabyte", "meter", "microsecond", "mile", "mile-scandinavian", "milliliter", "millimeter",
    "millisecond", "minute", "month", "nanosecond", "ounce", "percent", "petabyte", "pound", "second", "stone",
    "terabit", "terabyte", "week", "yard", "year",
};
static_assert(countOf(kNames) == PrIntlUnit_Count && countOf(kNames) == kIntlSanctionedUnitCount + 1);

// Returns the text of a field of a unit, by its index in the data, at a length in a locale, read through its parents,
// or the null view if none has it.
PrStringView unitText(uint16_t locale, uint32_t unit, PrIntlUnitDisplay length, IntlUnitField field) {
    uint32_t key = unit << 8 | uint32_t(length) << 4 | field;
    return intlLocaleText(kIntlUnitTable, locale, key);
}

// The field of a unit's pattern of Other.
constexpr IntlUnitField kOtherPattern =
    IntlUnitField(uint32_t(IntlUnitField_PatternZero) + uint32_t(PrIntlPluralCategory_Other));

// Returns a unit's pattern of a plural category at a length, or of Other where the category has none.
PrStringView unitPattern(uint16_t locale, uint32_t unit, PrIntlUnitDisplay length, uint32_t category) {
    PrStringView pattern = unitText(locale, unit, length, IntlUnitField(IntlUnitField_PatternZero + category));
    if (pattern.data == nullptr)
        pattern = unitText(locale, unit, length, kOtherPattern);
    return pattern;
}

// Appends `pattern` with the placeholder `placeholder` replaced by `value`.
void replace(PrTextBuffer* out, PrStringView pattern, PrStringView placeholder, PrStringView value) {
    size_t at = prStringFind(pattern, placeholder);
    if (at >= pattern.size) {
        prTextBufferAppend(out, pattern);
        return;
    }
    prTextBufferAppend(out, prStringSlice(pattern, 0, at));
    prTextBufferAppend(out, value);
    prTextBufferAppend(out, prStringFrom(pattern, at + placeholder.size));
}

// Returns true if `codePoint` is a space that a unit's pattern sets its number apart with.
bool isSpace(uint32_t codePoint) {
    return codePoint == ' ' || codePoint == 0xa0 || codePoint == 0x202f;
}

// Returns a unit's name as the denominator of a compound pattern: its pattern of one without the number.
PrRawString perName(uint16_t locale, uint32_t unit, PrIntlUnitDisplay length) {
    PrStringView pattern = unitPattern(locale, unit, length, PrIntlPluralCategory_One);
    PrTextBuffer out = {};
    replace(&out, pattern, "{0}", "");
    PrStringView text = prTextBufferView(&out);
    // The spaces that set the number apart go with it.
    size_t first = 0;
    size_t last = text.size;
    uint32_t codePoint = 0;
    while (first < last) {
        uint32_t size = prWtf8Decode(text, first, &codePoint);
        if (!isSpace(codePoint))
            break;
        first += size;
    }
    while (last > first) {
        size_t lead = last - 1;
        while (lead > first && (uint8_t(text.data[lead]) & 0xc0) == 0x80)
            --lead;
        prWtf8Decode(text, lead, &codePoint);
        if (!isSpace(codePoint))
            break;
        last = lead;
    }
    PrRawString name = prRawStringCopy(prStringSlice(text, first, last - first));
    prTextBufferReset(&out);
    return name;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrStringView prIntlUnitName(PrIntlUnit unit) {
    PR_ASSERT(unit < PrIntlUnit_Count);
    return kNames[unit];
}

PrIntlUnit prIntlUnitFromName(PrStringView name) {
    uint32_t at = partitionPoint(1, PrIntlUnit_Count, [&](uint32_t i) { return prStringCompare(kNames[i], name) < 0; });
    return at < PrIntlUnit_Count && name == kNames[at] ? PrIntlUnit(at) : PrIntlUnit_None;
}

bool prIntlMeasureUnitFromIdentifier(PrStringView identifier, PrIntlMeasureUnit* out) {
    *out = {};
    out->unit = prIntlUnitFromName(identifier);
    if (out->unit != PrIntlUnit_None)
        return true;
    size_t per = prStringFind(identifier, "-per-");
    if (per >= identifier.size)
        return false;
    out->unit = prIntlUnitFromName(prStringSlice(identifier, 0, per));
    out->perUnit = prIntlUnitFromName(prStringFrom(identifier, per + 5));
    return out->unit != PrIntlUnit_None && out->perUnit != PrIntlUnit_None;
}

PrIntlNumberFormat* prIntlNumberFormatCreateUnit(PrIntlLocale locale, const PrIntlNumberFormatOptions* options,
        const PrIntlMeasureUnit* unit) {
    PR_ASSERT(unit->unit != PrIntlUnit_None && unit->unit < PrIntlUnit_Count && unit->perUnit < PrIntlUnit_Count);
    PrIntlNumberFormatOptions decimal = *options;
    decimal.style = PrIntlNumberStyle_Decimal;
    PrIntlNumberFormat* format = allocZeroed<PrIntlNumberFormat>();
    intlNumberFormatInit(format, locale, &decimal);
    format->outerKind = PrIntlPartKind_Unit;
    uint16_t data = intlDataLocale(locale);
    PrIntlUnitDisplay length = unit->display;
    // A unit per another is a unit of its own where the data names it whole.
    uint32_t whole = kIntlSanctionedUnitCount + kIntlCompoundUnitCount;
    if (unit->perUnit == PrIntlUnit_None)
        whole = uint32_t(unit->unit) - 1;
    for (uint32_t i = 0; i < kIntlCompoundUnitCount && unit->perUnit != PrIntlUnit_None; ++i) {
        if (kIntlCompoundUnits[i].numerator == unit->unit && kIntlCompoundUnits[i].denominator == unit->perUnit)
            whole = kIntlSanctionedUnitCount + i;
    }
    if (whole < kIntlSanctionedUnitCount + kIntlCompoundUnitCount) {
        for (uint32_t c = 0; c < PrIntlPluralCategory_Count; ++c)
            format->outer[c] = prRawStringCopy(unitPattern(data, whole, length, c));
        return format;
    }
    // A unit per another: the numerator's pattern inside the denominator's pattern after "per", or else inside the
    // locale's pattern of "per" with the denominator's name.
    uint32_t numerator = uint32_t(unit->unit) - 1;
    uint32_t denominator = uint32_t(unit->perUnit) - 1;
    PrStringView perPattern = unitText(data, denominator, length, IntlUnitField_Per);
    PrRawString name = perName(data, denominator, length);
    PrStringView compound = unitText(data, kIntlUnitPer, length, IntlUnitField_PatternZero);
    if (compound.data == nullptr)
        compound = "{0}/{1}";
    for (uint32_t c = 0; c < PrIntlPluralCategory_Count; ++c) {
        PrTextBuffer out = {};
        PrStringView inner = unitPattern(data, numerator, length, c);
        if (perPattern.data != nullptr) {
            replace(&out, perPattern, "{0}", inner);
        } else {
            PrTextBuffer joined = {};
            replace(&joined, compound, "{0}", inner);
            replace(&out, prTextBufferView(&joined), "{1}", prRawStringView(&name));
            prTextBufferReset(&joined);
        }
        format->outer[c] = prTextBufferTake(&out);
    }
    prRawStringReset(&name);
    return format;
}
