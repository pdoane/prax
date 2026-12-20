#include "pr/forma_combobox.h"

#include "forma/src/forma.h"
#include "forma/src/forma_text_input.h"

namespace pr_impl {

namespace {

// The greatest height of a combobox's list, in px, past which it scrolls.
constexpr float kListHeight = 280;

// What a combobox's list provides to its options: the combobox's field, which keeps their state.
struct ComboboxList {
    PrLayoutNode field;
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaCombobox(PrUiBuilder* builder, PrLayoutNode parent, PrFormaCombobox combobox,
        PrFormaTextChange* PR_NULLABLE change) {
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    const PrFormaTokens& t = formaTokens(ui, parent);
    FormaTextInput input{
        .semantics = {.role = PrSemanticRole_Combobox, .popup = PrSemanticPopup_Listbox, .name = combobox.name},
        .key = combobox.key,
        .text = combobox.text,
        .placeholder = combobox.placeholder,
        .size = combobox.size,
        .invalid = combobox.invalid,
        .disabled = combobox.disabled,
    };
    PrFormaTextChange made{};
    UiElement e = formaTextInput(ui, parent, input, &made);
    if (change != nullptr)
        *change = made;
    PrLayoutNode field = e.node();
    bool disabled = e.isDisabled();
    FormaFloat& kept = ui.state<FormaFloat>(field, FormaFloatKind_Combobox);
    FormaActiveList& state = ui.state<FormaActiveList>(field);
    state.virtualized = combobox.virtualized;
    formaActiveKeep(ui, state);

    // The chevron at the end of the field opens and closes the list. It takes no focus, and a press on it leaves focus
    // in the field. The text ends before it.
    const PrFormaSizes& s = t.sizes;
    float padding = formaPadding(s, combobox.size) * 0.85f;
    float side = formaHeight(s, combobox.size) - 8;
    e.pe(padding * 0.5f + side);
    UiElement chevron = ui.div(e).absolute().end(4).insetY(4).w(side).flex().itemsCenter().justifyCenter()
        .rounded(s.radius * 0.75f).textColor(t.colors.textMuted).cursorDefault().pressable();
    if (!disabled && chevron.hovered())
        chevron.bg(formaOver(t.colors.hover, t.colors.surface)).textColor(t.colors.text);
    formaChevron(ui, chevron.node(), FormaChevron_Down, s.icon);
    bool toggled = !disabled && prUiActivated(context, chevron.node());

    // Typing and Down open the list with its first option active, and a click in the field opens it with none active.
    // Down and Up step the active option while it is open. Enter and Escape are the list's only while it is open, and
    // otherwise reach what holds the combobox.
    bool down = prUiKeyPressed(context, field, PrAppKey_Down, 0);
    bool up = prUiKeyPressed(context, field, PrAppKey_Up, 0);
    if (!disabled && (made.changed || (down && !kept.open))) {
        kept.open = true;
        formaActiveClear(state);
        state.takesFirst = true;
    } else if (kept.open && (down || up)) {
        formaActiveStep(ui, state, down ? PrUiStep_Next : PrUiStep_Previous);
    }
    if (!disabled && (prUiClicked(context, field, 0) ||
            prUiKeyPressed(context, field, PrAppKey_Down, PrAppModifierFlag_Alt)))
        kept.open = true;
    if (toggled)
        kept.open = !kept.open;
    if (prUiKeyPressed(context, field, PrAppKey_Up, PrAppModifierFlag_Alt))
        kept.open = false;
    if (kept.open && prUiKeyPressed(context, field, PrAppKey_Enter, 0)) {
        state.chosen = formaActiveAny(state);
        kept.open = state.chosen;
    }
    if (kept.open && prUiKeyPressed(context, field, PrAppKey_Escape, 0))
        kept.open = false;
    if (disabled || !e.focused())
        kept.open = false;
    prUiOpens(context, field, PrSemanticPopup_Listbox, kept.open);

    PrClockTime shownAt = formaShownAt(ui, kept, kept.open);
    if (!kept.open) {
        state = FormaActiveList{};
        return kPrLayoutNodeNone;
    }
    PrVec2 extent{};
    float width = prUiExtent(context, field, PrUiAxisFlag_X, &extent) ? extent.x : 0;
    UiElement list = ui.popup({
        .from = field,
        .key = formaPortalKey(ui, field, FormaFloatKind_Combobox, 0),
        .anchor = field,
        .placement = formaPlacement(ui, field, PrFormaSide_Bottom, PrFormaAlign_Start, 4),
        .flags = PrUiFlag_KeepsFocus,
        .takesFocus = false,
    });
    formaPanel(list, t);
    formaEnter(list, shownAt, kFormaPanelAway);
    list.flexCol().p(4).minW(width).maxH(kListHeight).overflowYAuto().scrollP(4);
    // The list takes the combobox's name, from the combobox or its field, which it is the list of.
    PrSemanticNodeDesc listbox{.role = PrSemanticRole_Listbox, .name = combobox.name};
    const FormaFieldContext* named = formaFieldOf(ui, parent);
    if (listbox.name.size == 0 && named != nullptr)
        listbox.name = named->label;
    list.semantics(listbox);
    prUiControls(context, field, list.node());
    ui.provide<ComboboxList>(list.node()) = ComboboxList{.field = field};
    PrUiVirtualList* rows = nullptr;
    if (combobox.virtualized) {
        float size = combobox.rowSize > 0 ? combobox.rowSize : s.controlSmall;
        rows = formaProvideRows(ui, {.container = list.node(), .size = size});
    }
    // The round that chooses an option or dismisses the list still shows it, and the next closes it.
    if (list.dismissed(field) || prUiActivatedWithin(context, list.node()))
        kept.open = false;
    formaActiveList(ui, state, list.node(), rows);
    return list.node();
}

PrLayoutNode prFormaComboboxOption(PrUiBuilder* builder, PrLayoutNode list, PrFormaComboboxOption option) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, list);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    const ComboboxList* combobox = ui.context<ComboboxList>(list);
    PR_ASSERT(combobox != nullptr);
    FormaActiveList& state = ui.state<FormaActiveList>(combobox->field);
    UiElement row = UiElement(&ui, formaRow(ui, list, option.key, option.index)).flex().itemsCenter().gap(s.gap)
        .shrink0().minH(s.controlSmall).px(s.padding * 0.6f).rounded(s.radius * 0.75f).whitespaceNowrap()
        .cursorDefault().scrollM(4).pressable().disabled(option.disabled);
    if (formaActiveOption(ui, state, combobox->field, row, option.index))
        row.bg(formaOver(c.hover, c.surface));
    row.textColor(row.isDisabled() ? c.textDisabled : c.text);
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

PrLayoutNode prFormaComboboxEmpty(PrUiBuilder* builder, PrLayoutNode list, PrStringView text) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, list);
    const PrFormaSizes& s = t.sizes;
    return ui.div(list).flex().itemsCenter().justifyCenter().minH(s.controlSmall).px(s.padding * 0.6f)
        .textColor(t.colors.textMuted).text(text).node();
}
