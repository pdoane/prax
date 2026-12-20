#include "pr/forma_toggle.h"
#include "forma/src/forma_toggle.h"

#include "pr/assert.h"

namespace pr_impl {

UiElement formaToggle(UiBuilder& ui, PrLayoutNode parent, PrFormaToggle toggle, PrFormaToggleStyle style, bool edits) {
    PR_ASSERT(toggle.pressed != nullptr);
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    UiElement e = ui.div(parent, toggle.key).inlineFlex().itemsCenter().justifyCenter().gap(s.gap * 0.75f).shrink0()
        .h(formaHeight(s, style.size)).minW(formaHeight(s, style.size)).px(formaPadding(s, style.size) * 0.75f)
        .rounded(s.radius).border(1).textSize(formaTextSize(s, style.size)).medium().whitespaceNowrap().cursorPointer()
        .transitionColors().pressable().focusable().disabled(toggle.disabled);
    PrUi* context = ui.ui();
    bool disabled = e.isDisabled();
    if (!disabled && prUiActivated(context, e.node())) {
        if (edits)
            formaEditOnce(context, e.node(), [&] { *toggle.pressed = !*toggle.pressed; });
        else
            *toggle.pressed = !*toggle.pressed;
    }
    bool on = *toggle.pressed;
    bool hovered = !disabled && e.hovered();
    PrColor clear = formaFade(c.surface, 0);
    if (on)
        e.bg(c.accentSoft).textColor(c.accentSoftText).borderColor(style.outline ? c.accentSoft : clear);
    else
        e.bg(hovered ? c.hover : clear).textColor(hovered ? c.text : c.textMuted)
            .borderColor(style.outline ? c.borderStrong : clear);
    formaFocusRing(e, t, e.focusVisible());
    if (disabled)
        e.opacity(0.5f).cursorNotAllowed();

    PrSemanticNodeDesc semantics{
        .role = PrSemanticRole_Button,
        .states = PrSemanticStateFlag_Pressable | PrSemanticStateFlags(on ? PrSemanticStateFlag_Pressed : 0),
        .actions = PrSemanticActionFlag_Press,
        .name = toggle.label,
    };
    e.semantics(semantics);
    if (toggle.icon != PrIconKind_None)
        formaIcon(ui, e.node(), toggle.icon, s.icon);
    if (toggle.iconOnly && toggle.icon != PrIconKind_None)
        e.w(formaHeight(s, style.size)).px(0);
    else if (toggle.label.size > 0)
        e.text(toggle.label);
    return e;
}

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaToggle(PrUiBuilder* builder, PrLayoutNode parent, PrFormaToggle toggle, PrFormaToggleStyle style) {
    UiBuilder ui(builder);
    return formaToggle(ui, parent, toggle, style, true).node();
}
