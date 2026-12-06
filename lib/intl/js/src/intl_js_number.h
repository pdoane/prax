// The Intl binding's number services (intl_js_number.cpp).

#pragma once

#include "intl/js/src/intl_js_shared.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Defines Intl.NumberFormat and Intl.PluralRules on `intl`, and replaces Number's and BigInt's toLocaleString with
// methods that format with them.
void intlBindNumbers(PrJsRealm* realm, IntlRealm* data, PrJsObject* intl);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
