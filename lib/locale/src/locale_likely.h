// Likely subtags (UTS #35, "Likely Subtags"), which lib/locale/src/locale.cpp resolves tags with and
// lib/locale/src/locale_id.cpp maximizes and minimizes identifiers with.

#pragma once

#include "pr/locale.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns the maximized locale of the first key that the likely subtags give a match for, or zero if none does. The
// keys tried, in order, are: language, script and region; language and region; language and script; language; and und
// with the script, if there is a script. A language of None tries only the last.
PrLocale localeLikelyMatch(PrLanguage language, PrScript script, PrRegion region);

// Returns the locale with its likely script and region filled in where it lacks them, and its language if it is und,
// from the match that localeLikelyMatch finds. The locale's own subtags take precedence over those of the match.
PrLocale localeMaximize(PrLanguage language, PrScript script, PrRegion region);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
