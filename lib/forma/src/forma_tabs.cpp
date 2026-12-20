#include "pr/forma_tabs.h"

#include "forma/src/forma.h"

using namespace pr_impl;

PrLayoutNode prFormaTabList(PrUiBuilder* builder, PrLayoutNode parent, PrFormaTabList list) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    UiElement e = ui.div(parent, list.key).flex().itemsStretch().gap(t.sizes.gap * 0.5f).w(uiFull()).borderB(1)
        .borderColor(t.colors.border).disabled(list.disabled);
    formaProvideChoices(ui, e, FormaChoicesKind_Tabs, PrFormaSize_Regular, PrUiFlag_FocusGroupX, true);
    PrSemanticNodeDesc semantics{.role = PrSemanticRole_TabList, .name = list.name};
    e.semantics(semantics);
    return e.node();
}

PrLayoutNode prFormaTab(PrUiBuilder* builder, PrLayoutNode list, PrFormaTab tab) {
    UiBuilder ui(builder);
    formaChoicesOf(ui, list, FormaChoicesKind_Tabs);
    const PrFormaTokens& t = formaTokens(ui, list);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    // The tab's lower edge lies over the row's, as the accent while it is selected.
    UiElement e = ui.div(list, tab.key).relative().flex().itemsCenter().justifyCenter().h(s.control).mb(-1)
        .px(s.padding * 0.85f).borderB(2).medium().whitespaceNowrap().cursorPointer().transitionColors().pressable()
        .disabled(tab.disabled);
    e.focusable().focusDefault(tab.selected);
    bool disabled = e.isDisabled();
    bool hovered = !disabled && e.hovered();
    PrColor clear = formaFade(c.accent, 0);
    if (tab.selected)
        e.textColor(c.text).borderColor(c.accent);
    else
        e.textColor(hovered ? c.text : c.textMuted).borderColor(hovered ? c.borderStrong : clear);
    formaFocusRing(e, t, e.focusVisible());
    if (disabled)
        e.opacity(0.5f).cursorNotAllowed();

    PrSemanticNodeDesc semantics{
        .role = PrSemanticRole_Tab,
        .states = PrSemanticStateFlag_Selectable | PrSemanticStateFlags(tab.selected ? PrSemanticStateFlag_Selected : 0),
        .actions = PrSemanticActionFlag_Press,
        .name = tab.label,
    };
    e.semantics(semantics);
    if (tab.label.size > 0)
        e.text(tab.label);
    return e.node();
}

PrLayoutNode prFormaTabPanel(PrUiBuilder* builder, PrLayoutNode parent, PrFormaTabPanel panel) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    // The panel is a stop of Tab after the tabs, as Tab reaches what it shows even where nothing in it takes focus.
    UiElement e = ui.div(parent, panel.key).flexCol().gap(t.sizes.gap).w(uiFull()).pt(t.sizes.padding)
        .rounded(t.sizes.radius).focusable();
    formaFocusRing(e, t, e.focusVisible());
    PrSemanticNodeDesc semantics{.role = PrSemanticRole_TabPanel, .name = panel.name};
    e.semantics(semantics);
    return e.node();
}
