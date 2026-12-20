#include "pr/forma_badge.h"

#include "forma/src/forma.h"

using namespace pr_impl;

PrLayoutNode prFormaBadge(PrUiBuilder* builder, PrLayoutNode parent, PrFormaBadge badge, PrFormaBadgeStyle style) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    FormaToneColors tone = formaTone(t, style.tone);
    UiElement e = ui.div(parent, badge.key).inlineFlex().itemsCenter().shrink0().h(s.textSmall + 8)
        .px(s.textSmall * 0.6f).roundedFull().border(1).textSize(s.textSmall).leading(s.textSmall + 4).medium()
        .whitespaceNowrap();
    switch (style.appearance) {
        case PrFormaBadgeAppearance_Solid:
            e.bg(tone.solid).borderColor(tone.solid).textColor(tone.onSolid);
            break;
        case PrFormaBadgeAppearance_Outline:
            e.bg(formaFade(tone.solid, 0))
                .borderColor(style.tone == PrFormaTone_Neutral ? t.colors.borderStrong : tone.softEdge)
                .textColor(tone.softText);
            break;
        default:
            e.bg(tone.soft).borderColor(tone.soft).textColor(tone.softText);
            break;
    }
    e.text(badge.label);
    return e.node();
}
