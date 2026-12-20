#include "pr/forma_toggle_group.h"

#include "forma/src/forma.h"

using namespace pr_impl;

PrLayoutNode prFormaToggleGroup(PrUiBuilder* builder, PrLayoutNode parent, PrFormaToggleGroup group) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    UiElement e = ui.div(parent, group.key).inlineFlex().itemsStretch().shrink0().gap(2)
        .h(formaHeight(t.sizes, group.size)).disabled(group.disabled);
    formaProvideChoices(ui, e, FormaChoicesKind_ToggleGroup, group.size, PrUiFlag_FocusGroup, false);
    PrSemanticNodeDesc semantics{.role = PrSemanticRole_Toolbar, .name = group.name};
    e.semantics(semantics);
    return e.node();
}

PrLayoutNode prFormaToggleItem(PrUiBuilder* builder, PrLayoutNode group, PrFormaToggleItem item) {
    UiBuilder ui(builder);
    const FormaChoices& choices = formaChoicesOf(ui, group, FormaChoicesKind_ToggleGroup);
    const PrFormaTokens& t = formaTokens(ui, group);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    UiElement e = ui.div(group, item.key).flex().itemsCenter().justifyCenter().gap(s.gap * 0.75f)
        .minW(formaHeight(s, choices.size)).px(formaPadding(s, choices.size) * 0.75f).rounded(s.radius)
        .textSize(formaTextSize(s, choices.size)).medium().whitespaceNowrap().cursorPointer().transitionColors()
        .pressable().disabled(item.disabled);
    e.focusable();
    bool disabled = e.isDisabled();
    bool hovered = !disabled && e.hovered();
    if (item.pressed)
        e.bg(c.accentSoft).textColor(c.accentSoftText);
    else
        e.bg(hovered ? c.hover : formaFade(c.surface, 0)).textColor(hovered ? c.text : c.textMuted);
    formaFocusRing(e, t, e.focusVisible());
    if (disabled)
        e.opacity(0.5f).cursorNotAllowed();

    PrSemanticNodeDesc semantics{
        .role = PrSemanticRole_Button,
        .states = PrSemanticStateFlag_Pressable | PrSemanticStateFlags(item.pressed ? PrSemanticStateFlag_Pressed : 0),
        .actions = PrSemanticActionFlag_Press,
        .name = item.label,
    };
    e.semantics(semantics);
    if (item.icon != PrIconKind_None)
        formaIcon(ui, e.node(), item.icon, s.icon);
    if (item.iconOnly && item.icon != PrIconKind_None)
        e.w(formaHeight(s, choices.size)).px(0);
    else if (item.label.size > 0)
        e.text(item.label);
    return e.node();
}
