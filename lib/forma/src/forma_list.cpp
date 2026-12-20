#include "pr/forma_list.h"

#include "forma/src/forma.h"

using namespace pr_impl;

PrLayoutNode prFormaList(PrUiBuilder* builder, PrLayoutNode parent, PrFormaList list) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    // The rows are a focus group, which Tab enters once, and whose arrows the virtual list's keys take. A row that the
    // keys reveal shows its focus ring whole.
    UiElement e = ui.div(parent, list.key).flexCol().w(uiFull()).overflowYAuto().p(kFormaFocusReach)
        .scrollP(kFormaFocusReach).focusGroup(PrUiFlag_FocusGroupY);
    e.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Listbox, .name = list.name});
    if (!list.virtualized) {
        e.maxH(uiFull());
        return e.node();
    }
    e.h(uiFull());
    formaProvideRows(ui, {.container = e.node(), .size = list.rowSize > 0 ? list.rowSize : s.control, .keys = true});
    return e.node();
}

PrLayoutNode prFormaListRow(PrUiBuilder* builder, PrLayoutNode list, PrFormaListRow row) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, list);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    UiElement e = UiElement(&ui, formaRow(ui, list, row.key, row.index));
    e.flex().itemsCenter().gap(s.gap).minH(s.control).px(s.padding * 0.75f).rounded(s.radius).cursorPointer()
        .pressable().focusable().disabled(row.disabled).focusDefault(row.selected && !row.disabled).transitionColors();
    bool disabled = e.isDisabled();
    if (row.selected)
        e.bg(formaFade(c.accent, t.dark ? 0.24f : 0.12f)).textColor(c.text);
    else if (!disabled && e.hovered())
        e.bg(c.hover);
    if (disabled)
        e.opacity(0.5f).cursorNotAllowed();
    formaFocusRing(e, t, e.focusVisible());
    PrSemanticNodeDesc semantics{
        .role = PrSemanticRole_Option,
        .states = PrSemanticStateFlag_Selectable,
        .actions = PrSemanticActionFlag_Press,
    };
    if (row.selected)
        semantics.states |= PrSemanticStateFlag_Selected;
    e.semantics(semantics);
    return e.node();
}
