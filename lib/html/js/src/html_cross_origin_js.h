// Cross-origin objects in lib/js (html/#cross-origin-objects): the WindowProxy and the Location of a window whose
// origin is not the viewing realm's, which show only the cross-origin properties (html/#crossoriginproperties-(-o-))
// and throw a SecurityError for any other.
//
// html - https://html.spec.whatwg.org/multipage/

#pragma once

#include "pr/html.h"
#include "pr/js.h"

#include "html/js/src/html_js.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The object of `window` for script of `realm`, whose window is not same origin-domain with it
// (html/#isplatformobjectsameorigin-(-o-)): a proxy whose traps are the cross-origin internal methods. Each realm has
// its own, as it has its own cross-origin property descriptors (html/#crossoriginpropertydescriptormap), which throw
// its SecurityErrors and are its functions; it is the same object at each read while the window is its browsing
// context's.
PrJsValue htmlJsCrossOriginWindow(HtmlJsRealm* realm, PrHtmlWindow* window);

// The object of `window`'s Location for script of `realm`, as htmlJsCrossOriginWindow's is the window's.
PrJsValue htmlJsCrossOriginLocation(HtmlJsRealm* realm, PrHtmlWindow* window);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
