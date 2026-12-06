// The conventions of regions, from CLDR's supplemental data (intl_region_data.cpp).

#include "pr/intl_region.h"

#include "pr/assert.h"
#include "pr/locale.h"
#include "pr/search.h"

#include "intl/src/intl_region_data.h"

namespace pr_impl {
namespace {

// Returns the conventions of a region, or the world's where the data does not name it.
const IntlRegionConventions& conventionsOf(PrRegion region) {
    uint32_t at = partitionPoint(0, kIntlRegionConventionCount, [&](uint32_t i) {
        return kIntlRegionConventions[i].region < region;
    });
    if (at < kIntlRegionConventionCount && kIntlRegionConventions[at].region == region)
        return kIntlRegionConventions[at];
    PR_ASSERT(kIntlRegionConventions[0].region == PrRegion_001);
    return kIntlRegionConventions[0];
}

} // namespace
} // namespace pr_impl

using namespace pr_impl;

uint32_t prIntlRegionCalendars(PrRegion region, PrCalendar* PR_NULLABLE out, uint32_t capacity) {
    const IntlRegionConventions& conventions = conventionsOf(region);
    for (uint32_t i = 0; i < conventions.calendarCount && i < capacity; ++i)
        out[i] = kIntlRegionCalendarList[conventions.calendars + i];
    return conventions.calendarCount;
}

PrIntlHourCycles prIntlRegionHourCycles(PrRegion region, PrLanguage language) {
    uint32_t key = uint32_t(language) << 16 | region;
    uint32_t at = partitionPoint(0, kIntlLocaleHourCycleCount, [&](uint32_t i) {
        return kIntlLocaleHourCycles[i].key < key;
    });
    uint8_t packed = conventionsOf(region).hourCycles;
    if (at < kIntlLocaleHourCycleCount && kIntlLocaleHourCycles[at].key == key)
        packed = kIntlLocaleHourCycles[at].hourCycles;
    return PrIntlHourCycles{
        .preferred = PrHourCycle(packed & 7),
        .twelveHour = PrHourCycle((packed & 8) != 0 ? PrHourCycle_H11 : PrHourCycle_H12),
        .twentyFourHour = PrHourCycle((packed & 16) != 0 ? PrHourCycle_H24 : PrHourCycle_H23),
    };
}

PrIntlWeek prIntlRegionWeek(PrRegion region) {
    const IntlRegionConventions& conventions = conventionsOf(region);
    return PrIntlWeek{
        .firstDay = conventions.firstDay,
        .weekendStart = conventions.weekendStart,
        .weekendEnd = conventions.weekendEnd,
        .minimalDays = conventions.minimalDays,
    };
}
