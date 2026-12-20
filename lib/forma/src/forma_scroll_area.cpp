#include "pr/forma_scroll_area.h"

#include "forma/src/forma.h"

using namespace pr_impl;

PrLayoutNode prFormaScrollArea(PrUiBuilder* builder, PrLayoutNode parent, PrFormaScrollArea area) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaColors& c = t.colors;
    bool across = area.axes != PrFormaScrollAxes_Vertical;
    bool down = area.axes != PrFormaScrollAxes_Horizontal;
    UiElement e = ui.div(parent, area.key).relative().rounded(t.sizes.radius)
        .overflow(across ? PrLayoutOverflow_Auto : PrLayoutOverflow_Hidden,
            down ? PrLayoutOverflow_Auto : PrLayoutOverflow_Hidden)
        .scrollbarWidth(PrLayoutScrollbarWidth_Thin).scrollbarColor(c.borderStrong, formaFade(c.borderStrong, 0));
    if (area.width > 0)
        e.w(area.width);
    else
        e.w(uiFull());
    if (area.height > 0)
        e.h(area.height);
    else
        e.h(uiFull());
    PrUiAxisFlags axes = PrUiAxisFlags((across ? PrUiAxisFlag_X : 0) | (down ? PrUiAxisFlag_Y : 0));
    formaScrollFocus(ui, e, t, axes);
    PrSemanticRole role = area.name.size > 0 ? PrSemanticRole_Region : PrSemanticRole_Group;
    e.semantics(PrSemanticNodeDesc{.role = role, .name = area.name});
    return e.node();
}
