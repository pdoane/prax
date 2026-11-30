// Plural rules within lib/intl: the selection of numbers that lib/intl rounds itself.

#pragma once

#include "pr/intl_plural.h"

#include "intl/src/intl_decimal.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Sets `*out` to the category of a number rounded in integer arithmetic, as the locale's rules of `type` select it, and
// returns whether its operands fit; otherwise the caller selects by its text (prIntlPluralSelect).
bool intlPluralSelectInteger(PrIntlLocale locale, PrIntlPluralType type, const IntlRoundedInteger& rounded,
    PrIntlPluralCategory* out);

// Returns the category of a rounded number written with the compact exponent `exponent`, as the locale's rules of
// `type` select it from its digits (prIntlPluralSelect).
PrIntlPluralCategory intlPluralSelectRounded(PrIntlLocale locale, PrIntlPluralType type, const IntlRounded& rounded,
    int32_t exponent);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
