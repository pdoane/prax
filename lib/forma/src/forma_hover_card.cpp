#include "pr/forma_hover_card.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// How long the pointer rests on an anchor before its card shows, and how long the card stays once the pointer has left
// it and its anchor, in milliseconds.
constexpr double kRest = 600;
constexpr double kLinger = 300;

// What a hover card keeps between rounds: its content, whether it is open, and since when the pointer has been off it
// and its anchor while it is open, if it has.
struct HoverCardState {
    PrLayoutNode card;
    bool open;
    bool leaving;
    PrClockTime leftAt;
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaHoverCard(PrUiBuilder* builder, PrLayoutNode anchor, PrFormaHoverCard card) {
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    FormaFloat& kept = ui.state<FormaFloat>(anchor, FormaFloatKind_HoverCard);
    HoverCardState& state = ui.state<HoverCardState>(anchor);
    bool focused = prUiIsFocusVisible(context, anchor);
    bool overCard = state.card != kPrLayoutNodeNone && prUiIsHovered(context, state.card);
    bool over = prUiIsHovered(context, anchor) || overCard;
    // A dismissed card stays hidden until neither the pointer nor the focus is on the anchor.
    if (!prUiIsHovered(context, anchor) && !prUiIsFocusWithin(context, anchor))
        kept.dismissed = false;
    if (state.open && prUiKeyPressed(context, anchor, PrAppKey_Escape, 0))
        kept.dismissed = true;
    if (!state.open && (prUiIsHoveredFor(context, anchor, kRest) || focused))
        state.open = true;
    // The card lingers once the pointer leaves, so that it can cross from the anchor to the card.
    if (state.open && (over || focused)) {
        state.leaving = false;
    } else if (state.open) {
        if (!state.leaving)
            state.leftAt = ui.time();
        state.leaving = true;
        PrClockTime end = state.leftAt + kLinger;
        if (ui.time() >= end)
            state.open = false;
        else
            prUiRequestMotionAt(context, anchor, end);
    }
    if (kept.dismissed)
        state.open = false;
    PrClockTime shownAt = formaShownAt(ui, kept, state.open);
    if (!state.open) {
        state = HoverCardState{};
        return kPrLayoutNodeNone;
    }
    const PrFormaTokens& t = formaTokens(ui, anchor);
    UiElement content = ui.popup({
        .from = anchor,
        .key = formaPortalKey(ui, anchor, FormaFloatKind_HoverCard, card.key),
        .anchor = anchor,
        .placement = formaPlacement(ui, anchor, card.side, card.align, 6),
        .takesFocus = false,
    });
    formaPanel(content, t);
    formaEnter(content, shownAt, kFormaPanelAway);
    content.flexCol().gap(t.sizes.gap).p(t.sizes.padding + 2);
    if (card.width > 0)
        content.w(card.width);
    state.card = content.node();
    return content.node();
}
