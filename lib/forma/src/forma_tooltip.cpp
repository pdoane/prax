#include "pr/forma_tooltip.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// How long the pointer rests on an anchor before its tooltip shows, in milliseconds.
constexpr double kRest = 500;

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaTooltip(PrUiBuilder* builder, PrLayoutNode anchor, PrFormaTooltip tooltip) {
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    prUiDescribes(context, anchor, tooltip.text);
    // A dismissed tooltip stays hidden until neither the pointer nor the focus is on the anchor.
    FormaFloat& kept = ui.state<FormaFloat>(anchor, FormaFloatKind_Tooltip);
    bool rested = prUiIsHoveredFor(context, anchor, kRest) && !prUiIsPressed(context, anchor, 0);
    bool focused = prUiIsFocusVisible(context, anchor);
    if (!prUiIsHovered(context, anchor) && !prUiIsFocusWithin(context, anchor))
        kept.dismissed = false;
    if (kept.shown && prUiKeyPressed(context, anchor, PrAppKey_Escape, 0))
        kept.dismissed = true;
    bool shows = !kept.dismissed && (rested || focused);
    PrClockTime shownAt = formaShownAt(ui, kept, shows);
    if (!shows)
        return kPrLayoutNodeNone;
    const PrFormaTokens& t = formaTokens(ui, anchor);
    const PrFormaColors& c = t.colors;
    UiElement tip = ui.tooltip(anchor, formaPortalKey(ui, anchor, FormaFloatKind_Tooltip, tooltip.key),
        formaPlacement(ui, anchor, tooltip.side, PrFormaAlign_Center, 6));
    tip.px(8).py(4).rounded(t.sizes.radius).bg(c.text).textColor(c.canvas).textSize(t.sizes.textSmall).normal()
        .whitespaceNowrap();
    formaEnter(tip, shownAt, UiAway{.opacity = 0});
    tip.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Tooltip});
    if (tooltip.shortcut.size == 0) {
        tip.text(tooltip.text);
        return tip.node();
    }
    tip.flex().itemsCenter().gap(t.sizes.gap);
    ui.div(tip).text(tooltip.text);
    ui.div(tip).opacity(0.6f).tracking(0.5f).text(tooltip.shortcut);
    return tip.node();
}
