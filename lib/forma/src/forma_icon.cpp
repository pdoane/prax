#include "pr/forma_icon.h"

#include "forma/src/forma.h"

using namespace pr_impl;

PrLayoutNode prFormaIcon(PrUiBuilder* builder, PrLayoutNode parent, PrFormaIcon icon) {
    UiBuilder ui(builder);
    float size = icon.size > 0 ? icon.size : formaTokens(ui, parent).sizes.icon;
    UiElement e = formaIcon(ui, parent, icon.icon, size, icon.key);
    if (icon.label.size > 0)
        e.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Image, .name = icon.label});
    return e.node();
}
