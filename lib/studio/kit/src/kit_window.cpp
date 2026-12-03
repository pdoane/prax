// Studio Kit's window (kit_window.h).

#include "pr/kit_window.h"

#include "pr/kit_box.h"
#include "pr/kit_panel.h"
#include "pr/kit_title_bar.h"
#include "pr/ui.h"

PrKitWindow prKitWindowFromAppFrame(const PrAppFrame* frame, const PrAppWindow* window,
        PrAppWindowDecoration decoration) {
    return PrKitWindow{
        .titleBar = frame->titleBar,
        .safeArea = frame->safeArea,
        .backdrop = frame->backdrop,
        .decoration = decoration,
        .maximized = prAppWindowState(window) == PrAppWindowState_Maximized,
    };
}

PrKitWindowParts prKitWindow(PrKit* kit, const PrKitWindow* window) {
    bool opaque = window->backdrop == PrAppWindowBackdrop_Opaque;
    PrAppInsets safe = window->safeArea;
    PrKitPanelStyle style{
        .box = {
            .overflow = PrKitOverflow_Clip,
            .padding = {safe.top, safe.right, safe.bottom, safe.left},
            .place = {.width = prKitPercent(100), .height = prKitPercent(100)},
        },
        .background = PrKitBackground(opaque ? PrKitBackground_App : PrKitBackground_None),
    };
    PrLayoutNode root = prKitPanel(kit, kPrLayoutNodeNone, {}, style);
    if (window->decoration != PrAppWindowDecoration_Custom)
        return PrKitWindowParts{.titleBar = kPrLayoutNodeNone, .content = root};
    // Without a title bar from the frame, as in fullscreen, prKitTitleBar still lays out the bar's content, in a plain
    // row.
    PrLayoutNode bar = prKitTitleBar(kit, root, {.bar = window->titleBar, .maximized = window->maximized});
    PrLayoutNode content = prKitBox(kit, root, PrKitBox{}, PrKitBoxStyle{.place = {.flex = PrKitFlex_Fill}});
    prUiSetKeyRoot(kit->ui, content);
    return PrKitWindowParts{.titleBar = bar, .content = content};
}
