#include "pr/forma_text.h"

#include "pr/semantic.h"

#include "forma/src/forma.h"

using namespace pr_impl;

PrLayoutNode prFormaText(PrUiBuilder* builder, PrLayoutNode parent, PrFormaText text) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    UiElement e = ui.div(parent);
    uint8_t level = 0;
    PrColor color = c.text;
    switch (text.role) {
        case PrFormaTextRole_Title:
            e.textSize(s.textSize * 1.6f).semibold().leadingTight();
            level = 1;
            break;
        case PrFormaTextRole_Heading:
            e.textSize(s.textSize * 1.15f).semibold().leadingSnug();
            level = 2;
            break;
        case PrFormaTextRole_Label:
            e.textSize(s.textSize).medium().leadingSnug();
            break;
        case PrFormaTextRole_Caption:
            e.textSize(s.textSmall).leadingNormal();
            color = c.textMuted;
            break;
        default:
            e.textSize(s.textSize).leadingNormal();
            break;
    }
    e.textColor(text.muted ? c.textMuted : color);
    if (level > 0) {
        PrSemanticNodeDesc semantics{.role = PrSemanticRole_Heading, .level = level};
        e.semantics(semantics);
    }
    e.text(text.text);
    return e.node();
}
