#include "pr/forma_menubar.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// What a menubar keeps: the title whose menu is open, by its place among the titles plus one, or 0 for none, how many
// titles the last round created, and which of them are disabled, by bit, the first 64.
struct MenubarState {
    uint32_t open;
    uint32_t count;
    uint32_t made;
    uint64_t disabled;
};

// What a menubar provides to its titles: the bar, which keeps their state.
struct MenubarContext {
    PrLayoutNode bar;
};

// Returns true if the last round's title at `index` was disabled.
bool titleOff(const MenubarState& state, uint32_t index) {
    return index < 64 && (state.disabled & (uint64_t(1) << index)) != 0;
}

// Returns the title `by` places from `from`, wrapping, past those that are disabled, or `from` if all others are.
uint32_t stepTitle(const MenubarState& state, uint32_t from, int32_t by) {
    uint32_t count = state.count;
    uint32_t at = from;
    for (uint32_t i = 1; i < count; ++i) {
        at = uint32_t((int64_t(at) + by + int64_t(count)) % int64_t(count));
        if (!titleOff(state, at))
            return at;
    }
    return from;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaMenubar(PrUiBuilder* builder, PrLayoutNode parent, PrFormaMenubar menubar) {
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    UiElement e = ui.div(parent, menubar.key).flex().wFit().itemsCenter().gap(2).p(4).rounded(s.radius * 1.25f)
        .border(1).borderColor(t.colors.border).bg(t.colors.surface).shadowXs().focusGroup(PrUiFlag_FocusGroupX);
    e.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Menubar, .name = menubar.name});
    MenubarState& state = ui.state<MenubarState>(e.node());
    state.count = state.made;
    state.made = 0;
    // While a menu is open, the pointer entering another title opens its menu. The bar decides before any title is
    // built, from the titles that the last round committed, which its children still are, so that no round shows the
    // menu that the pointer left.
    if (state.open != 0) {
        PrLayoutTree* tree = ui.tree();
        uint32_t index = 0;
        for (PrLayoutNode title = prLayoutNodeFirstChild(tree, e.node()); title != kPrLayoutNodeNone;
                title = prLayoutNodeNextSibling(tree, title), ++index) {
            if (index + 1 != state.open && !titleOff(state, index) && prUiIsEntered(context, title)) {
                state.open = index + 1;
                break;
            }
        }
    }
    // The arrows along the bar move to the menu beside the open one, as no item of the open menu takes them.
    if (state.open != 0 && state.count > 1) {
        bool rtl = ui.nodeDirection(parent) == PrTextDirection_Rtl;
        bool forward = prUiKeyPressed(context, e.node(), PrAppKey(rtl ? PrAppKey_Left : PrAppKey_Right), 0);
        bool back = prUiKeyPressed(context, e.node(), PrAppKey(rtl ? PrAppKey_Right : PrAppKey_Left), 0);
        if (forward != back)
            state.open = stepTitle(state, state.open - 1, forward ? 1 : -1) + 1;
    }
    ui.provide<MenubarContext>(e.node()) = MenubarContext{.bar = e.node()};
    return e.node();
}

PrLayoutNode prFormaMenubarMenu(PrUiBuilder* builder, PrLayoutNode menubar, PrFormaMenubarMenu menu) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, menubar);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    const MenubarContext* bar = ui.context<MenubarContext>(menubar);
    PR_ASSERT(bar != nullptr);
    MenubarState& state = ui.state<MenubarState>(bar->bar);
    uint32_t index = state.made++;
    UiElement title = ui.div(menubar, menu.key).flex().itemsCenter().h(s.controlSmall).px(s.padding * 0.75f)
        .rounded(s.radius).medium().whitespaceNowrap().cursorDefault().transitionColors().pressable().focusable()
        .disabled(menu.disabled);
    bool disabled = title.isDisabled();
    if (index < 64) {
        uint64_t bit = uint64_t(1) << index;
        state.disabled = disabled ? state.disabled | bit : state.disabled & ~bit;
    }
    bool open = state.open == index + 1 && !disabled;
    if (open || (!disabled && title.hovered()))
        title.bg(formaOver(c.hover, c.surface));
    title.textColor(disabled ? c.textDisabled : c.text);
    formaFocusRing(title, t, title.focusVisible());
    title.text(menu.label);
    title.semantics(PrSemanticNodeDesc{
        .role = PrSemanticRole_MenuItem,
        .actions = PrSemanticActionFlag_Press,
        .name = menu.label,
    });
    bool was = open;
    PrLayoutNode list = kPrLayoutNodeNone;
    if (!disabled) {
        PrFormaMenu opened{.open = &open, .name = menu.label, .align = PrFormaAlign_Start, .minWidth = menu.minWidth};
        list = prFormaMenu(builder, title.node(), opened);
    }
    if (open != was)
        state.open = open ? index + 1 : 0;
    return list;
}
