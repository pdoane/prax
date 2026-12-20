#include "pr/forma_collapsible.h"

#include "forma/src/forma.h"

using namespace pr_impl;

PrLayoutNode prFormaCollapsible(PrUiBuilder* builder, PrLayoutNode parent, PrFormaCollapsible collapsible) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    UiElement e = ui.div(parent, collapsible.key).flexCol().gap(s.gap * 0.5f).w(uiFull());
    FormaFloat& kept = ui.state<FormaFloat>(e.node());
    bool& open = collapsible.open != nullptr ? *collapsible.open : kept.open;

    UiElement trigger = ui.div(e).flex().itemsCenter().justifyBetween().gap(s.gap).h(s.control).px(s.padding * 0.75f)
        .rounded(s.radius).medium().cursorPointer().transitionColors().pressable().focusable()
        .disabled(collapsible.disabled);
    bool disabled = trigger.isDisabled();
    if (!disabled && prUiActivated(ui.ui(), trigger.node()))
        open = !open;
    if (!disabled && trigger.hovered())
        trigger.bg(c.hover);
    formaFocusRing(trigger, t, trigger.focusVisible());
    if (disabled)
        trigger.opacity(0.5f).cursorNotAllowed();
    ui.div(trigger).minW(0).truncate().text(collapsible.label);
    formaChevron(ui, trigger.node(), open ? FormaChevron_Up : FormaChevron_Down, t.sizes.icon).textColor(c.textMuted);
    PrSemanticStateFlags expanded = open ? PrSemanticStateFlag_Expanded : PrSemanticStateFlags(0);
    trigger.semantics(PrSemanticNodeDesc{
        .role = PrSemanticRole_Button,
        .states = PrSemanticStateFlag_Expandable | expanded,
        .actions = PrSemanticActionFlag_Press,
        .name = collapsible.label,
    });

    PrClockTime shownAt = formaShownAt(ui, kept, open);
    if (!open)
        return kPrLayoutNodeNone;
    UiElement content = ui.div(e).flexCol().gap(s.gap).px(s.padding * 0.75f);
    formaEnter(content, shownAt, UiAway{.opacity = 0});
    return content.node();
}
