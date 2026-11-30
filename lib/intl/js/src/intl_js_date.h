// The Intl binding's dates (intl_js_date.cpp).

#pragma once

#include "intl/js/src/intl_js_shared.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Defines Intl.DateTimeFormat on `intl`, and replaces Date's toLocaleString, toLocaleDateString and toLocaleTimeString
// with methods that format with it.
void intlBindDates(PrJsRealm* realm, IntlRealm* data, PrJsObject* intl);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
