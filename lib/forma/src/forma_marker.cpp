#include "pr/forma_marker.h"

#include "pr/forma_spinner.h"

#include "forma/src/forma.h"

using namespace pr_impl;

PrLayoutNode prFormaMarker(PrUiBuilder* builder, PrLayoutNode parent, PrFormaMarker marker) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    UiElement e = ui.div(parent, marker.key).flex().itemsCenter().gap(s.gap).w(uiFull()).minW(0).textSize(s.textSmall)
        .textColor(c.textMuted);
    bool separator = marker.variant == PrFormaMarkerVariant_Separator;
    if (marker.variant == PrFormaMarkerVariant_Border)
        e.pb(s.gap).borderB(1).borderColor(c.border);
    // A separator's rules run from either side of its text to the edges.
    if (separator)
        ui.div(e).flex1().h(1).bg(c.border);
    // The spinner shows what the text says, which a reader of the screen hears alone.
    float icon = s.icon * 0.85f;
    if (marker.busy)
        prUiHideSemantics(ui.ui(), prFormaSpinner(builder, e.node(), {.size = icon}));
    else if (marker.icon != PrIconKind_None)
        formaIcon(ui, e.node(), marker.icon, icon).shrink0();
    UiElement text = ui.div(e).minW(0).truncate().text(marker.text);
    if (!separator)
        text.flex1();
    if (marker.busy)
        text.animatePulse(kFormaPulseRate);
    if (separator)
        ui.div(e).flex1().h(1).bg(c.border);
    PrSemanticRole role = marker.status ? PrSemanticRole_Status : PrSemanticRole_Paragraph;
    e.semantics(PrSemanticNodeDesc{.role = role});
    return e.node();
}
