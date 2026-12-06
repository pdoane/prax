// The regions of the time zones, from CLDR's BCP 47 data of them (intl_time_zone_data.cpp).

#include "pr/intl_time_zone.h"

#include "pr/assert.h"

#include "intl/src/intl_time_zone_data.h"

using namespace pr_impl;

PrRegion prIntlTimeZoneRegion(PrTimeZone zone) {
    if (prTimeZoneIsOffset(zone, nullptr))
        return PrRegion_None;
    PR_ASSERT(zone < kIntlTimeZoneCount);
    return kIntlTimeZoneRegions[zone];
}
