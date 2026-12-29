#include "pr/forma_radio_group.h"

#include "pr/assert.h"
#include "pr/semantic.h"

#include "forma/src/forma.h"

using namespace pr_impl;

PrLayoutNode prFormaRadioGroup(PrUiBuilder* builder, PrLayoutNode parent, PrFormaRadioGroup group) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    UiElement e = ui.div(parent, group.key).flexCol().itemsStart().gap(t.sizes.gap).disabled(group.disabled);
    formaProvideChoices(ui, e, FormaChoicesKind_Radio, PrFormaSize_Regular, PrUiFlag_FocusGroup, true);
    PrSemanticNodeDesc semantics{.role = PrSemanticRole_RadioGroup, .name = group.name};
    e.semantics(semantics);
    return e.node();
}

PrLayoutNode prFormaRadio(PrUiBuilder* builder, PrLayoutNode group, PrFormaRadio radio) {
    UiBuilder ui(builder);
    formaChoicesOf(ui, group, FormaChoicesKind_Radio);
    const PrFormaTokens& t = formaTokens(ui, group);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    UiElement row = ui.div(group, radio.key).inlineFlex().itemsCenter().gap(s.gap).minH(s.check + 4).cursorPointer()
        .pressable().disabled(radio.disabled);
    row.focusable().focusDefault(radio.selected);
    bool disabled = row.isDisabled();
    bool hovered = !disabled && row.hovered();

    // The button, a ring that a dot fills while it is the chosen one.
    UiElement button = ui.div(row).flex().itemsCenter().justifyCenter().shrink0().size(s.check).roundedFull().border(1)
        .bg(c.surface).transitionColors();
    if (radio.selected)
        button.borderColor(hovered ? c.accentHover : c.accent);
    else
        button.borderColor(hovered ? c.textMuted : c.borderStrong);
    formaFocusRing(button, t, row.focusVisible());
    if (radio.selected)
        ui.div(button).size(s.check * 0.45f).roundedFull().bg(hovered ? c.accentHover : c.accent);
    if (disabled)
        row.opacity(0.5f).cursorNotAllowed();

    PrSemanticNodeDesc semantics{
        .role = PrSemanticRole_Radio,
        .states = PrSemanticStateFlag_Checkable | PrSemanticStateFlags(radio.selected ? PrSemanticStateFlag_Checked : 0),
        .actions = PrSemanticActionFlag_Press,
        .name = radio.label,
    };
    row.semantics(semantics);
    if (radio.label.size > 0)
        row.text(radio.label);
    return row.node();
}
