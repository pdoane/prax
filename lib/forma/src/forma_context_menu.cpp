#include "pr/forma_context_menu.h"

#include "forma/src/forma_menu.h"

namespace pr_impl {

namespace {

// What a host keeps of its context menu: whether it is open and how far it is through animating in, and the rectangle
// that it opens from, in px of the host's viewport.
struct ContextMenuState {
    FormaFloat kept;
    PrRect anchor;
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaContextMenu(PrUiBuilder* builder, PrLayoutNode host, PrFormaContextMenu menu) {
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    prUiAddFlags(context, host, PrUiFlag_ContextMenu);
    ContextMenuState& state = ui.state<ContextMenuState>(host, FormaFloatKind_ContextMenu);
    bool& open = menu.open != nullptr ? *menu.open : state.kept.open;
    PrUiMenuRequest request{};
    bool requested = prUiMenuRequested(context, host, &request);
    if (requested) {
        open = true;
        state.anchor = request.anchor;
    }
    PrClockTime shownAt = formaShownAt(ui, state.kept, open);
    if (!open)
        return kPrLayoutNodeNone;
    // The menu hangs below the point of a click, and below the focused node for a key.
    PrAppPopupPlacement placement = formaPlacement(ui, host, PrFormaSide_Bottom, PrFormaAlign_Start, 2);
    placement.anchor = state.anchor;
    FormaMenuPanel panel{
        .from = host,
        .key = formaPortalKey(ui, host, FormaFloatKind_ContextMenu, menu.key),
        .placement = placement,
        .shownAt = shownAt,
        .name = menu.name,
        .minWidth = menu.minWidth,
        .takesFocus = true,
        .root = true,
    };
    UiElement e = formaMenuPanel(ui, panel, open);
    // The press that asks for the menu again dismisses it where it was, and opens it where the press is.
    if (requested)
        open = true;
    return e.node();
}
