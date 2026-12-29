#include "pr/forma_breadcrumb.h"

#include "forma/src/forma.h"

using namespace pr_impl;

PrLayoutNode prFormaBreadcrumb(PrUiBuilder* builder, PrLayoutNode parent, PrFormaBreadcrumb breadcrumb) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    UiElement nav = ui.div(parent, breadcrumb.key);
    nav.semantics(PrSemanticNodeDesc{
        .role = PrSemanticRole_Navigation,
        .name = breadcrumb.name.size > 0 ? breadcrumb.name : PrStringView("Breadcrumb"),
    });
    UiElement list = ui.div(nav).flex().flexWrap().itemsCenter().gap(t.sizes.gap * 0.5f).textColor(t.colors.textMuted);
    list.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_List});
    return list.node();
}

PrLayoutNode prFormaBreadcrumbItem(PrUiBuilder* builder, PrLayoutNode breadcrumb, PrFormaBreadcrumbItem item) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, breadcrumb);
    const PrFormaColors& c = t.colors;
    UiElement step = ui.div(breadcrumb, item.key).flex();
    step.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_ListItem});
    UiElement label = ui.div(step).rounded(t.sizes.radius * 0.5f);
    if (item.current) {
        label.textColor(c.text);
        label.semantics(PrSemanticNodeDesc{
            .role = PrSemanticRole_Link,
            .current = PrSemanticCurrent_Page,
            .name = item.label,
        });
    } else {
        label.cursorPointer().transitionColors().pressable().focusable();
        label.textColor(label.hovered() ? c.text : c.textMuted);
        formaFocusRing(label, t, label.focusVisible());
        label.semantics(PrSemanticNodeDesc{
            .role = PrSemanticRole_Link,
            .actions = PrSemanticActionFlag_Press,
            .name = item.label,
        });
    }
    label.text(item.label);
    return label.node();
}

PrLayoutNode prFormaBreadcrumbSeparator(PrUiBuilder* builder, PrLayoutNode breadcrumb,
        PrFormaBreadcrumbSeparator separator) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, breadcrumb);
    UiElement e = ui.div(breadcrumb, separator.key).flex().itemsCenter();
    formaChevron(ui, e.node(), FormaChevron_End, t.sizes.icon * 0.875f).textColor(t.colors.textMuted);
    return e.node();
}
