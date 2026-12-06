// Collation within lib/intl: the comparison by elements alone, which the fast comparisons must agree with.

#pragma once

#include "pr/intl_collator.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A collator's state, which PrIntlCollator is.
struct IntlCollator;

// Compares `a` and `b` as prIntlCollatorCompare does, by the elements of each string's characters alone, without the
// collator's table and cache of characters.
int intlCollatorCompareElements(IntlCollator* collator, PrStringView a, PrStringView b);

// Returns a collator's state.
inline IntlCollator* intlCollatorOf(PrIntlCollator* collator) {
    return PR_POINTER_CAST(IntlCollator*, collator);
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
