// Measurements formatted for a locale: a number with a unit that ECMA-402 sanctions, or two of them as one per the
// other, in the unit's pattern of a length, which agrees with the number in plural (UTS #35, "Unit Elements").
//
// ECMA-402 - https://tc39.es/ecma402/
// uts35 - https://www.unicode.org/reports/tr35/tr35-general.html#Unit_Elements

#pragma once

#include "pr/base.h"
#include "pr/intl.h"
#include "pr/intl_number.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The units that ECMA-402 sanctions (ECMA-402 #table-sanctioned-single-unit-identifiers), in the order of their names.
enum {
    PrIntlUnit_None,
    PrIntlUnit_Acre,
    PrIntlUnit_Bit,
    PrIntlUnit_Byte,
    PrIntlUnit_Celsius,
    PrIntlUnit_Centimeter,
    PrIntlUnit_Day,
    PrIntlUnit_Degree,
    PrIntlUnit_Fahrenheit,
    PrIntlUnit_FluidOunce,
    PrIntlUnit_Foot,
    PrIntlUnit_Gallon,
    PrIntlUnit_Gigabit,
    PrIntlUnit_Gigabyte,
    PrIntlUnit_Gram,
    PrIntlUnit_Hectare,
    PrIntlUnit_Hour,
    PrIntlUnit_Inch,
    PrIntlUnit_Kilobit,
    PrIntlUnit_Kilobyte,
    PrIntlUnit_Kilogram,
    PrIntlUnit_Kilometer,
    PrIntlUnit_Liter,
    PrIntlUnit_Megabit,
    PrIntlUnit_Megabyte,
    PrIntlUnit_Meter,
    PrIntlUnit_Microsecond,
    PrIntlUnit_Mile,
    PrIntlUnit_MileScandinavian,
    PrIntlUnit_Milliliter,
    PrIntlUnit_Millimeter,
    PrIntlUnit_Millisecond,
    PrIntlUnit_Minute,
    PrIntlUnit_Month,
    PrIntlUnit_Nanosecond,
    PrIntlUnit_Ounce,
    PrIntlUnit_Percent,
    PrIntlUnit_Petabyte,
    PrIntlUnit_Pound,
    PrIntlUnit_Second,
    PrIntlUnit_Stone,
    PrIntlUnit_Terabit,
    PrIntlUnit_Terabyte,
    PrIntlUnit_Week,
    PrIntlUnit_Yard,
    PrIntlUnit_Year,
    PrIntlUnit_Count,
};
typedef uint8_t PrIntlUnit;

// Returns the identifier of a unit, such as "fluid-ounce", or the empty view for None.
PrStringView prIntlUnitName(PrIntlUnit unit);

// Returns the unit that `name` identifies, or None.
PrIntlUnit prIntlUnitFromName(PrStringView name);

// The length of a unit's name: an abbreviation, a shorter one, or the whole word, as "km/h", "km/h" or "kilometers per
// hour".
enum {
    PrIntlUnitDisplay_Short,
    PrIntlUnitDisplay_Narrow,
    PrIntlUnitDisplay_Long,
};
typedef uint8_t PrIntlUnitDisplay;

// A unit that measurements are formatted in: a unit, or a unit per another (ECMA-402 #sec-iswellformedunitidentifier).
typedef struct PrIntlMeasureUnit {
    PrIntlUnit unit;
    PrIntlUnit perUnit;                 // None for a unit alone
    PrIntlUnitDisplay display;
} PrIntlMeasureUnit;

// Returns the unit that `identifier` names: a sanctioned unit, or two joined by "-per-". Returns false for any other
// text.
bool prIntlMeasureUnitFromIdentifier(PrStringView identifier, PrIntlMeasureUnit* out);

// Creates a format of measurements in `unit`, which `options` round and write (prIntlNumberFormatCreate). Their style
// is ignored: a measurement is a decimal.
PrIntlNumberFormat* prIntlNumberFormatCreateUnit(PrIntlLocale locale, const PrIntlNumberFormatOptions* options,
    const PrIntlMeasureUnit* unit);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
