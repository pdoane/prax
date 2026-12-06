// What lib/intl's tests share: whether the build keeps the data of the languages that a case formats in, which a build
// of some languages leaves out (PR_INTL_LANGUAGES), so that the case runs in every build that keeps them.

#pragma once

#include "pr/intl.h"

#include "tools/harness/test.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns whether the build keeps the data of each of `languages`, each a language subtag: whether it is an available
// locale's tag.
template <typename... Languages>
bool intlKeeps(Languages... languages) {
    const char* names[] = {languages...};
    for (const char* name : names) {
        PrIntlLocale locale = prIntlLocaleFromId(name);
        if (locale == kPrIntlLocaleMissing || prIntlLocaleTag(locale) != PrStringView(name))
            return false;
    }
    return true;
}

// A case's decorator that skips it in a build that leaves out any of `languages`.
template <typename... Languages>
doctest::skip intlNeeds(Languages... languages) {
    return doctest::skip(!intlKeeps(languages...));
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
