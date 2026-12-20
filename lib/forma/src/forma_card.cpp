#include "pr/forma_card.h"

#include "forma/src/forma.h"

using namespace pr_impl;

PrLayoutNode prFormaCard(PrUiBuilder* builder, PrLayoutNode parent, PrFormaCard card) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    UiElement e = ui.div(parent, card.key).flexCol().gap(s.gap * 1.5f).p(s.padding * 1.5f).rounded(s.radiusLarge)
        .bg(t.colors.surface).border(1).borderColor(t.colors.border);
    if (card.elevation == PrFormaCardElevation_Raised)
        e.shadowSm(PrColor{0, 0, 0, t.dark ? 0.4f : 0.08f});
    return e.node();
}
