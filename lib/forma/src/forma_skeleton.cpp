#include "pr/forma_skeleton.h"

#include "forma/src/forma.h"

using namespace pr_impl;

PrLayoutNode prFormaSkeleton(PrUiBuilder* builder, PrLayoutNode parent, PrFormaSkeleton skeleton) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    UiElement e = ui.div(parent, skeleton.key).shrink0().h(skeleton.height)
        .bg(formaOver(formaFade(t.colors.text, 0.08f), t.colors.surface)).animatePulse(kFormaPulseRate);
    if (skeleton.width > 0)
        e.w(skeleton.width);
    else
        e.w(uiFull());
    if (skeleton.round)
        e.roundedFull();
    else
        e.rounded(t.sizes.radius);
    return e.node();
}
