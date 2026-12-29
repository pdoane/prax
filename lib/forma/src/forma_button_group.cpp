#include "pr/forma_button_group.h"

#include "pr/semantic.h"

#include "forma/src/forma.h"

using namespace pr_impl;

PrLayoutNode prFormaButtonGroup(PrUiBuilder* builder, PrLayoutNode parent, PrFormaButtonGroup group) {
    UiBuilder ui(builder);
    bool vertical = group.orientation == PrFormaOrientation_Vertical;
    UiElement e = ui.div(parent, group.key).inlineFlex().itemsStretch().wFit();
    // The group joins its controls: it squares the corners that face another control, and drops the border of each
    // control after the first on the side of the one before it, which that one's border draws.
    if (vertical) {
        e.flexCol();
        e.children().notFirst().roundedT(0).borderT(0);
        e.children().notLast().roundedB(0);
    } else {
        e.children().notFirst().roundedS(0).borderS(0);
        e.children().notLast().roundedE(0);
    }
    e.semantics(PrSemanticNodeDesc{
        .role = PrSemanticRole_Group,
        .states = PrSemanticStateFlags(vertical ? PrSemanticStateFlag_Vertical : 0),
        .name = group.name,
    });
    return e.node();
}
