// The collations of locales: the orders that CLDR gives a locale's language beside its standard order and the order of
// searching, which every locale has.
//
// uts35 - https://www.unicode.org/reports/tr35/tr35-collation.html

#pragma once

#include "pr/base.h"
#include "pr/intl.h"
#include "pr/locale_preferences.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Writes up to `capacity` of a locale's collations to `out`, in the order of their types, and returns their total. A
// missing locale (kPrIntlLocaleMissing) has root's.
uint32_t prIntlLocaleCollations(PrIntlLocale locale, PrCollation* PR_NULLABLE out, uint32_t capacity);

// Writes up to `capacity` of the collations that any locale has to `out`, in the order of their types, and returns
// their total.
uint32_t prIntlCollations(PrCollation* PR_NULLABLE out, uint32_t capacity);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
