// The CSSOM in lib/js: style sheets, their rules and rule lists, and declaration blocks, bound to a realm whose DOM is
// bound (pr/dom_js.h), with an element's style and a style element's sheet.
//
// A sheet that a node owns, and its rules, live by the node's tree, as the node's own wrapper does, so what script
// stores on any of them lasts while script reaches any node of the tree. A sheet that no node owns lives by itself. A
// rule list and a declaration block live by what owns them: a sheet, a rule or an element.

#pragma once

#include "pr/css.h"
#include "pr/css_view.h"
#include "pr/dom_js.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The binding of one realm, which outlives its heap.
typedef struct PrCssJs PrCssJs;

// The internal values of a node's wrapper that the DOM binding and the CSSOM's keep (prJsWrapperInternal). Bindings
// that build on the CSSOM's keep theirs from this index on.
PR_CONSTANT uint32_t kPrCssJsInternalCount = kPrDomJsInternalCount + 2;

// Binds the CSSOM's interfaces to the realm of `dom`, and extends its Element with the members that CSS gives every
// element.
PrCssJs* prCssJsCreate(PrDomJs* dom);

// Extends `interface`, one that includes ElementCSSInlineStyle (cssom-1/#elementcssinlinestyle) as HTMLElement,
// SVGElement and MathMLElement do, with style and attributeStyleMap.
void prCssJsDefineInlineStyle(PrCssJs* binding, PrStringView interface);

// Returns a new wrapper of the element's computed style (prCssElementComputedStyle), in the current scope, as
// getComputedStyle does (cssom-1/#dom-window-getcomputedstyle). The wrapper keeps the element alive.
PrJsValue prCssJsComputedStyle(PrCssJs* binding, PrDomElement* element, PrStringView pseudoElement);

// Returns the wrapper of a style sheet, in the current scope, or null for none, as the sheet of LinkStyle gives it
// (cssom-1/#dom-linkstyle-sheet), which the interfaces of the elements that own sheets include.
PrJsValue prCssJsStyleSheet(PrCssJs* binding, PrCssStyleSheet* PR_NULLABLE sheet);

// Reads the arguments of a scroll method of an element or a window (cssom-view-1/#dom-element-scroll): an x and a y, or
// an optional ScrollToOptions. Returns false with the exception pending.
bool prCssJsScrollToOptionsRead(PrJsCall* call, PrCssScrollToOptions* out);

// Returns a new promise of a scroll method, which every scroll fulfills at once with undefined, or which rejects with
// the pending exception, which it takes, if `scrolled` is false.
PrJsObject* prCssJsScrollPromise(PrJsRealm* realm, bool scrolled);

// Frees the binding, after its heap is destroyed.
void prCssJsDestroy(PrCssJs* PR_NULLABLE binding);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
