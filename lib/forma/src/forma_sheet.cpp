#include "pr/forma_sheet.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// A sheet's width at the start or the end, and its greatest height at the top or the bottom, in px, unless its caller
// gives one.
constexpr float kWidth = 384;
constexpr float kHeight = 480;

// The part of a drawer's height that a drag down goes past for the drawer to close as the drag lets go, unless it
// flings the drawer, and the milliseconds that a drawer takes to spring back from a drag that does not close it.
constexpr float kDismiss = 0.25f;
constexpr double kSpringBack = 200;

// The owner of a drawer's pull.
constexpr char kPullOwner = 0;

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaSheet(PrUiBuilder* builder, PrLayoutNode parent, PrFormaSheet sheet) {
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    if (!*sheet.open) {
        formaDialogTrigger(ui, sheet.trigger, kPrLayoutNodeNone);
        return kPrLayoutNodeNone;
    }
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    static const PrUiDialogEdge kEdges[] = {
        PrUiDialogEdge_Bottom, PrUiDialogEdge_Top, PrUiDialogEdge_Start, PrUiDialogEdge_End,
    };
    PrUiDialogEdge edge = kEdges[sheet.side];
    bool across = sheet.side == PrFormaSide_Start || sheet.side == PrFormaSide_End;
    PrColor scrim{0, 0, 0, t.dark ? 0.6f : 0.4f};
    UiElement e = ui.dialog(parent, formaPortalKey(ui, parent, FormaFloatKind_Sheet, sheet.key), scrim, {.edge = edge});
    formaDialogTrigger(ui, sheet.trigger, e.node());
    PrClockTime shownAt = formaShownAt(ui, ui.state<FormaFloat>(e.node()), true);
    float padding = s.padding * 1.7f;
    formaFloatText(e, t);
    e.relative().flexCol().gap(s.gap * 2).p(padding).bg(c.surface).borderColor(c.border)
        .shadow2xl(PrColor{0, 0, 0, t.dark ? 0.6f : 0.25f});
    // The sheet slides in from its edge by its own extent, and its rule and its rounded corners face the window.
    float size = sheet.size > 0 ? sheet.size : across ? kWidth : kHeight;
    bool rtl = ui.nodeDirection(parent) == PrTextDirection_Rtl;
    bool close = false;
    // A drawer at the bottom follows a drag down from anywhere in it that no control of its own takes, and closes if
    // the drag lets go far enough down, or else springs back.
    float pull = 0;
    if (sheet.side == PrFormaSide_Bottom) {
        PrVec2 extent{};
        prUiExtent(context, e.node(), PrUiAxisFlag_Y, &extent);
        PrUiDrag drag{};
        e.touchDrags(PrUiFlag_TouchDragY);
        bool dragging = e.dragged(&drag) && drag.moved && !drag.cancelled;
        float reach = dragging && drag.position.y > drag.origin.y ? drag.position.y - drag.origin.y : 0;
        bool holding = dragging && !drag.released;
        bool flung = drag.velocity.y > kFormaFling;
        close = dragging && drag.released && (reach > extent.y * kDismiss || flung);
        if (holding)
            e.cursor(PrAppCursor_Grabbing);
        PrLayoutEasing easing = uiCubicBezier(0, 0, 0.2, 1);
        pull = prUiTween(context, e.node(), &kPullOwner, 0, holding ? reach : 0, holding ? 0 : kSpringBack, 0, &easing);
    }
    UiAway away;
    switch (sheet.side) {
        case PrFormaSide_Top:
            e.wFull().maxH(size).borderB(1).roundedB(s.radiusLarge * 1.5f);
            away.translateY = uiPct(-100);
            break;
        case PrFormaSide_Start:
            e.w(size).maxW(uiFull()).hFull().borderE(1);
            away.translateX = uiPct(rtl ? 100 : -100);
            break;
        case PrFormaSide_End:
            e.w(size).maxW(uiFull()).hFull().borderS(1);
            away.translateX = uiPct(rtl ? -100 : 100);
            break;
        default:
            e.wFull().maxH(size).borderT(1).roundedT(s.radiusLarge * 1.5f).translateY(pull);
            away.translateY = uiPct(100);
            break;
    }
    formaEnter(e, shownAt, away);
    // A drawer at the bottom shows a handle above its title, which says that it drags.
    if (sheet.side == PrFormaSide_Bottom)
        ui.div(e).selfCenter().w(48).h(5).roundedFull().bg(c.borderStrong).mb(-s.gap).cursor(PrAppCursor_Grab);
    formaDialogHeader(ui, e, t, sheet.title, sheet.description, true);
    UiElement body = ui.div(e).flexAuto().minH(0).flexCol().gap(s.gap * 2).overflowYAuto();
    close = close || prUiKeyPressed(context, e.node(), PrAppKey_Escape, 0) || prUiPressedOutside(context, e.node(), 0);
    close = formaDialogCloser(ui, e, t, padding * 0.6f) || close;
    e.semantics(PrSemanticNodeDesc{
        .role = PrSemanticRole_Dialog,
        .states = PrSemanticStateFlag_Modal,
        .name = sheet.title,
        .description = sheet.description,
    });
    // The round that closes the sheet still shows it, and the next removes it.
    if (close)
        *sheet.open = false;
    return body.node();
}
