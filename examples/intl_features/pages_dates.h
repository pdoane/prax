// The pages of dates: the moment now in the locale's patterns, ranges of moments, relative times, and durations.

#pragma once

#include "examples/intl_features/features.h"

PR_ASSUME_NONNULL_BEGIN

namespace intl_features {

// Now in the local zone, in the locale's date and time styles or the fields that the user chooses, in a calendar and an
// hour cycle, with the pattern that the format resolves.
void pageDates(Features& f, UiBuilder& ui, PrLayoutNode page);

// The range from now to a moment an hour, a day, a month or a year later, each part with the end that it belongs to.
void pageDateRanges(Features& f, UiBuilder& ui, PrLayoutNode page);

// A number of a unit of time before or after now, and the locale's phrases of the times nearest now.
void pageRelativeTimes(Features& f, UiBuilder& ui, PrLayoutNode page);

// A duration of days through milliseconds in a style, and in every style.
void pageDurations(Features& f, UiBuilder& ui, PrLayoutNode page);

} // namespace intl_features

PR_ASSUME_NONNULL_END
