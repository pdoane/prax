// Studio Kit's window: the root of a window's tree. It lies on the app background and holds the window's title bar and
// the application's content.

#pragma once

#include "pr/app.h"
#include "pr/base.h"
#include "pr/kit.h"
#include "pr/layout_tree.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The window's title bar, as its frame reports it (PrAppFrame), for a window whose decoration is Custom, so that the
// application draws the title bar. `maximized` is true if the window is maximized, so that the title bar shows a
// restore button. A window whose decoration is the system's needs none of it.
typedef struct PrKitWindow {
    PrAppTitleBar titleBar;
    PrAppWindowDecoration decoration;
    bool maximized;
} PrKitWindow;

// Returns the title bar of `window` that its frame `frame` reports, for a window created with `decoration`.
PrKitWindow prKitWindowFromAppFrame(const PrAppFrame* frame, const PrAppWindow* window,
    PrAppWindowDecoration decoration);

// The nodes that prKitWindow creates: the row of the custom title bar that holds the application's controls
// (prKitTitleBar), or kPrLayoutNodeNone without a custom title bar, and the node that holds the application's content.
typedef struct PrKitWindowParts {
    PrLayoutNode titleBar;
    PrLayoutNode content;
} PrKitWindowParts;

// Creates the root of the window's tree: a panel that fills the viewport and pads its content to the window's safe area
// (prUiSafeArea). The panel lies on the app background, which reaches under the system's bars. Over a backdrop other
// than Opaque (prUiBackdrop), the panel has no background, so that the backdrop shows. With a custom title bar, the bar
// is at the top of the panel and the content fills the rest. The content is then the key root, which receives keys
// while nothing has focus (prUiSetKeyRoot). Call first in each round.
PrKitWindowParts prKitWindow(PrKit* kit, PrKitWindow window);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
