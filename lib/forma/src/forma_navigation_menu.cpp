#include "pr/forma_navigation_menu.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// How long the pointer rests on a trigger before its panel opens, and how long a panel stays once the pointer leaves it
// and its trigger, in milliseconds.
constexpr double kRest = 200;
constexpr double kLinger = 300;

// What a navigation menu keeps: the trigger whose panel is open, by its place among the entries plus one, or 0 for
// none, how many entries the round has created, which of the last round's entries are triggers, by bit, the first 64,
// the open panel, whether the keys opened it, so that the pointer leaving does not close it, whether the pointer has
// left, and when.
struct NavigationState {
    uint32_t open;
    uint32_t made;
    uint64_t triggers;
    PrLayoutNode panel;
    bool byKeys;
    bool leaving;
    PrClockTime leftAt;
};

// What a navigation menu provides to its links and triggers: the menu, which keeps their state.
struct NavigationContext {
    PrLayoutNode menu;
};

// Notes the next entry of the menu, which is a trigger or a link, and returns its place among the entries.
uint32_t noteEntry(NavigationState& state, bool trigger) {
    uint32_t index = state.made++;
    if (index < 64) {
        uint64_t bit = uint64_t(1) << index;
        state.triggers = trigger ? state.triggers | bit : state.triggers & ~bit;
    }
    return index;
}

// Styles `e` as a link or a trigger of a navigation menu.
void entryLook(UiElement& e, const PrFormaTokens& t, bool lit) {
    const PrFormaSizes& s = t.sizes;
    e.flex().itemsCenter().gap(4).h(s.control).px(s.padding).rounded(s.radius).medium().whitespaceNowrap()
        .cursorPointer().transitionColors().pressable().focusable();
    if (lit || e.hovered())
        e.bg(formaOver(t.colors.hover, t.colors.surface));
    formaFocusRing(e, t, e.focusVisible());
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaNavigationMenu(PrUiBuilder* builder, PrLayoutNode parent, PrFormaNavigationMenu menu) {
    UiBuilder ui(builder);
    UiElement e = ui.div(parent, menu.key).flex().wFit().itemsCenter().gap(2);
    e.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Navigation, .name = menu.name});
    NavigationState& state = ui.state<NavigationState>(e.node());
    state.made = 0;
    // While a panel is open, the pointer entering another trigger opens its panel. The menu decides before any entry is
    // built, from the entries that the last round committed, which its children still are, so that no round shows the
    // panel that the pointer left.
    if (state.open != 0) {
        PrLayoutTree* tree = ui.tree();
        uint32_t index = 0;
        for (PrLayoutNode entry = prLayoutNodeFirstChild(tree, e.node()); entry != kPrLayoutNodeNone;
                entry = prLayoutNodeNextSibling(tree, entry), ++index) {
            bool trigger = index < 64 && (state.triggers & (uint64_t(1) << index)) != 0;
            if (trigger && index + 1 != state.open && prUiIsEntered(ui.ui(), entry)) {
                state.open = index + 1;
                state.byKeys = false;
                state.leaving = false;
                break;
            }
        }
    }
    ui.provide<NavigationContext>(e.node()) = NavigationContext{.menu = e.node()};
    return e.node();
}

PrLayoutNode prFormaNavigationLink(PrUiBuilder* builder, PrLayoutNode menu, PrFormaNavigationLink link) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, menu);
    const NavigationContext* nav = ui.context<NavigationContext>(menu);
    PR_ASSERT(nav != nullptr);
    noteEntry(ui.state<NavigationState>(nav->menu), false);
    UiElement e = ui.div(menu, link.key);
    entryLook(e, t, link.current);
    e.textColor(t.colors.text).text(link.label);
    e.semantics(PrSemanticNodeDesc{
        .role = PrSemanticRole_Link,
        .current = PrSemanticCurrent(link.current ? PrSemanticCurrent_Page : PrSemanticCurrent_None),
        .actions = PrSemanticActionFlag_Press,
        .name = link.label,
    });
    return e.node();
}

PrLayoutNode prFormaNavigationTrigger(PrUiBuilder* builder, PrLayoutNode menu, PrFormaNavigationTrigger trigger) {
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    const PrFormaTokens& t = formaTokens(ui, menu);
    const NavigationContext* nav = ui.context<NavigationContext>(menu);
    PR_ASSERT(nav != nullptr);
    NavigationState& state = ui.state<NavigationState>(nav->menu);
    uint32_t index = noteEntry(state, true) + 1;
    UiElement e = ui.div(menu, trigger.key);
    PrLayoutNode node = e.node();
    bool open = state.open == index;
    entryLook(e, t, open);
    e.textColor(t.colors.text);
    ui.div(e).text(trigger.label);
    formaChevron(ui, node, FormaChevron_Down, t.sizes.icon * 0.85f).textColor(t.colors.textMuted)
        .transitionTransform().rotate(open ? 180 : 0);

    // A press opens and closes the panel, and Enter, Space and Down, which leave focus visible, open it with focus in
    // it.
    bool keys = prUiKeyPressed(context, node, PrAppKey_Down, 0);
    if (prUiActivated(context, node)) {
        keys = keys || e.focusVisible();
        open = !open || keys;
    }
    open = open || keys;
    if (keys)
        state.byKeys = true;
    // The pointer resting on the trigger opens its panel, and on another trigger while a panel is open, opens its own.
    bool hovered = prUiIsHovered(context, node);
    if (!open && state.open == 0 && prUiIsHoveredFor(context, node, kRest)) {
        open = true;
        state.byKeys = false;
    }
    // A panel that the pointer opened lingers once the pointer leaves it and its trigger.
    if (open && !state.byKeys) {
        bool over = hovered || (state.panel != kPrLayoutNodeNone && prUiIsHovered(context, state.panel));
        if (over) {
            state.leaving = false;
        } else {
            if (!state.leaving)
                state.leftAt = ui.time();
            state.leaving = true;
            PrClockTime end = state.leftAt + kLinger;
            if (ui.time() >= end)
                open = false;
            else
                prUiRequestMotionAt(context, node, end);
        }
    }
    if (open && prUiKeyPressed(context, node, PrAppKey_Escape, 0))
        open = false;

    FormaFloat& kept = ui.state<FormaFloat>(node, FormaFloatKind_Navigation);
    PrClockTime shownAt = formaShownAt(ui, kept, open);
    prUiOpens(context, node, PrSemanticPopup_None, open);
    e.semantics(PrSemanticNodeDesc{
        .role = PrSemanticRole_Button,
        .actions = PrSemanticActionFlag_Press,
        .name = trigger.label,
    });
    if (!open) {
        if (state.open == index) {
            state.open = 0;
            state.panel = kPrLayoutNodeNone;
            state.leaving = false;
        }
        return kPrLayoutNodeNone;
    }
    state.open = index;
    UiElement panel = ui.popup({
        .from = node,
        .key = formaPortalKey(ui, node, FormaFloatKind_Navigation, trigger.key),
        .anchor = node,
        .placement = formaPlacement(ui, node, PrFormaSide_Bottom, PrFormaAlign_Start, 6),
        .takesFocus = state.byKeys,
    });
    formaPanel(panel, t);
    formaEnter(panel, shownAt, kFormaPanelAway);
    panel.flexCol().gap(2).p(8);
    if (trigger.width > 0)
        panel.w(trigger.width);
    panel.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Group, .name = trigger.label});
    prUiControls(context, node, panel.node());
    // The round that goes to a place, or dismisses the panel, still shows it, and the next closes it.
    if (panel.dismissed(node) || prUiActivatedWithin(context, panel.node()))
        state.open = 0;
    state.panel = panel.node();
    return panel.node();
}

PrLayoutNode prFormaNavigationItem(PrUiBuilder* builder, PrLayoutNode panel, PrFormaNavigationItem item) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, panel);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    UiElement e = ui.div(panel, item.key).flexCol().gap(4).p(s.padding * 0.75f).rounded(s.radius).cursorPointer()
        .transitionColors().pressable().focusable();
    if (item.current || e.hovered() || e.focused())
        e.bg(formaOver(c.hover, c.surface));
    formaFocusRing(e, t, e.focusVisible());
    ui.div(e).medium().textColor(c.text).leadingSnug().text(item.title);
    if (item.description.size > 0)
        ui.div(e).textSize(s.textSmall).textColor(c.textMuted).leadingSnug().text(item.description);
    e.semantics(PrSemanticNodeDesc{
        .role = PrSemanticRole_Link,
        .current = PrSemanticCurrent(item.current ? PrSemanticCurrent_Page : PrSemanticCurrent_None),
        .actions = PrSemanticActionFlag_Press,
        .name = item.title,
        .description = item.description,
    });
    return e.node();
}
