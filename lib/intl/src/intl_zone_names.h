// The names of time zones in a locale (UTS #35, "Time Zone Names"): a zone's specific name, which says whether its
// clock keeps standard or daylight time, its generic name, and its location's name, each short or long.

#pragma once

#include "pr/locale.h"
#include "pr/text_buffer.h"
#include "pr/time_zone.h"

#include "intl/src/intl_date_data.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The names of a zone, as pattern letters write them: specific (z, zzzz), generic (v, vvvv), and the generic location
// (VVVV).
enum {
    IntlZoneStyle_ShortSpecific,
    IntlZoneStyle_LongSpecific,
    IntlZoneStyle_ShortGeneric,
    IntlZoneStyle_LongGeneric,
    IntlZoneStyle_Location,
};
typedef uint8_t IntlZoneStyle;

// Returns a data locale's format of zones' names, or the null view where it has none.
PrStringView intlZoneFormat(uint16_t data, IntlZoneFormat which);

// Appends the name of a zone of the database at `time`, seconds since 1970, in a data locale whose region is `region`,
// which chooses the zone that a metazone's name names. Returns false, having appended nothing, where the locale has no
// such name, and the zone's offset in the GMT format names it.
bool intlZoneNameAppend(uint16_t data, PrRegion region, PrTimeZone zone, int64_t time, IntlZoneStyle style,
    PrTextBuffer* out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
