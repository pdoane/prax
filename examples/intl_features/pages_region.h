// The pages of regions: the conventions of the locale's region, and the time zones.

#pragma once

#include "examples/intl_features/features.h"

PR_ASSUME_NONNULL_BEGIN

namespace intl_features {

// The region whose conventions the locale follows, its calendars, hour cycle and week, the locale's text, and the
// region's time zones.
void pageRegion(Features& f, UiBuilder& ui, PrLayoutNode page);

// The local zone, a zone that the user chooses from the list, its offset and clock, and its changes of offset this
// year.
void pageTimeZones(Features& f, UiBuilder& ui, PrLayoutNode page);

} // namespace intl_features

PR_ASSUME_NONNULL_END
