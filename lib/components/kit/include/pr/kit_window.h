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

// The parts of a window around the application's content, as the window's frame reports them (PrAppFrame): its title
// bar, safe area and backdrop. `decoration` is the window's decoration: with Custom, the application draws the title
// bar. `maximized` is true if the window is maximized, so that the title bar shows a restore button.
typedef struct PrKitWindow {
    PrAppTitleBar titleBar;
    PrAppInsets safeArea;
    PrAppWindowBackdrop backdrop;
    PrAppWindowDecoration decoration;
    bool maximized;
} PrKitWindow;

// Returns the parts of `window` that its frame `frame` reports, for a window created with `decoration`.
PrKitWindow prKitWindowFromAppFrame(const PrAppFrame* frame, const PrAppWindow* window,
    PrAppWindowDecoration decoration);

// The nodes that prKitWindow creates: the row of the custom title bar that holds the application's controls
// (prKitTitleBar), or kPrLayoutNodeNone without a custom title bar, and the node that holds the application's content.
typedef struct PrKitWindowParts {
    PrLayoutNode titleBar;
    PrLayoutNode content;
} PrKitWindowParts;

// Creates the root of the window's tree: a panel that fills the viewport and pads its content to the safe area. The
// panel lies on the app background, which reaches under the system's bars. Over a backdrop other than Opaque, the panel
// has no background, so that the backdrop shows. With a custom title bar, the bar is at the top of the panel and the
// content fills the rest. The content is then the key root, which receives keys while nothing has focus
// (prUiSetKeyRoot). Call first in each round.
PrKitWindowParts prKitWindow(PrKit* kit, const PrKitWindow* window);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
