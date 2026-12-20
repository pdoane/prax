#include "pr/forma_segmented.h"

#include "pr/assert.h"
#include "pr/semantic.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// The gap between the well's edge and its segments, and between the segments. The well's border, which shows it on what
// has its color, as a sidebar does, is within the gap.
constexpr float kWellInset = 2;
constexpr float kWellBorder = 1;

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaSegmented(PrUiBuilder* builder, PrLayoutNode parent, PrFormaSegmented segmented) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    UiElement e = ui.div(parent, segmented.key).inlineFlex().itemsStretch().shrink0().gap(kWellInset)
        .p(kWellInset - kWellBorder).border(kWellBorder).borderColor(t.colors.border)
        .h(formaHeight(s, segmented.size)).rounded(s.radius + kWellInset).bg(t.colors.sunken)
        .disabled(segmented.disabled);
    formaProvideChoices(ui, e, FormaChoicesKind_Segmented, segmented.size, PrUiFlag_FocusGroup, true);
    PrSemanticNodeDesc semantics{.role = PrSemanticRole_RadioGroup, .name = segmented.name};
    e.semantics(semantics);
    return e.node();
}

PrLayoutNode prFormaSegment(PrUiBuilder* builder, PrLayoutNode segmented, PrFormaSegment segment) {
    UiBuilder ui(builder);
    const FormaChoices& choices = formaChoicesOf(ui, segmented, FormaChoicesKind_Segmented);
    const PrFormaTokens& t = formaTokens(ui, segmented);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    UiElement e = ui.div(segmented, segment.key).flex().itemsCenter().justifyCenter()
        .px(formaPadding(s, choices.size) * 0.85f).rounded(s.radius).textSize(formaTextSize(s, choices.size)).medium()
        .whitespaceNowrap().cursorPointer().transitionColors().pressable().disabled(segment.disabled);
    e.focusable().focusDefault(segment.selected);
    bool disabled = e.isDisabled();
    bool hovered = !disabled && e.hovered();
    if (segment.selected)
        e.bg(c.surface).textColor(c.text).shadowXs();
    else
        e.bg(formaFade(c.surface, 0)).textColor(hovered ? c.text : c.textMuted);
    formaFocusRing(e, t, e.focusVisible());
    if (disabled)
        e.opacity(0.5f).cursorNotAllowed();

    PrSemanticNodeDesc semantics{
        .role = PrSemanticRole_Radio,
        .states = PrSemanticStateFlag_Checkable | PrSemanticStateFlags(segment.selected ? PrSemanticStateFlag_Checked : 0),
        .actions = PrSemanticActionFlag_Press,
        .name = segment.label,
    };
    e.semantics(semantics);
    if (segment.label.size > 0)
        e.text(segment.label);
    return e.node();
}
