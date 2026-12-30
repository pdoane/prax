#include "pr/forma_slider.h"

#include "pr/assert.h"
#include "pr/layout_query.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// Returns `value` within the slider's range, on its steps from the minimum.
float snapped(const PrFormaSlider& slider, float step, float value) {
    float clamped = value < slider.min ? slider.min : value > slider.max ? slider.max : value;
    float steps = (clamped - slider.min) / step;
    float at = slider.min + float(int64_t(steps + 0.5f)) * step;
    return at > slider.max ? slider.max : at;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaSlider(PrUiBuilder* builder, PrLayoutNode parent, PrFormaSlider slider) {
    PR_ASSERT(slider.value != nullptr && slider.max > slider.min);
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    const FormaFieldContext* field = formaFieldOf(ui, parent);
    PrUi* context = ui.ui();
    float step = slider.step > 0 ? slider.step : (slider.max - slider.min) / 100;
    float thumb = s.check + 2;
    UiElement e = ui.div(parent, slider.key).relative().flex().itemsCenter().w(uiFull()).h(thumb + 4).cursorPointer()
        .pressable().focusable().touchDrags(PrUiFlag_TouchDragX).disabled(slider.disabled);
    PrLayoutNode node = e.node();
    bool disabled = e.isDisabled();
    bool rtl = ui.nodeDirection(node) == PrTextDirection_Rtl;
    if (formaFieldLabelActivated(ui, field))
        prUiSetFocus(context, node);

    // A press or a drag is one gesture, which begins with the press and commits with the release.
    bool& live = ui.state<bool>(node);
    float value = *slider.value;
    if (!disabled && e.pressed()) {
        PrVec2 local{};
        PrRect bounds =
            prLayoutRectToPx(prLayoutNodeBounds(prUiBuilderTree(builder), node, PrLayoutCoordinates_Viewport));
        float width = bounds.right - bounds.left - thumb;
        if (e.pointer(&local) && width > 0) {
            float along = (local.x - thumb / 2) / width;
            along = along < 0 ? 0 : along > 1 ? 1 : along;
            if (rtl)
                along = 1 - along;
            if (!live) {
                prUiEdit(context, node, PrUiEditPhase_Begin);
                live = true;
            }
            float to = snapped(slider, step, slider.min + along * (slider.max - slider.min));
            if (to != value) {
                *slider.value = to;
                prUiEdit(context, node, PrUiEditPhase_Change);
            }
        }
    } else if (live) {
        prUiEdit(context, node, PrUiEditPhase_Commit);
        live = false;
    }

    // Each key is claimed in every round, so that the claims do not change with the keys pressed.
    struct Step {
        PrAppKey key;
        float by;
    };
    float page = step * 10;
    float range = slider.max - slider.min;
    const Step steps[] = {
        {PrAppKey_Up, step},
        {PrAppKey_Down, -step},
        {PrAppKey(rtl ? PrAppKey_Left : PrAppKey_Right), step},
        {PrAppKey(rtl ? PrAppKey_Right : PrAppKey_Left), -step},
        {PrAppKey_PageUp, page},
        {PrAppKey_PageDown, -page},
        {PrAppKey_Home, -range},
        {PrAppKey_End, range},
    };
    for (const Step& key : steps) {
        if (!prUiKeyPressed(context, node, key.key, 0) || disabled)
            continue;
        float to = snapped(slider, step, *slider.value + key.by);
        if (to != *slider.value)
            formaEditOnce(context, node, [&] { *slider.value = to; });
    }
    value = *slider.value;
    float fraction = (value - slider.min) / (slider.max - slider.min);
    bool hovered = !disabled && e.hovered();

    // The track, its filled part up to the thumb, and the thumb, placed by its start along the track, which follows the
    // direction of the text.
    UiElement track = ui.div(e).relative().flex1().h(s.gap * 0.75f).mx(thumb / 2).roundedFull()
        .bg(formaOver(formaFade(c.text, 0.12f), c.surface));
    ui.div(track).absolute().insetY(0).start(0).w(uiPct(fraction * 100)).roundedFull().bg(c.accent);
    UiElement knob = ui.div(track).absolute().top(uiPct(50)).start(uiPct(fraction * 100)).ms(-thumb / 2)
        .mt(-thumb / 2).size(thumb).roundedFull().bg(PrColor{1, 1, 1, 1}).border(2)
        .borderColor(hovered || live ? c.accentHover : c.accent).shadowSm();
    formaFocusRing(knob, t, e.focusVisible());
    if (disabled)
        e.opacity(0.5f).cursorNotAllowed();

    PrSemanticNodeDesc semantics{
        .role = PrSemanticRole_Slider,
        .states = PrSemanticStateFlag_Ranged,
        .actions = PrSemanticActionFlag_Increment | PrSemanticActionFlag_Decrement,
        .name = slider.label,
        .range = PrSemanticRange{.now = double(value), .min = double(slider.min), .max = double(slider.max)},
    };
    formaFieldSemantics(field, semantics);
    e.semantics(semantics);
    return node;
}
