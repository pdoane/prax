#include "pr/forma_input_group.h"

#include "forma/src/forma.h"
#include "forma/src/forma_text_input.h"

using namespace pr_impl;

PrLayoutNode prFormaInputGroup(PrUiBuilder* builder, PrLayoutNode parent, PrFormaInputGroup group) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    const FormaFieldContext* field = formaFieldOf(ui, parent);
    bool invalid = group.invalid || (field != nullptr && field->invalid);
    // The group's lines wrap, so that an addon above or below the text, as wide as the group, takes a line of its own.
    UiElement e = ui.div(parent, group.key).relative().flex().flexWrap().itemsStretch().w(uiFull()).minW(0)
        .minH(formaHeight(s, group.size)).textSize(formaTextSize(s, group.size)).rounded(s.radius).border(1)
        .bg(c.surface).shadowXs().transitionColors().scrollM(kFormaFocusReach).pressable().cursorText()
        .disabled(group.disabled);
    bool disabled = e.isDisabled();
    bool hovered = !disabled && e.hovered();
    e.borderColor(invalid ? c.danger : hovered ? c.textMuted : c.borderStrong);
    if (disabled)
        e.bg(c.sunken).opacity(0.6f);
    if (field != nullptr)
        ui.provide<FormaFieldContext>(e.node()) = *field;
    ui.provide<FormaInputFrame>(e.node()) = FormaInputFrame{
        .node = e.node(),
        .padding = formaPadding(s, group.size) * kFormaInputPadding,
        .size = group.size,
        .invalid = invalid,
    };
    return e.node();
}

PrLayoutNode prFormaInputAddon(PrUiBuilder* builder, PrLayoutNode group, PrFormaInputAddon addon) {
    UiBuilder ui(builder);
    const FormaInputFrame* g = formaInputFrameOf(ui, group);
    PR_ASSERT(g != nullptr);
    const PrFormaTokens& t = formaTokens(ui, group);
    float padding = g->padding;
    UiElement e = ui.div(group, addon.key).flex().itemsCenter().gap(padding * 0.5f).shrink0()
        .textColor(t.colors.textMuted);
    // The text's own padding parts an addon beside it from it.
    switch (addon.side) {
        case PrFormaSide_Start: e.ps(padding); break;
        case PrFormaSide_End: e.pe(padding); break;
        case PrFormaSide_Top: e.w(uiFull()).px(padding).pt(padding * 0.75f); break;
        case PrFormaSide_Bottom: e.w(uiFull()).px(padding).pb(padding * 0.75f); break;
        default: break;
    }
    return e.node();
}
