#include "pr/forma_spinner.h"

#include "forma/src/forma.h"

using namespace pr_impl;

PrLayoutNode prFormaSpinner(PrUiBuilder* builder, PrLayoutNode parent, PrFormaSpinner spinner) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaColors& c = t.colors;
    float size = spinner.size > 0 ? spinner.size : t.sizes.textSize * 1.15f;
    float stroke = size >= 24 ? 3.0f : 2.0f;
    // A faint ring, a quarter of which is the accent, turning.
    UiElement e = ui.div(parent, spinner.key).shrink0().size(size).roundedFull().border(stroke)
        .borderColor(formaOver(formaFade(c.text, 0.15f), c.surface)).borderColor(c.accent, PrUiSideFlag_Top)
        .animateSpin(kFormaMotionRate);
    PrSemanticNodeDesc semantics{
        .role = PrSemanticRole_ProgressBar,
        .states = PrSemanticStateFlag_Busy,
        .name = spinner.label.size > 0 ? spinner.label : PrStringView("Loading"),
    };
    e.semantics(semantics);
    return e.node();
}
