// The members that HTML gives Document and ShadowRoot in lib/js: the document's collections, its focus and visibility,
// its stream of markup (open, write and close), its domain, cookie and referrer, and its body's legacy colors.
//
// html - https://html.spec.whatwg.org/multipage/

#pragma once

#include "html/js/src/html_js.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Extends the realm's Document and ShadowRoot with HTML's members.
void htmlJsDefineDocumentMembers(HtmlJsRealm* realm);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
