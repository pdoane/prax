// The document's text as its presentation shows it, for selection: where a boundary point of the DOM stands in the text
// of the layout tree's boxes and back, the text that the user can select, and the highlight that shows the document's
// selection.
//
// A boundary point is a node and an offset in UTF-16 code units or children, and a position in shown text is a text box
// and a byte of its text, which the box holds as the Text node's data, untransformed and with its white space
// uncollapsed. Only a box that shows a Text node's data holds positions: generated content and copies of boxes hold
// none, so no boundary point maps into them, and a query of positions passes them by.
//
// selection-api - https://w3c.github.io/selection-api/
// css-ui-4 - https://drafts.csswg.org/css-ui-4/#content-selection
// css-pseudo-4 - https://drafts.csswg.org/css-pseudo-4/#highlight-pseudos

#pragma once

#include "pr/css_presentation.h"
#include "pr/layout_query.h"
#include "pr/raw_string.h"
#include "pr/string_view.h"

#include "dom/src/dom_range.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns the offset in bytes of the UTF-8 text `text` at `units` UTF-16 code units from its start. An offset between
// the two units of a surrogate pair goes to the end of the pair's code point if `roundUp` is set, and to its start
// otherwise, so that a range holds every code point that it holds part of.
uint32_t cssBytesOfUnits(PrStringView text, uint32_t units, bool roundUp);

// Returns the number of UTF-16 code units of the code points of `text` that start before byte `bytes`.
uint32_t cssUnitsOfBytes(PrStringView text, uint32_t bytes);

// Returns true if the used value of the element's user-select is not none (css-ui-4/#content-selection). An editable
// element's is contain. The value auto takes the parent's used value, so the nearest value along the ancestors that is
// not auto decides.
bool cssPresentationSelectable(const PrCssPresentation* presentation, const PrDomElement* element);

// The text boxes that a query of the document's text reads.
enum {
    CssText_Document,               // the boxes that show the data of the document's Text nodes
    CssText_Selectable,             // those of them that the user can select: visible, and user-select is not none
};
typedef uint8_t CssText;

// Returns the filter that keeps the text boxes of `text`, and every box that is not text. Its context is the
// presentation.
PrLayoutNodeFilter cssPresentationTextFilter(const PrCssPresentation* presentation, CssText text);

// Writes to `out` the position in the boxes of `text` that the boundary point `at` stands at, or nearest it in the
// direction `forward` gives. A point in a Text node's data that such a box shows stands at that byte, and any other
// point at the start of the first such Text node after it, or the end of the last before it. Returns false if there is
// none, or if the nearest is past `limit`, if one is given.
bool cssPresentationTextPosition(PrCssPresentation* presentation, DomBoundary at, bool forward, CssText text,
    const DomBoundary* PR_NULLABLE limit, PrLayoutTextPosition* out);

// Writes to `out` the boundary point in a Text node's data that a position in a box showing it stands at. Returns false
// if the box shows no Text node's data.
bool cssPresentationBoundary(const PrCssPresentation* presentation, PrLayoutTextPosition at, DomBoundary* out);

// Writes to `start` and `end` the positions in the boxes of `text` that a range from `start` to `end` holds: the first
// such position at or after its start, and the last at or before its end. Returns false if the range holds none.
bool cssPresentationTextRange(PrCssPresentation* presentation, DomBoundary from, DomBoundary to, CssText text,
    PrLayoutTextPosition* start, PrLayoutTextPosition* end);

// Returns the text of the range from `from` to `to` as rendered (html/#rendered-text-collection-steps), the selectable
// text alone, as a selection's stringifier and a copy read it (selection-api/#dom-selection-stringifier). The caller
// releases the string.
PrRawString cssPresentationRangeText(PrCssPresentation* presentation, DomBoundary from, DomBoundary to);

// Notes that the document's selection changed, which the next update marks.
void cssPresentationSelectionChanged(PrCssPresentation* presentation);

// Highlights the selectable text that the document's selection holds, in the ::selection colors of the element that
// holds each Text node (css-pseudo-4/#highlight-pseudos), and removes the highlights that no longer show it. Runs on
// the thread that holds the tree, as the boxes are brought up to date, if the selection or the boxes changed.
void cssPresentationMarkSelection(PrCssPresentation* presentation, bool boxesChanged);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
