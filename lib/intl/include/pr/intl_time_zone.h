// The regions of the time zones (pr/time_zone.h), as CLDR gives them, which Intl.Locale's getTimeZones lists the zones
// of.
//
// ECMA-402 - https://tc39.es/ecma402/#sec-time-zone-names

#pragma once

#include "pr/base.h"
#include "pr/locale.h"
#include "pr/time_zone.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Returns the region that a zone keeps the time of, or None for a zone of no region, such as UTC or an offset time
// zone.
PrRegion prIntlTimeZoneRegion(PrTimeZone zone);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
