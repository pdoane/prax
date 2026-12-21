// Document semantics: what a document's content means, as a semantic tree (pr/semantic.h) whose keys are the document's
// nodes, which the marks of its painted content carry (prHtmlViewSetMarking), and the actions that its nodes do as a
// user's input would. A node's key is a number that no other node of the process has had, so a key read before its node
// went names no node later.

#pragma once

#include "pr/base.h"
#include "pr/html_page.h"
#include "pr/html_view.h"
#include "pr/semantic.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// What prHtmlSemanticsAppend adds beside the structure.
enum {
    // Where the content shows, in CSS px of the viewport as painted, clipped to it, and empty for content outside it,
    // as a view shows the document, its pages included: each element's bounds, each text's own boxes, and for a node of
    // no element, as a paragraph that gathers inline content, the bounds of what it holds.
    PrHtmlSemanticsFlag_Bounds = 1u << 0,
};
typedef uint32_t PrHtmlSemanticsFlags;

// Appends the content of the page's document to `tree`, under `parent`, and gives `parent` the document's language.
// Each node's role is its ARIA role, or the role that HTML-AAM's element role mappings give its element. Reading order
// is the order of the document, with the elements that aria-owns names moved to their owner. Content that is not
// rendered, or that aria-hidden hides, is left out. A text node's key is the node, and so is a replaced element's, as
// the marks of a paint carry them, and an element's node has the element as its key. An element's node has the states
// that its element and its ARIA attributes give it (focus, disablement, checkedness, expansion, selectedness, a form
// control's value and a ranged value), and the actions that its role answers (prHtmlSemanticsAct). A PDF viewer's
// document appends its PDF's tree (pr/pdf_semantics.h) instead, below a document whose key is its body, which is the
// scope of the PDF's keys, with each page placed where it shows and the pages in the viewport read. The page's
// presentation must be up to date, as after a flush (prHtmlViewFlush).
void prHtmlSemanticsAppend(PrHtmlPage* page, PrSemanticTree* tree, PrSemanticNode parent, PrHtmlSemanticsFlags flags);

// Has the element of the page's document that `key` names do `action`, with `value` for an action that sets one, as a
// user's input to `view`, the view of the page, would: a press, a select, an expand or a collapse presses at the middle
// of the element; a focus focuses it; a new value focuses it, selects all of its text and types `value` over it; an
// increment or a decrement presses the up or the down arrow in it; and a scroll into view scrolls it into the viewport.
// The input is dispatched during the call, as events of `time`, on the clock that the application's events carry
// (prAppClock). Returns false if no element of the document has the key, as none has once the element that had it is
// gone, or the element is disabled, or an action at its middle finds the middle outside the viewport.
bool prHtmlSemanticsAct(PrHtmlPage* page, PrHtmlView* view, uint64_t key, PrSemanticActionFlags action, PrStringView value,
    PrClockTime time);

// Writes the role that the element takes in its document's semantic tree to `*role`: its node's role, or generic for an
// element that adds no node of its own. Returns false if the element is presentational, as role none makes it.
bool prHtmlSemanticsRole(const PrDomElement* element, PrSemanticRole* role);

// Returns the element's accessible name, as its node in the tree has it (accname-1.2/#mapping_additional_nd_te), with
// HTML's labels (html-aam-1.0/#accessible-name-computations-by-html-element). Its document's presentation must be up to
// date.
PrRawString prHtmlSemanticsName(const PrDomElement* element);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
