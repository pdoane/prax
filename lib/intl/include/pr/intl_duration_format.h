// Durations formatted for a locale (ECMA-402 #durationformat-objects): years through nanoseconds, each as a number of
// its unit, as "1 hr, 30 min", or hours through seconds as a clock, as "1:30:00", joined in the locale's list patterns
// of units.
//
// ECMA-402 - https://tc39.es/ecma402/

#pragma once

#include "pr/base.h"
#include "pr/intl.h"
#include "pr/locale_preferences.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The units of a duration, largest first.
enum {
    PrIntlDurationUnit_Years,
    PrIntlDurationUnit_Months,
    PrIntlDurationUnit_Weeks,
    PrIntlDurationUnit_Days,
    PrIntlDurationUnit_Hours,
    PrIntlDurationUnit_Minutes,
    PrIntlDurationUnit_Seconds,
    PrIntlDurationUnit_Milliseconds,
    PrIntlDurationUnit_Microseconds,
    PrIntlDurationUnit_Nanoseconds,
    PrIntlDurationUnit_Count,
};
typedef uint8_t PrIntlDurationUnit;

// The style of a duration: its units' names long, short or narrow, or digital, which writes hours through seconds as a
// clock.
enum {
    PrIntlDurationStyle_Long,
    PrIntlDurationStyle_Short,
    PrIntlDurationStyle_Narrow,
    PrIntlDurationStyle_Digital,
};
typedef uint8_t PrIntlDurationStyle;

// How a unit is written: with its name, long, short or narrow; as a number of a clock, of at least one digit or of two;
// or as fractional digits of the unit above it, which a subsecond unit after a numeric unit is.
enum {
    PrIntlDurationUnitStyle_Long,
    PrIntlDurationUnitStyle_Short,
    PrIntlDurationUnitStyle_Narrow,
    PrIntlDurationUnitStyle_Numeric,
    PrIntlDurationUnitStyle_TwoDigit,
    PrIntlDurationUnitStyle_Fractional,
};
typedef uint8_t PrIntlDurationUnitStyle;

// Whether a unit whose value is zero is written: only where it must be, or always.
enum {
    PrIntlDurationDisplay_Auto,
    PrIntlDurationDisplay_Always,
};
typedef uint8_t PrIntlDurationDisplay;

// How a unit is written, and whether it is when it is zero.
typedef struct PrIntlDurationUnitOptions {
    PrIntlDurationUnitStyle style;
    PrIntlDurationDisplay display;
} PrIntlDurationUnitOptions;

// How durations are formatted, each unit's options resolved (ECMA-402 #sec-getdurationunitoptions). The numbering
// system is None for the locale's own, and otherwise one that writes decimal digits. The fractional digits of a clock's
// seconds are -1 for as many as the duration has, up to nine.
typedef struct PrIntlDurationFormatOptions {
    PrNumberingSystem numbering;
    PrIntlDurationStyle style;
    PrIntlDurationUnitOptions units[PrIntlDurationUnit_Count];
    int8_t fractionalDigits;
} PrIntlDurationFormatOptions;

// A duration: an integer of each unit, all of one sign, as ECMA-402 #sec-isvalidduration requires.
typedef struct PrIntlDuration {
    double values[PrIntlDurationUnit_Count];
} PrIntlDuration;

// Returns whether `duration` is valid (ECMA-402 #sec-isvalidduration): its values integers of one sign, its years,
// months and weeks each of a magnitude below 2^32, and its days through nanoseconds less than 2^53 seconds in all,
// exactly.
bool prIntlDurationIsValid(const PrIntlDuration* duration);

// A duration format: a locale and its options, resolved. A format is immutable, and thread-safe.
typedef struct PrIntlDurationFormat PrIntlDurationFormat;

// Creates a format of durations in `locale`, as `options` say.
PrIntlDurationFormat* prIntlDurationFormatCreate(PrIntlLocale locale, const PrIntlDurationFormatOptions* options);

// Destroys a format.
void prIntlDurationFormatDestroy(PrIntlDurationFormat* PR_NULLABLE format);

// Returns a format's locale, and its options with the locale's numbering system.
PrIntlLocale prIntlDurationFormatLocale(const PrIntlDurationFormat* format);
const PrIntlDurationFormatOptions* prIntlDurationFormatOptions(const PrIntlDurationFormat* format);

// Appends `duration` formatted to `out` (ECMA-402 #sec-partitiondurationformatpattern): each unit that its display
// writes, a numeric unit after another of the clock joined to it by the locale's time separator, the subseconds after a
// numeric unit as its fraction, and the first unit written with the duration's sign alone. Each part has its unit.
void prIntlDurationFormatAppend(const PrIntlDurationFormat* format, const PrIntlDuration* duration, PrIntlFormatted* out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
