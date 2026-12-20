#include "pr/forma_trace.h"

#include "pr/forma_spinner.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// What a line provides: the item of the trace's list that holds it and its detail, and the indent of its text.
struct TraceLine {
    PrLayoutNode item;
    float indent;
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaTrace(PrUiBuilder* builder, PrLayoutNode parent, PrFormaTrace trace) {
    UiBuilder ui(builder);
    const PrFormaSizes& s = formaTokens(ui, parent).sizes;
    UiElement e = ui.div(parent, trace.key).flexCol().gap(s.gap * 0.25f).w(uiFull()).minW(0).textSize(s.textSmall);
    e.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_List, .name = trace.name});
    return e.node();
}

PrLayoutNode prFormaTraceLine(PrUiBuilder* builder, PrLayoutNode trace, PrFormaTraceLine line) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, trace);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    UiElement item = ui.div(trace, line.key).flexCol().minW(0);
    item.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_ListItem});
    bool opens = line.open != nullptr;
    bool control = opens || line.pressable;
    UiElement e = ui.div(item).flex().itemsCenter().gap(s.gap).minW(0).py(s.gap * 0.5f).rounded(s.radius)
        .textColor(c.textMuted);
    if (control) {
        e.pressable().focusable().cursorPointer().transitionColors();
        if (e.hovered())
            e.textColor(c.text);
        formaFocusRing(e, t, e.focusVisible());
        if (opens && prUiActivated(ui.ui(), e.node()))
            *line.open = !*line.open;
    }

    float icon = s.icon * 0.85f;
    if (line.status == PrFormaTraceStatus_Running) {
        prUiHideSemantics(ui.ui(), prFormaSpinner(builder, e.node(), {.size = icon}));
    } else if (line.status == PrFormaTraceStatus_Error) {
        formaIcon(ui, e.node(), PrIconKind_Alert, icon).shrink0().textColor(c.danger);
    } else if (line.icon != PrIconKind_None) {
        UiElement mark = formaIcon(ui, e.node(), line.icon, icon).shrink0();
        if (line.status == PrFormaTraceStatus_Pending)
            mark.opacity(0.5f);
    }
    UiElement title = ui.div(e).minW(0).truncate().text(line.title);
    if (line.status == PrFormaTraceStatus_Running)
        title.textColor(c.text).animatePulse(kFormaPulseRate);
    else if (line.status == PrFormaTraceStatus_Error)
        title.textColor(c.danger);
    else if (line.status == PrFormaTraceStatus_Pending)
        title.opacity(0.7f);
    if (line.description.size > 0)
        ui.div(e).shrink0().whitespaceNowrap().opacity(0.8f).text(line.description);
    if (opens) {
        FormaChevron way = *line.open ? FormaChevron_Down : FormaChevron_End;
        formaChevron(ui, e.node(), way, icon).shrink0();
    }

    if (control) {
        PrSemanticStateFlags states = 0;
        if (opens)
            states = PrSemanticStateFlag_Expandable | (*line.open ? PrSemanticStateFlag_Expanded : 0);
        e.semantics(PrSemanticNodeDesc{
            .role = PrSemanticRole_Button,
            .states = states,
            .actions = PrSemanticActionFlag_Press,
            .name = line.title,
            .description = line.description,
        });
    }
    bool marked = line.icon != PrIconKind_None || line.status == PrFormaTraceStatus_Running ||
        line.status == PrFormaTraceStatus_Error;
    ui.provide<TraceLine>(e.node()) = TraceLine{.item = item.node(), .indent = marked ? icon + s.gap : 0};
    return e.node();
}

PrLayoutNode prFormaTraceDetail(PrUiBuilder* builder, PrLayoutNode line) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, line);
    const PrFormaSizes& s = t.sizes;
    PrLayoutNode provider = kPrLayoutNodeNone;
    const TraceLine* found = ui.context<TraceLine>(line, 0, &provider);
    PR_ASSERT(found != nullptr && provider == line);
    UiElement detail = ui.div(found->item).flexCol().gap(s.gap * 0.5f).minW(0).ps(found->indent).pb(s.gap)
        .textColor(t.colors.textMuted);
    return detail.node();
}
