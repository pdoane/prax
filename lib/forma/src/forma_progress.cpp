#include "pr/forma_progress.h"

#include "pr/count_of.h"
#include "pr/format.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// Returns the transform list of a translation along x by `width`, a fraction of the reference box's width.
PrLayoutTransformList shifting(float width) {
    PrLayoutTransformList list{.count = 1};
    list.functions[0] = PrLayoutTransformFunction{.values = {0, 0, 0, width}, .kind = PrLayoutTransformKind_Translate};
    return list;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaProgress(PrUiBuilder* builder, PrLayoutNode parent, PrFormaProgress progress) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    float value = progress.value < 0 ? 0 : progress.value > 1 ? 1 : progress.value;
    UiElement e = ui.div(parent, progress.key).relative().shrink0().w(uiFull()).h(s.gap).roundedFull().overflowHidden()
        .bg(formaOver(formaFade(c.text, 0.1f), c.surface));
    // The fill is placed by its start, which follows the direction of the text. An indeterminate stretch, two fifths of
    // the bar, sweeps past either end, from where its end touches the start to where its start touches the end: from a
    // width of its own before the start to two and a half after it, toward the end of the line.
    UiElement fill = ui.div(e).absolute().insetY(0).roundedFull().bg(c.accent);
    if (progress.indeterminate) {
        float forward = ui.nodeDirection(parent) == PrTextDirection_Rtl ? -1.0f : 1.0f;
        PrLayoutEasing inOut{.x1 = 0.4, .x2 = 0.2, .y2 = 1, .kind = PrLayoutEasingKind_CubicBezier};
        const PrLayoutKeyframe frames[] = {
            {.transform = shifting(-forward), .easing = inOut},
            {.offset = 1, .transform = shifting(2.5f * forward)},
        };
        PrLayoutTrack sweep{
            .effect = PrLayoutEffect_Transform,
            .playback = prLayoutPlaybackDefault(),
            .timing = prLayoutEffectTimingDefault(),
            .keyframes = frames,
            .keyframeCount = countOf(frames),
            .frameRate = kFormaMotionRate,
        };
        sweep.playback.startTime = 0;
        sweep.timing.duration = 1600;
        sweep.timing.iterations = kPrF64Infinity;
        fill.start(0).w(uiPct(40)).animate(sweep);
    } else {
        fill.start(0).w(uiPct(value * 100)).transitionProperty(PrUiTransitionFlag_Layout);
    }

    char buffer[8];
    PrStringView percent = formatToBuffer(Span<char>(buffer), "{}%", uint32_t(value * 100 + 0.5f));
    PrSemanticNodeDesc semantics{
        .role = PrSemanticRole_ProgressBar,
        .states = progress.indeterminate ? PrSemanticStateFlags(PrSemanticStateFlag_Busy) : PrSemanticStateFlag_Ranged,
        .name = progress.label,
    };
    if (!progress.indeterminate) {
        semantics.value = percent;
        semantics.range = PrSemanticRange{.now = double(value) * 100, .min = 0, .max = 100};
    }
    e.semantics(semantics);
    return e.node();
}
