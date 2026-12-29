#include "pr/forma_popover.h"

#include "forma/src/forma.h"

using namespace pr_impl;

PrLayoutNode prFormaPopover(PrUiBuilder* builder, PrLayoutNode trigger, PrFormaPopover popover) {
    UiBuilder ui(builder);
    FormaFloat& kept = ui.state<FormaFloat>(trigger, FormaFloatKind_Popover);
    bool& open = popover.open != nullptr ? *popover.open : kept.open;
    if (prUiActivated(ui.ui(), trigger))
        open = !open;
    prUiOpens(ui.ui(), trigger, PrSemanticPopup_Dialog, open);
    PrClockTime shownAt = formaShownAt(ui, kept, open);
    if (!open)
        return kPrLayoutNodeNone;
    const PrFormaTokens& t = formaTokens(ui, trigger);
    UiElement content = ui.popup({
        .from = trigger,
        .key = formaPortalKey(ui, trigger, FormaFloatKind_Popover, popover.key),
        .anchor = trigger,
        .placement = formaPlacement(ui, trigger, popover.side, popover.align, 6),
    });
    formaPanel(content, t);
    formaEnter(content, shownAt, kFormaPanelAway);
    content.flexCol().gap(t.sizes.gap).p(t.sizes.padding + 2);
    if (popover.width > 0)
        content.w(popover.width);
    content.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Dialog, .name = popover.name});
    prUiControls(ui.ui(), trigger, content.node());
    // The round that dismisses the popover still shows it, and the next closes it.
    if (content.dismissed(trigger))
        open = false;
    return content.node();
}
