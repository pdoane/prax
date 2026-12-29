#include "pr/forma_empty.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// The widest that an empty state's text runs, in px, past which it wraps.
constexpr float kTextWidth = 384;

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaEmpty(PrUiBuilder* builder, PrLayoutNode parent, PrFormaEmpty empty) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    UiElement e = ui.div(parent, empty.key).flexCol().itemsCenter().justifyCenter().gap(s.gap * 3).w(uiFull()).minW(0)
        .p(s.padding * 3).rounded(s.radiusLarge).textCenter();
    if (empty.outlined)
        e.border(1).borderDashed().borderColor(c.borderStrong);
    UiElement header = ui.div(e).flexCol().itemsCenter().gap(s.gap).maxW(kTextWidth);
    // The icon sits in a soft square, which sets it apart from the text as a picture of what is missing.
    if (empty.icon != PrIconKind_None) {
        float side = s.icon * 2.5f;
        UiElement media = ui.div(header).flex().itemsCenter().justifyCenter().size(side).mb(s.gap * 0.5f)
            .rounded(s.radiusLarge).bg(c.sunken).textColor(c.text);
        formaIcon(ui, media, empty.icon, s.icon * 1.5f);
    }
    if (empty.title.size > 0)
        ui.div(header).medium().textSize(s.textSize * 1.125f).leadingSnug().textColor(c.text).text(empty.title);
    if (empty.description.size > 0)
        ui.div(header).leadingNormal().textColor(c.textMuted).text(empty.description);
    return ui.div(e).flexCol().itemsCenter().gap(s.gap * 2).w(uiFull()).maxW(kTextWidth).node();
}
