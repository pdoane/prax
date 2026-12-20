#include "pr/forma_separator.h"

#include "pr/semantic.h"

#include "forma/src/forma.h"

using namespace pr_impl;

PrLayoutNode prFormaSeparator(PrUiBuilder* builder, PrLayoutNode parent, PrFormaOrientation orientation) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    UiElement e = ui.div(parent).shrink0().bg(t.colors.border);
    if (orientation == PrFormaOrientation_Vertical)
        e.w(1).selfStretch();
    else
        e.h(1).w(uiFull());
    bool vertical = orientation == PrFormaOrientation_Vertical;
    PrSemanticNodeDesc semantics{
        .role = PrSemanticRole_Separator,
        .states = PrSemanticStateFlags(vertical ? PrSemanticStateFlag_Vertical : 0),
    };
    e.semantics(semantics);
    return e.node();
}
