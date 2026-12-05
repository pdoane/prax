// HTML's elements in lib/js: HTMLElement's members, with HTMLOrSVGElement's, which the elements of other namespaces
// share, and DOMStringMap.
//
// html - https://html.spec.whatwg.org/multipage/
// cssom-view-1 - https://drafts.csswg.org/cssom-view-1/

#pragma once

#include "html/js/src/html_js.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The internal values of an element's wrapper, after the CSSOM's: its dataset, and then the [SameObject] members of the
// interfaces of particular elements.
constexpr uint32_t kHtmlJsElementDataset = kPrCssJsInternalCount;
constexpr uint32_t kHtmlJsElementInternalCount = kPrCssJsInternalCount + 1;

// Makes the engine's classes of the interfaces of particular elements.
void htmlJsElementClasses(HtmlJsEngine* engine);

// The class of an HTML element's wrapper: its interface's, or HTMLElement's.
const PrJsHostClass* htmlJsElementClass(HtmlJsEngine* engine, PrDomElement* element);

// Gives the elements of other namespaces that the realm defines what HTML gives them: MathMLElement the members that
// HTML's elements share with it, HTMLOrSVGElement's and GlobalEventHandlers', and MathMLAnchorElement
// HTMLHyperlinkElementUtils' and target.
void htmlJsDefineForeignElements(HtmlJsRealm* realm);

// Defines HTMLElement, the interfaces of particular elements, and DOMStringMap in a window's realm.
void htmlJsDefineElements(HtmlJsRealm* realm);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
