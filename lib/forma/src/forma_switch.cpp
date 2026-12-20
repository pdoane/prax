#include "pr/forma_switch.h"

#include "pr/assert.h"
#include "pr/semantic.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// The knob, white in either scheme, as it reads on the accent and on the track's gray.
constexpr PrColor kKnob = {1, 1, 1, 1};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaSwitch(PrUiBuilder* builder, PrLayoutNode parent, PrFormaSwitch toggle) {
    PR_ASSERT(toggle.value != nullptr);
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    UiElement row = ui.div(parent, toggle.key).inlineFlex().itemsCenter().gap(s.gap).minH(s.check + 4)
        .cursorPointer().pressable().focusable().disabled(toggle.disabled);
    PrUi* context = ui.ui();
    bool disabled = row.isDisabled();
    const FormaFieldContext* field = formaFieldOf(ui, parent);
    if (!disabled && (prUiActivated(context, row.node()) || formaFieldLabelActivated(ui, field)))
        formaEditOnce(context, row.node(), [&] { *toggle.value = !*toggle.value; });
    bool on = *toggle.value;
    bool hovered = !disabled && row.hovered();

    // The track, a pill 1.8 times as long as it is tall, and the knob, which slides from the start to the end by its
    // margin, which follows the direction of the text.
    float height = s.check + 4;
    float width = height * 1.8f;
    float inset = 2;
    float knob = height - 2 * inset;
    PrColor off = hovered ? c.textMuted : formaOver(formaFade(c.text, 0.2f), c.surface);
    UiElement track = ui.div(row).flex().itemsCenter().shrink0().w(width).h(height).px(inset).roundedFull()
        .transitionColors().bg(on ? (hovered ? c.accentHover : c.accent) : off);
    formaFocusRing(track, t, row.focusVisible());
    ui.div(track).shrink0().size(knob).roundedFull().bg(kKnob).shadowSm().transitionProperty(PrUiTransitionFlag_Layout)
        .ms(on ? width - knob - 2 * inset : 0);
    if (disabled)
        row.opacity(0.5f).cursorNotAllowed();

    PrSemanticNodeDesc semantics{
        .role = PrSemanticRole_Switch,
        .states = PrSemanticStateFlag_Checkable | PrSemanticStateFlags(on ? PrSemanticStateFlag_Checked : 0),
        .actions = PrSemanticActionFlag_Press,
        .name = toggle.label,
    };
    formaFieldSemantics(field, semantics);
    row.semantics(semantics);
    if (toggle.label.size > 0)
        row.text(toggle.label);
    return row.node();
}
