// HTML views: the part that a view takes in the rendering updates of the window that it shows (pr/html_view.h).

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A view's state, which a public view (PrHtmlView) is.
struct HtmlView;

// Returns true if the view has something that only a rendering update shows: input that it applies as an update starts,
// offsets that its compositor scrolled to, or a change of how it shows the documents. A view whose document has nothing
// to show, as when it is render-blocked, wants none: what ends that changes the document, which asks for one.
bool htmlViewWantsFrame(HtmlView* view);

// Called as a rendering update of the view's window starts, before its steps run, to apply what the view took in since
// the last: the offsets that its compositor scrolled to, whose scroll events the update fires, the pointer's moves, and
// a caret that the user moved, which the update's scroll steps bring into view.
void htmlViewBeginFrame(HtmlView* view);

// Called once the update has settled each document that it renders, to record the documents and commit them to the
// compositor together, as one frame.
void htmlViewPresent(HtmlView* view);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
