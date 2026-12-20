#include "pr/forma_kbd.h"

#include "forma/src/forma.h"

using namespace pr_impl;

PrLayoutNode prFormaKbd(PrUiBuilder* builder, PrLayoutNode parent, PrFormaKbd kbd) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    // A cap whose lower edge is thicker, as a key's side shows below its face.
    UiElement e = ui.div(parent).inlineFlex().itemsCenter().justifyCenter().shrink0().h(s.textSmall + 8)
        .minW(s.textSmall + 8).px(5).rounded(s.radius * 0.7f).border(1).borderB(2).borderColor(c.borderStrong)
        .bg(c.sunken).textColor(c.textMuted).fontMono().textSize(s.textSmall).leading(s.textSmall + 4).medium()
        .whitespaceNowrap();
    e.text(kbd.keys);
    return e.node();
}
