// The Intl binding's display names (intl_js_display.cpp).

#pragma once

#include "intl/js/src/intl_js_shared.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Defines Intl.DisplayNames on `intl`.
void intlBindDisplayNames(PrJsRealm* realm, IntlRealm* data, PrJsObject* intl);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
