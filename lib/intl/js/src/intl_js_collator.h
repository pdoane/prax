// The Intl binding's comparison and case mapping of strings (intl_js_collator.cpp).

#pragma once

#include "intl/js/src/intl_js_shared.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Defines Intl.Collator on `intl`, and replaces String's localeCompare with a method that compares with it.
void intlBindCollators(PrJsRealm* realm, IntlRealm* data, PrJsObject* intl);

// Replaces String's toLocaleLowerCase and toLocaleUpperCase with methods that map in a locale's language.
void intlBindCases(PrJsRealm* realm);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
