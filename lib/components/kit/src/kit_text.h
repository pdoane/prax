// Studio Kit text helpers for the kit's other widgets: labels that expose their text node, and search highlights.

#pragma once

#include "pr/kit_text.h"

#include "components/kit/src/kit.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Creates a label, as prKitLabel does, and writes the label's text node to `text`.
PrLayoutNode kitLabel(PrKit& kit, PrLayoutNode parent, const PrKitLabel& label, const PrKitTextStyle& style,
    PrLayoutNode* text);

// Highlights each occurrence of any of the `count` search words in `value`, the text of text node `text`, ignoring
// case. `folded` holds the words' foldings (prUnicodeFoldText), which prUnicodeFindFold looks for. Overlapping or
// adjacent matches merge into one highlight in the palette's text match color, so that no part of the text is painted
// twice.
void kitMarkSearch(PrKit& kit, PrLayoutNode text, PrStringView value, const PrStringView* PR_NULLABLE folded, uint32_t count);

// Returns the foldings (prUnicodeFoldText) of the `count` search `words`, in storage that `node` provides for the round
// (prUiProvide), for kitMarkSearch.
const PrStringView* PR_NULLABLE kitFoldSearch(PrKit& kit, PrLayoutNode node, const PrStringView* PR_NULLABLE words,
    uint32_t count);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
