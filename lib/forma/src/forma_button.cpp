#include "pr/forma_button.h"

#include "pr/semantic.h"

#include "forma/src/forma.h"

using namespace pr_impl;

PrLayoutNode prFormaButton(PrUiBuilder* builder, PrLayoutNode parent, PrFormaButton button, PrFormaButtonStyle style) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    UiElement e = ui.div(parent, button.key).inlineFlex().itemsCenter().justifyCenter().gap(s.gap * 0.75f).shrink0()
        .h(formaHeight(s, style.size)).px(formaPadding(s, style.size)).rounded(s.radius)
        .textSize(formaTextSize(s, style.size)).medium().whitespaceNowrap().cursorPointer().transitionColors()
        .pressable().focusable().disabled(button.disabled);
    bool disabled = e.isDisabled();
    bool pressed = !disabled && e.pressed();
    bool hovered = !disabled && !pressed && e.hovered();

    switch (style.variant) {
        case PrFormaButtonVariant_Primary:
            e.bg(pressed ? c.accentPressed : hovered ? c.accentHover : c.accent).textColor(c.onAccent).shadowXs();
            break;
        case PrFormaButtonVariant_Ghost:
            e.bg(pressed ? c.pressed : hovered ? c.hover : formaFade(c.hover, 0)).textColor(c.text);
            break;
        case PrFormaButtonVariant_Danger:
            e.bg(pressed ? c.dangerPressed : hovered ? c.dangerHover : c.danger).textColor(c.onDanger).shadowXs();
            break;
        default:
            e.bg(pressed ? formaOver(c.pressed, c.surface) : hovered ? formaOver(c.hover, c.surface) : c.surface)
                .border(1).borderColor(c.borderStrong).textColor(c.text).shadowXs();
            break;
    }
    if (disabled)
        e.opacity(0.5f).cursorNotAllowed();
    formaFocusRing(e, t, e.focusVisible());

    PrSemanticNodeDesc semantics{.role = PrSemanticRole_Button, .actions = PrSemanticActionFlag_Press};
    if (button.icon != PrIconKind_None)
        formaIcon(ui, e.node(), button.icon, s.icon);
    if (button.iconOnly && button.icon != PrIconKind_None) {
        e.w(formaHeight(s, style.size)).px(0);
        semantics.name = button.label;
    } else if (button.label.size > 0) {
        e.text(button.label);
    }
    e.semantics(semantics);
    return e.node();
}
