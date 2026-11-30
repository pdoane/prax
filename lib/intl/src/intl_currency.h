// The currencies' names for the rest of lib/intl (intl_currency.cpp).

#pragma once

#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns a data locale's name of the currency `code`, an uppercase ISO 4217 code, or the null view where it has none.
PrStringView intlCurrencyName(uint16_t data, PrStringView code);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
