// The pages of numbers: decimals and percents in each notation, currencies, units, and ranges of each.

#pragma once

#include "examples/intl_features/features.h"

PR_ASSUME_NONNULL_BEGIN

namespace intl_features {

// A number that the user types, formatted with the options that the page chooses, and in each notation.
void pageNumbers(Features& f, UiBuilder& ui, PrLayoutNode page);

// An amount of a currency that the user names, in each display and sign.
void pageCurrency(Features& f, UiBuilder& ui, PrLayoutNode page);

// A measure of a unit, or of a unit per another, in each display.
void pageUnits(Features& f, UiBuilder& ui, PrLayoutNode page);

// A range of decimals, amounts or measures, with each part's end of the range.
void pageRanges(Features& f, UiBuilder& ui, PrLayoutNode page);

} // namespace intl_features

PR_ASSUME_NONNULL_END
