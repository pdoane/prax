// The Intl binding's durations (intl_js_duration.cpp).

#pragma once

#include "intl/js/src/intl_js_shared.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Defines Intl.DurationFormat on `intl`.
void intlBindDurations(PrJsRealm* realm, IntlRealm* data, PrJsObject* intl);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
