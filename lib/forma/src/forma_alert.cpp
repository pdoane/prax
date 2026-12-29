#include "pr/forma_alert.h"

#include "forma/src/forma.h"

using namespace pr_impl;

PrLayoutNode prFormaAlert(PrUiBuilder* builder, PrLayoutNode parent, PrFormaAlert alert) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    FormaToneColors tone = formaTone(t, alert.tone);
    bool neutral = alert.tone == PrFormaTone_Neutral;
    // The edge at the start is the tone's solid, which says the tone where color alone would be too faint.
    UiElement e = ui.div(parent, alert.key).flex().itemsStart().gap(s.gap * 1.25f).w(uiFull()).px(s.padding)
        .py(s.padding * 0.85f).rounded(s.radius * 1.5f).border(1).borderS(3).bg(neutral ? c.surface : tone.soft)
        .borderColor(neutral ? c.border : tone.softEdge).borderColor(neutral ? c.textMuted : tone.solid,
            PrUiSideFlag_Start);
    // The icon sits on the title's first line, whose leading is snug, in the title's color.
    PrColor ink = neutral ? c.text : tone.softText;
    float line = s.textSize * 1.375f;
    if (alert.icon != PrIconKind_None)
        formaIcon(ui, ui.div(e).h(line).flex().itemsCenter().node(), alert.icon, s.icon).textColor(ink);
    UiElement body = ui.div(e).flex1().minW(0).flexCol().gap(s.gap * 0.5f);
    if (alert.title.size > 0)
        ui.div(body).semibold().leadingSnug().textColor(ink).text(alert.title);
    if (alert.description.size > 0)
        ui.div(body).leadingNormal().textColor(neutral ? c.textMuted : tone.softText).text(alert.description);

    bool urgent = alert.tone == PrFormaTone_Warning || alert.tone == PrFormaTone_Danger;
    PrSemanticNodeDesc semantics{
        .role = PrSemanticRole(urgent ? PrSemanticRole_Alert : PrSemanticRole_Status),
        .name = alert.title,
        .description = alert.description,
    };
    e.semantics(semantics);
    return body.node();
}
