// The Intl binding's lists and relative times (intl_js_list.cpp).

#pragma once

#include "intl/js/src/intl_js_shared.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Defines Intl.ListFormat on `intl`.
void intlBindLists(PrJsRealm* realm, IntlRealm* data, PrJsObject* intl);

// Defines Intl.RelativeTimeFormat on `intl`.
void intlBindRelativeTimes(PrJsRealm* realm, IntlRealm* data, PrJsObject* intl);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
