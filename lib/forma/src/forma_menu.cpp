#include "pr/forma_menu.h"
#include "forma/src/forma_menu.h"

namespace pr_impl {

namespace {

// How long the pointer rests on a submenu's item before the submenu opens, in milliseconds.
constexpr double kSubmenuDelay = 150;

// What a submenu's item keeps: whether the submenu is open and how far it is through animating in, and whether focus
// enters it as it opens, as it does when a key opens it, and not when the pointer does.
struct SubmenuState {
    FormaFloat kept;
    bool entering;
};

// How long the pointer rests on its way to an open submenu before the item under it takes focus, in milliseconds.
constexpr double kAimRest = 200;

// What a menu keeps of its open submenu, which the pointer may be on its way to: the submenu's item and panel, as the
// last round made them, and the item that the pointer came over on its way, which takes focus if the pointer rests on
// it.
struct MenuAim {
    PrLayoutNode item;
    PrLayoutNode panel;
    PrLayoutNode passed;
};

// Returns true if the pointer is on its way from the item of `menu`'s open submenu to the submenu, past `row`, which
// then does not take it as chosen.
bool passing(UiBuilder& ui, PrLayoutNode menu, PrLayoutNode row) {
    const MenuAim& aim = ui.state<MenuAim>(menu);
    return aim.panel != kPrLayoutNodeNone && aim.item != row && prUiPointerAims(ui.ui(), aim.item, aim.panel, kAimRest);
}

// How an item of a menu marks that it is on: not at all, by a check, or by a dot.
enum {
    Mark_None,
    Mark_Check,
    Mark_Dot,
};
typedef uint8_t Mark;

// An item of a menu: its key, its label, its shortcut, its icon before the label, or none, its mark, in a column for it
// if it is `marked`, and whether it destroys, which shows in the danger color, or is disabled.
struct MenuRow {
    PrUiKey key;
    PrStringView label;
    PrStringView shortcut;
    PrIconKind icon;
    Mark mark;
    bool marked;
    bool danger;
    bool disabled;
};

// Creates an item of `menu`: a row that the pointer focuses as it comes over it, unless it passes over it on its way to
// a submenu and goes on, lit while focus is within it, as it is within the item of a submenu while the submenu has it,
// with its mark, its icon, its label and its shortcut at the end.
UiElement menuRow(UiBuilder& ui, PrLayoutNode menu, MenuRow item) {
    const PrFormaTokens& t = formaTokens(ui, menu);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    UiElement row = ui.div(menu, item.key).flex().itemsCenter().gap(s.gap).minH(s.controlSmall).px(s.padding * 0.6f)
        .rounded(s.radius * 0.75f).whitespaceNowrap().cursorDefault().pressable().focusable().disabled(item.disabled);
    bool off = row.isDisabled();
    if (!off) {
        MenuAim& aim = ui.state<MenuAim>(menu);
        PrLayoutNode node = row.node();
        bool hovered = row.hovered();
        bool entered = row.entered();
        if (passing(ui, menu, node)) {
            if (entered)
                aim.passed = node;
        } else if (entered || (hovered && aim.passed == node)) {
            prUiSetFocus(ui.ui(), node);
            aim.passed = kPrLayoutNodeNone;
        }
        if (!hovered && aim.passed == node)
            aim.passed = kPrLayoutNodeNone;
    }
    bool lit = !off && row.focusWithin();
    PrColor ink = off ? c.textDisabled : item.danger ? c.danger : c.text;
    if (lit)
        row.bg(item.danger ? formaFade(c.danger, 0.12f) : formaOver(c.hover, c.surface));
    row.textColor(ink);
    if (item.marked) {
        UiElement box = ui.div(row).size(s.icon).shrink0().flex().itemsCenter().justifyCenter();
        if (item.mark == Mark_Check)
            formaIcon(ui, box.node(), PrIconKind_Check, s.icon);
        else if (item.mark == Mark_Dot)
            ui.div(box).size(6).roundedFull().bg(ink);
    }
    // An icon is muted beside its label, unless the item destroys or is disabled, whose color it takes.
    if (item.icon != PrIconKind_None)
        formaIcon(ui, row.node(), item.icon, s.icon).textColor(off || item.danger ? ink : c.textMuted);
    ui.div(row).flex1().text(item.label);
    if (item.shortcut.size > 0)
        ui.div(row).pl(s.gap * 2).textSize(s.textSmall).textColor(c.textMuted).tracking(0.5f).text(item.shortcut);
    return row;
}

} // namespace

UiElement formaMenuPanel(UiBuilder& ui, FormaMenuPanel panel, bool& open) {
    PrUi* context = ui.ui();
    const PrFormaTokens& t = formaTokens(ui, panel.from);
    UiElement e = ui.popup({
        .from = panel.from,
        .key = panel.key,
        .anchor = panel.anchor,
        .placement = panel.placement,
        .takesFocus = panel.takesFocus,
    });
    formaPanel(e, t);
    formaEnter(e, panel.shownAt, kFormaPanelAway);
    e.flexCol().p(4).minW(panel.minWidth > 0 ? panel.minWidth : 160).focusGroup(PrUiFlag_FocusGroupY);
    e.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Menu, .name = panel.name});
    if (e.dismissed(panel.keeps))
        open = false;
    // A key that a submenu does not claim reaches the menus that it opened from, so that Tab leaves them all, as a
    // press elsewhere does, and a choice in any of them closes them all.
    if (panel.root && (prUiKeyPressed(context, e.node(), PrAppKey_Tab, 0) || prUiActivatedWithin(context, e.node())))
        open = false;
    return e;
}

UiElement formaMenuCheck(UiBuilder& ui, PrLayoutNode menu, PrFormaMenuCheck check, bool edits) {
    bool on = *check.value;
    UiElement row = menuRow(ui, menu, {
        .key = check.key,
        .label = check.label,
        .shortcut = check.shortcut,
        .mark = Mark(on ? Mark_Check : Mark_None),
        .marked = true,
        .disabled = check.disabled,
    });
    if (!row.isDisabled() && prUiActivated(ui.ui(), row.node())) {
        if (edits)
            formaEditOnce(ui.ui(), row.node(), [&] { *check.value = !*check.value; });
        else
            *check.value = !*check.value;
    }
    PrSemanticStateFlags checked = on ? PrSemanticStateFlag_Checked : PrSemanticStateFlags(0);
    row.semantics(PrSemanticNodeDesc{
        .role = PrSemanticRole_MenuItemCheckbox,
        .states = PrSemanticStateFlag_Checkable | checked,
        .actions = PrSemanticActionFlag_Press,
        .name = check.label,
    });
    return row;
}

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaMenu(PrUiBuilder* builder, PrLayoutNode trigger, PrFormaMenu menu) {
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    FormaFloat& kept = ui.state<FormaFloat>(trigger, FormaFloatKind_Menu);
    bool& open = menu.open != nullptr ? *menu.open : kept.open;
    if (prUiActivated(context, trigger))
        open = !open;
    // Down and Up open a closed menu from its trigger, as a menu button's do.
    if (!open && (prUiKeyPressed(context, trigger, PrAppKey_Down, 0) || prUiKeyPressed(context, trigger, PrAppKey_Up, 0)))
        open = true;
    prUiOpens(context, trigger, PrSemanticPopup_Menu, open);
    PrClockTime shownAt = formaShownAt(ui, kept, open);
    if (!open)
        return kPrLayoutNodeNone;
    FormaMenuPanel panel{
        .from = trigger,
        .key = formaPortalKey(ui, trigger, FormaFloatKind_Menu, menu.key),
        .anchor = trigger,
        .placement = formaPlacement(ui, trigger, menu.side, menu.align, 4),
        .shownAt = shownAt,
        .name = menu.name,
        .minWidth = menu.minWidth,
        .takesFocus = true,
        .keeps = trigger,
        .root = true,
    };
    PrLayoutNode node = formaMenuPanel(ui, panel, open).node();
    prUiControls(context, trigger, node);
    return node;
}

PrLayoutNode prFormaMenuItem(PrUiBuilder* builder, PrLayoutNode menu, PrFormaMenuItem item) {
    UiBuilder ui(builder);
    UiElement row = menuRow(ui, menu, {
        .key = item.key,
        .label = item.label,
        .shortcut = item.shortcut,
        .icon = item.icon,
        .danger = item.danger,
        .disabled = item.disabled,
    });
    row.semantics(PrSemanticNodeDesc{
        .role = PrSemanticRole_MenuItem,
        .actions = PrSemanticActionFlag_Press,
        .name = item.label,
    });
    return row.node();
}

PrLayoutNode prFormaMenuCheck(PrUiBuilder* builder, PrLayoutNode menu, PrFormaMenuCheck check) {
    UiBuilder ui(builder);
    return formaMenuCheck(ui, menu, check, true).node();
}

PrLayoutNode prFormaMenuRadio(PrUiBuilder* builder, PrLayoutNode menu, PrFormaMenuRadio radio) {
    UiBuilder ui(builder);
    UiElement row = menuRow(ui, menu, {
        .key = radio.key,
        .label = radio.label,
        .mark = Mark(radio.selected ? Mark_Dot : Mark_None),
        .marked = true,
        .disabled = radio.disabled,
    });
    PrSemanticStateFlags checked = radio.selected ? PrSemanticStateFlag_Checked : PrSemanticStateFlags(0);
    row.semantics(PrSemanticNodeDesc{
        .role = PrSemanticRole_MenuItemRadio,
        .states = PrSemanticStateFlag_Checkable | checked,
        .actions = PrSemanticActionFlag_Press,
        .name = radio.label,
    });
    return row.node();
}

PrLayoutNode prFormaMenuSub(PrUiBuilder* builder, PrLayoutNode menu, PrFormaMenuSub sub) {
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    UiElement row = menuRow(ui, menu, {.key = sub.key, .label = sub.label, .icon = sub.icon, .disabled = sub.disabled});
    PrLayoutNode node = row.node();
    bool off = row.isDisabled();
    const PrFormaTokens& t = formaTokens(ui, menu);
    formaChevron(ui, node, FormaChevron_End, t.sizes.icon).textColor(off ? t.colors.textDisabled : t.colors.textMuted);
    // The arrow toward the end of the line opens the submenu, and the one toward its start closes it.
    bool rtl = ui.nodeDirection(node) == PrTextDirection_Rtl;
    PrAppKey forward = rtl ? PrAppKey_Left : PrAppKey_Right;
    PrAppKey back = rtl ? PrAppKey_Right : PrAppKey_Left;
    SubmenuState& state = ui.state<SubmenuState>(node);
    bool& open = state.kept.open;
    bool focused = prUiIsFocused(context, node);
    // The arrow reaches the item from the submenu's items too, which it passes over.
    bool forwarded = prUiKeyPressed(context, node, forward, 0) && focused;
    bool enter = !off && (prUiActivated(context, node) || forwarded);
    bool enterOpen = enter && open;
    if (enter && !open) {
        open = true;
        state.entering = true;
    }
    if (!off && !open && !passing(ui, menu, node) && prUiIsHoveredFor(context, node, kSubmenuDelay)) {
        open = true;
        state.entering = false;
    }
    // Focus on another item of the menu, by the arrows or the pointer, closes the submenu.
    if (off || (open && !prUiIsFocusWithin(context, node) && prUiIsFocusWithin(context, menu)))
        open = false;
    prUiOpens(context, node, PrSemanticPopup_Menu, open);
    row.semantics(PrSemanticNodeDesc{
        .role = PrSemanticRole_MenuItem,
        .actions = PrSemanticActionFlags(off ? 0 : PrSemanticActionFlag_Press),
        .name = sub.label,
    });
    PrClockTime shownAt = formaShownAt(ui, state.kept, open);
    MenuAim& aim = ui.state<MenuAim>(menu);
    if (!open) {
        if (aim.item == node)
            aim = MenuAim{};
        return kPrLayoutNodeNone;
    }
    FormaMenuPanel panel{
        .from = node,
        .key = formaPortalKey(ui, node, FormaFloatKind_Menu, 0),
        .anchor = node,
        .placement = formaPlacement(ui, node, PrFormaSide_End, PrFormaAlign_Start, 2),
        .shownAt = shownAt,
        .name = sub.label,
        .minWidth = sub.minWidth,
        .takesFocus = state.entering,
        .keeps = node,
    };
    UiElement e = formaMenuPanel(ui, panel, open);
    prUiControls(context, node, e.node());
    aim.item = node;
    aim.panel = e.node();
    if (prUiKeyPressed(context, e.node(), back, 0))
        open = false;
    // A key that opens the submenu while the pointer has it open moves focus into it.
    if (enterOpen)
        prUiFocusMove(context, e.node(), PrUiStep_First, false);
    return e.node();
}

PrLayoutNode prFormaMenuLabel(PrUiBuilder* builder, PrLayoutNode menu, PrFormaMenuLabel label) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, menu);
    UiElement e = ui.div(menu, label.key).px(t.sizes.padding * 0.6f).pt(6).pb(4).textSize(t.sizes.textSmall).semibold()
        .textColor(t.colors.textMuted);
    e.text(label.text);
    return e.node();
}

PrLayoutNode prFormaMenuSeparator(PrUiBuilder* builder, PrLayoutNode menu, PrFormaMenuSeparator separator) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, menu);
    UiElement e = ui.div(menu, separator.key).h(1).my(4).mx(-4).bg(t.colors.border);
    e.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Separator});
    return e.node();
}
