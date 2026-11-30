// The data locales of the available locales (intl.cpp).

#pragma once

#include "pr/intl.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns the data locale of an available locale, or kIntlRootLocale for a missing one (kPrIntlLocaleMissing).
uint16_t intlDataLocale(PrIntlLocale locale);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
