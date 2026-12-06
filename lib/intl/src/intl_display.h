// The names that a locale displays for regions (UTS #35, "Locale Display Names").

#pragma once

#include "pr/locale.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns a data locale's name of a region, or the null view where it has none.
PrStringView intlRegionName(uint16_t data, PrRegion region);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
