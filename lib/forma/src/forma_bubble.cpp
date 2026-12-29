#include "pr/forma_bubble.h"

#include "forma/src/forma.h"

using namespace pr_impl;

PrLayoutNode prFormaBubble(PrUiBuilder* builder, PrLayoutNode parent, PrFormaBubble bubble) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    bool ghost = bubble.variant == PrFormaBubbleVariant_Ghost;
    UiElement e = ui.div(parent, bubble.key).relative().flexCol().gap(s.gap).minW(0).leadingNormal();
    e.alignSelf(bubble.end ? PrLayoutAlignment_FlexEnd : PrLayoutAlignment_FlexStart);
    if (ghost)
        e.w(uiFull()).textColor(c.text);
    else
        e.maxW(uiPct(80)).px(s.padding).py(s.padding * 0.6f).rounded(s.radiusLarge * 1.5f);
    switch (bubble.variant) {
        case PrFormaBubbleVariant_Primary: e.bg(c.accent).textColor(c.onAccent); break;
        case PrFormaBubbleVariant_Secondary: e.bg(formaOver(formaFade(c.text, 0.08f), c.surface)).textColor(c.text); break;
        case PrFormaBubbleVariant_Muted: e.bg(formaOver(formaFade(c.text, 0.04f), c.surface)).textColor(c.textMuted); break;
        case PrFormaBubbleVariant_Tinted: e.bg(c.accentSoft).textColor(c.accentSoftText); break;
        case PrFormaBubbleVariant_Outline: e.border(1).borderColor(c.border).bg(c.surface).textColor(c.text); break;
        case PrFormaBubbleVariant_Danger: e.bg(formaFade(c.danger, 0.12f)).textColor(c.danger); break;
        default: break;
    }
    if (bubble.pressable) {
        e.pressable().focusable().cursorPointer().transitionColors();
        if (e.hovered())
            e.opacity(0.9f);
        formaFocusRing(e, t, e.focusVisible());
        e.semantics(PrSemanticNodeDesc{
            .role = PrSemanticRole_Button,
            .actions = PrSemanticActionFlag_Press,
            .name = bubble.text,
        });
    }
    if (bubble.text.size > 0)
        ui.div(e).text(bubble.text);
    // The reactions hang over the bubble's bottom edge at its end, mostly below it, and the bubble leaves room below
    // for them.
    if (bubble.reactions.size > 0 || bubble.reactionsIcon != PrIconKind_None) {
        float height = s.gap * 3.5f;
        float below = height * 0.75f;
        e.mb(below);
        UiElement reactions = ui.div(e).absolute().bottom(-below).end(s.padding * 0.5f).flex().itemsCenter()
            .gap(s.gap * 0.5f).px(s.gap).h(height).roundedFull().border(1).borderColor(c.border).bg(c.surface)
            .textSize(s.textSmall).textColor(c.text).whitespaceNowrap();
        if (bubble.reactionsIcon != PrIconKind_None)
            formaIcon(ui, reactions.node(), bubble.reactionsIcon, s.textSmall).shrink0();
        if (bubble.reactions.size > 0)
            ui.div(reactions).text(bubble.reactions);
        PrStringView name = bubble.reactionsName.size > 0 ? bubble.reactionsName : bubble.reactions;
        reactions.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Image, .name = name});
    }
    return e.node();
}

PrLayoutNode prFormaBubbleGroup(PrUiBuilder* builder, PrLayoutNode parent, PrUiKey key) {
    UiBuilder ui(builder);
    const PrFormaSizes& s = formaTokens(ui, parent).sizes;
    return ui.div(parent, key).flexCol().gap(s.gap * 0.5f).minW(0).node();
}
