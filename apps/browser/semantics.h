// Semantics: the window's semantic tree (pr/semantic.h), which composes the chrome's with the active tab's page's, and
// the actions on its nodes.
//
// The chrome's tree comes from its UI context on the window's thread. The page's lives on the page's thread: a request
// for the window's tree, or an action on a node of the page, is posted there, and its answer comes back to the window's
// thread, which a wake takes (semanticsRefresh). The page's tree is a scope below the chrome's page box, whose node is
// the document, with its bounds placed where the box shows the page at the tab's zoom. A node of the page is addressed
// through that scope, and the others are the chrome's.

#pragma once

#include "pr/base.h"

#include "apps/browser/browser.h"

PR_ASSUME_NONNULL_BEGIN

namespace browser {

using namespace pr;

// Sets the window's semantics (prAppWindowSetSemantics), once the window is open.
void semanticsOpen(Browser& b);

// Answers, on the window's thread, each request that the page's thread answered since the last call.
void semanticsRefresh(Browser& b);

// Answers each request that is still pending with what the window's thread knows, once the page's thread has stopped: a
// tree without the page's, and an action that was not done.
void semanticsClose(Browser& b);

} // namespace browser

PR_ASSUME_NONNULL_END
