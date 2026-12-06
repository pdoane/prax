// The pages of text: lists of items, the names of languages, regions, scripts, currencies, calendars and the fields of
// dates, segments of text, and words sorted in the locale's order.

#pragma once

#include "examples/intl_features/features.h"

PR_ASSUME_NONNULL_BEGIN

namespace intl_features {

// Items joined in the locale's patterns of a type of list and a style, and in every type and style.
void pageLists(Features& f, UiBuilder& ui, PrLayoutNode page);

// The locale's name of a code of a type, in a style, and its names of sample codes of the type.
void pageDisplayNames(Features& f, UiBuilder& ui, PrLayoutNode page);

// Text divided into grapheme clusters, words or sentences, each segment a chip, the words that are word-like marked.
void pageSegments(Features& f, UiBuilder& ui, PrLayoutNode page);

// Words sorted by one of the locale's collations, with a sensitivity and its options, the words that compare equal
// grouped.
void pageCollation(Features& f, UiBuilder& ui, PrLayoutNode page);

} // namespace intl_features

PR_ASSUME_NONNULL_END
