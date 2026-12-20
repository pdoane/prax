#include "pr/forma_checkbox.h"

#include "pr/assert.h"
#include "pr/semantic.h"

#include "forma/src/forma.h"

using namespace pr_impl;

PrLayoutNode prFormaCheckbox(PrUiBuilder* builder, PrLayoutNode parent, PrFormaCheckbox checkbox) {
    PR_ASSERT(checkbox.value != nullptr);
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    UiElement row = ui.div(parent, checkbox.key).inlineFlex().itemsCenter().gap(s.gap).minH(s.check + 4)
        .cursorPointer().pressable().focusable().disabled(checkbox.disabled);
    PrUi* context = ui.ui();
    bool disabled = row.isDisabled();
    const FormaFieldContext* field = formaFieldOf(ui, parent);
    // A mixed checkbox that is activated shows the flag that it set from this round on, as its caller sets the flags
    // that it stands for.
    bool mixed = checkbox.mixed;
    if (!disabled && (prUiActivated(context, row.node()) || formaFieldLabelActivated(ui, field))) {
        formaEditOnce(context, row.node(), [&] { *checkbox.value = mixed || !*checkbox.value; });
        mixed = false;
    }
    bool on = *checkbox.value || mixed;
    bool hovered = !disabled && row.hovered();

    // The box, and in it a check of two strokes: an ell turned to stand on its corner.
    UiElement box = ui.div(row).flex().itemsCenter().justifyCenter().shrink0().size(s.check).rounded(s.radius * 0.6f)
        .border(1).transitionColors();
    if (on)
        box.bg(hovered ? c.accentHover : c.accent).borderColor(hovered ? c.accentHover : c.accent);
    else
        box.bg(c.surface).borderColor(hovered ? c.textMuted : c.borderStrong);
    formaFocusRing(box, t, row.focusVisible());
    float stroke = s.check >= 16 ? 2.0f : 1.5f;
    if (mixed) {
        ui.div(box).w(s.check * 0.5f).h(stroke).rounded(stroke * 0.5f).bg(c.onAccent);
    } else if (on) {
        ui.div(box).w(s.check * 0.3f).h(s.check * 0.55f).borderR(stroke).borderB(stroke).borderColor(c.onAccent)
            .rotate(45).translateY(-s.check * 0.06f);
    }
    if (disabled)
        row.opacity(0.5f).cursorNotAllowed();

    PrSemanticStateFlags states = PrSemanticStateFlag_Checkable;
    if (mixed)
        states |= PrSemanticStateFlag_Mixed;
    else if (on)
        states |= PrSemanticStateFlag_Checked;
    PrSemanticNodeDesc semantics{
        .role = PrSemanticRole_Checkbox,
        .states = states,
        .actions = PrSemanticActionFlag_Press,
        .name = checkbox.name.size > 0 ? checkbox.name : checkbox.label,
    };
    formaFieldSemantics(field, semantics);
    row.semantics(semantics);
    if (checkbox.label.size > 0)
        row.text(checkbox.label);
    return row.node();
}
