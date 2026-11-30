// The pages of locales: the identifier and what it resolves to, and the plural rules of its language.

#pragma once

#include "examples/intl_features/features.h"

PR_ASSUME_NONNULL_BEGIN

namespace intl_features {

// The identifier as typed, its canonical form and likely subtags, its parts and keywords, and the data that it resolves
// to.
void pageLocale(Features& f, UiBuilder& ui, PrLayoutNode page);

// The plural categories of the locale's language, the categories of a number that the user types, and of numbers that
// tell languages' rules apart.
void pagePlurals(Features& f, UiBuilder& ui, PrLayoutNode page);

} // namespace intl_features

PR_ASSUME_NONNULL_END
