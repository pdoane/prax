// The window's members in lib/js that are objects of their own: Location, History, Navigator, Screen, Crypto and
// Storage, with the events of history, and the window's attributes of its browsing context and viewport.
//
// html - https://html.spec.whatwg.org/multipage/
// cssom-view-1 - https://drafts.csswg.org/cssom-view-1/
// webcrypto-2 - https://w3c.github.io/webcrypto/

#pragma once

#include "html/js/src/html_js.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Throws the error of a navigation that setting a location (prHtmlWindowSetLocation) could not begin, and returns
// false, or returns true for one that it began.
bool htmlJsLocationStatus(PrJsRealm* realm, PrStatus status);

// Defines the interfaces in a window's realm, and their members of Window and Document.
void htmlJsDefineWindowMembers(HtmlJsRealm* realm);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
