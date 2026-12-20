#include "pr/forma_accordion.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// What an accordion provides to its sections: the key of its open section, for an accordion that opens one at a time,
// or null.
struct AccordionContext {
    PrUiKey* open;
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaAccordion(PrUiBuilder* builder, PrLayoutNode parent, PrFormaAccordion accordion) {
    UiBuilder ui(builder);
    UiElement e = ui.div(parent, accordion.key).flexCol().w(uiFull());
    ui.provide<AccordionContext>(e.node()) = AccordionContext{.open = accordion.open};
    if (accordion.name.size > 0)
        e.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Group, .name = accordion.name});
    return e.node();
}

PrLayoutNode prFormaAccordionItem(PrUiBuilder* builder, PrLayoutNode accordion, PrFormaAccordionItem item) {
    UiBuilder ui(builder);
    PrLayoutNode provider = kPrLayoutNodeNone;
    const AccordionContext* context = ui.context<AccordionContext>(accordion, 0, &provider);
    PR_ASSERT(context != nullptr && provider == accordion && item.key != 0);
    PR_ASSERT(context->open == nullptr || item.open == nullptr);
    const PrFormaTokens& t = formaTokens(ui, accordion);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    UiElement section = ui.div(accordion, item.key).flexCol().borderB(1).borderColor(c.border);
    FormaFloat& kept = ui.state<FormaFloat>(section.node());
    bool* own = item.open != nullptr ? item.open : &kept.open;
    bool open = context->open != nullptr ? *context->open == item.key : *own;
    // The header is a heading that holds the button, so that a reader lists the sections among the page's headings.
    UiElement heading = ui.div(section).flex();
    heading.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Heading, .level = 3});
    UiElement header = ui.div(heading).flex1().flex().itemsCenter().justifyBetween().gap(s.gap).py(s.padding)
        .medium().rounded(s.radius * 0.5f).cursorPointer().pressable().focusable().disabled(item.disabled);
    bool disabled = header.isDisabled();
    if (!disabled && header.clicked()) {
        open = !open;
        if (context->open != nullptr)
            *context->open = open ? item.key : 0;
        else
            *own = open;
    }
    if (!disabled && header.hovered())
        header.underline();
    formaFocusRing(header, t, header.focusVisible());
    if (disabled)
        header.opacity(0.5f).cursorNotAllowed();
    ui.div(header).minW(0).text(item.title);
    formaChevron(ui, header.node(), open ? FormaChevron_Up : FormaChevron_Down, t.sizes.icon).textColor(c.textMuted);
    PrSemanticStateFlags expanded = open ? PrSemanticStateFlag_Expanded : PrSemanticStateFlags(0);
    header.semantics(PrSemanticNodeDesc{
        .role = PrSemanticRole_Button,
        .states = PrSemanticStateFlag_Expandable | expanded,
        .actions = PrSemanticActionFlag_Press,
        .name = item.title,
    });
    PrClockTime shownAt = formaShownAt(ui, kept, open);
    if (!open)
        return kPrLayoutNodeNone;
    UiElement panel = ui.div(section).flexCol().gap(s.gap).pb(s.padding).textColor(c.textMuted).leadingNormal();
    formaEnter(panel, shownAt, UiAway{.opacity = 0});
    panel.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Region, .name = item.title});
    return panel.node();
}
