#include "pr/forma_select.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// The greatest height of a select's list, in px, past which it scrolls.
constexpr float kListHeight = 280;

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaSelect(PrUiBuilder* builder, PrLayoutNode parent, PrFormaSelect select) {
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    const FormaFieldContext* field = formaFieldOf(ui, parent);
    bool invalid = select.invalid || (field != nullptr && field->invalid);
    float padding = formaPadding(s, select.size) * 0.85f;
    UiElement e = ui.div(parent, select.key).flex().itemsCenter().gap(s.gap).w(uiFull()).minW(0)
        .h(formaHeight(s, select.size)).px(padding).rounded(s.radius).border(1).bg(c.surface)
        .textSize(formaTextSize(s, select.size)).whitespaceNowrap().cursorDefault().transitionColors().pressable()
        .focusable().disabled(select.disabled);
    bool disabled = e.isDisabled();
    FormaFloat& kept = ui.state<FormaFloat>(e.node(), FormaFloatKind_Select);
    bool wasOpen = kept.open;
    if (!disabled && prUiActivated(context, e.node()))
        kept.open = !kept.open;
    if (!disabled && !kept.open &&
            (prUiKeyPressed(context, e.node(), PrAppKey_Down, 0) || prUiKeyPressed(context, e.node(), PrAppKey_Up, 0)))
        kept.open = true;
    // Alt and Down open the list, and Alt and Up close it, from the control or from the list, whose keys reach it.
    if (!disabled && prUiKeyPressed(context, e.node(), PrAppKey_Down, PrAppModifierFlag_Alt))
        kept.open = true;
    if (prUiKeyPressed(context, e.node(), PrAppKey_Up, PrAppModifierFlag_Alt))
        kept.open = false;
    if (formaFieldLabelActivated(ui, field))
        prUiSetFocus(context, e.node());
    bool hovered = !disabled && e.hovered();
    PrColor edge = invalid ? c.danger : kept.open ? c.accent : hovered ? c.textMuted : c.borderStrong;
    e.borderColor(edge).shadowXs();
    formaFocusRing(e, t, e.focusVisible());
    if (disabled)
        e.bg(c.sunken).opacity(0.6f);

    // The value, or the placeholder, which the select declares.
    bool chosen = select.value.size > 0;
    ui.div(e).flex1().minW(0).truncate().textColor(chosen ? c.text : c.textMuted).hideSemantics()
        .text(chosen ? select.value : select.placeholder);
    formaChevron(ui, e.node(), FormaChevron_Down, s.icon).textColor(c.textMuted);

    PrSemanticStateFlags expanded = kept.open ? PrSemanticStateFlag_Expanded : PrSemanticStateFlags(0);
    PrSemanticActionFlags actions = kept.open ? PrSemanticActionFlag_Collapse : PrSemanticActionFlag_Expand;
    PrSemanticNodeDesc semantics{
        .role = PrSemanticRole_Combobox,
        .popup = PrSemanticPopup_Listbox,
        .states = PrSemanticStateFlag_Expandable | expanded | PrSemanticStateFlags(invalid ? PrSemanticStateFlag_Invalid : 0),
        .actions = PrSemanticActionFlags(PrSemanticActionFlag_Press | actions),
        .name = select.name,
        .value = select.value,
        .placeholder = select.placeholder,
    };
    formaFieldSemantics(field, semantics);
    e.semantics(semantics);

    PrClockTime shownAt = formaShownAt(ui, kept, kept.open);
    if (!kept.open)
        return kPrLayoutNodeNone;
    PrVec2 extent{};
    float width = prUiExtent(context, e.node(), PrUiAxisFlag_X, &extent) ? extent.x : 0;
    UiElement list = ui.popup({
        .from = e.node(),
        .key = formaPortalKey(ui, e.node(), FormaFloatKind_Select, 0),
        .anchor = e.node(),
        .placement = formaPlacement(ui, e.node(), PrFormaSide_Bottom, PrFormaAlign_Start, 4),
    });
    formaPanel(list, t);
    formaEnter(list, shownAt, kFormaPanelAway);
    list.flexCol().p(4).minW(width).maxH(kListHeight).overflowYAuto().scrollP(4);
    // The keys of a list that virtualizes move among its options by index, and it opens at the chosen one.
    if (select.virtualized) {
        float size = select.rowSize > 0 ? select.rowSize : s.controlSmall;
        PrUiVirtualList* rows = formaProvideRows(ui, {.container = list.node(), .size = size, .keys = true});
        if (!wasOpen)
            prUiVirtualListFocus(context, rows, select.chosen);
    } else {
        list.focusGroup(PrUiFlag_FocusGroupY);
    }
    // The list takes the select's name, from the select or its field, which it is the list of.
    list.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Listbox, .name = semantics.name});
    prUiControls(context, e.node(), list.node());
    // The round that chooses an option or dismisses the list still shows it, and the next closes it.
    if (list.dismissed(e.node()) || prUiKeyPressed(context, list.node(), PrAppKey_Tab, 0) ||
            prUiActivatedWithin(context, list.node()))
        kept.open = false;
    return list.node();
}

PrLayoutNode prFormaSelectOption(PrUiBuilder* builder, PrLayoutNode list, PrFormaSelectOption option) {
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    const PrFormaTokens& t = formaTokens(ui, list);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    UiElement row = UiElement(&ui, formaRow(ui, list, option.key, option.index)).flex().itemsCenter().gap(s.gap)
        .shrink0().minH(s.controlSmall).px(s.padding * 0.6f).rounded(s.radius * 0.75f).whitespaceNowrap()
        .cursorDefault().scrollM(4).pressable().focusable().focusDefault(option.selected).disabled(option.disabled);
    bool off = row.isDisabled();
    if (!off && row.entered())
        prUiSetFocus(context, row.node());
    if (!off && row.focused())
        row.bg(formaOver(c.hover, c.surface));
    row.textColor(off ? c.textDisabled : c.text);
    ui.div(row).flex1().text(option.label);
    UiElement mark = ui.div(row).size(s.icon).shrink0().textColor(c.accent);
    if (option.selected)
        formaIcon(ui, mark.node(), PrIconKind_Check, s.icon);
    PrSemanticStateFlags selected = option.selected ? PrSemanticStateFlag_Selected : PrSemanticStateFlags(0);
    row.semantics(PrSemanticNodeDesc{
        .role = PrSemanticRole_Option,
        .states = PrSemanticStateFlag_Selectable | selected,
        .actions = PrSemanticActionFlag_Press,
        .name = option.label,
    });
    return row.node();
}
