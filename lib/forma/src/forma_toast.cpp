#include "pr/forma_toast.h"

#include "pr/forma_button.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// A toast's width, its distance from the window's edges, and how long it shows unless its caller says, in px and
// milliseconds.
constexpr float kWidth = 356;
constexpr float kMargin = 16;
constexpr double kShows = 5000;

// The signals that a toast marks on itself: the round closes it, and its action was activated.
constexpr uint32_t kClosedSignal = 1u << 0;
constexpr uint32_t kActedSignal = 1u << 1;

// What a toast keeps: how long it has shown with its time running, in milliseconds, and when the last round that ran it
// was. How long a toast has shown unheld, as of the round that last built it, and whether the pointer or the focus held
// it from that round on.
struct ToastTime {
    double ran;
    PrClockTime last;
    bool started;
    bool held;
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaToaster(PrUiBuilder* builder, PrLayoutNode parent, PrFormaToaster toaster) {
    UiBuilder ui(builder);
    // The region hangs above the bottom end corner of the viewport, where the window's content ends.
    PrVec2 extent{};
    prUiExtent(ui.ui(), prLayoutTreeRoot(ui.tree()), PrUiAxisFlag_Both, &extent);
    bool rtl = ui.nodeDirection(parent) == PrTextDirection_Rtl;
    float x = rtl ? kMargin : extent.x - kMargin;
    float y = extent.y - kMargin;
    PrAppPopupPlacement corner{
        .anchor = PrRect{x, y, x, y},
        .side = PrAppPopupSide_Above,
        .align = PrAppPopupAlign_End,
        .direction = PrAppLayoutDirection(rtl ? PrAppLayoutDirection_RightToLeft : PrAppLayoutDirection_LeftToRight),
    };
    const PrFormaTokens& t = formaTokens(ui, parent);
    UiElement e = ui.popup({
        .from = parent,
        .key = formaPortalKey(ui, parent, FormaFloatKind_Toaster, toaster.key),
        .placement = corner,
        .flags = PrUiFlag_Transparent,
        .takesFocus = false,
    });
    formaFloatText(e, t);
    e.flexCol().gap(t.sizes.gap).w(kWidth);
    e.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Region, .name = "Notifications"});
    return e.node();
}

PrLayoutNode prFormaToast(PrUiBuilder* builder, PrLayoutNode toaster, PrFormaToast toast) {
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    const PrFormaTokens& t = formaTokens(ui, toaster);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    UiElement e = ui.div(toaster, toast.key).relative().flex().itemsStart().gap(s.gap * 1.5f).p(s.padding).pe(36)
        .bg(c.surface).border(1).borderColor(c.border).rounded(s.radiusLarge) .shadowLg(PrColor{0, 0, 0, t.dark ? 0.5f : 0.12f});
    formaEnter(e, formaShownAt(ui, ui.state<FormaFloat>(e.node()), true), UiAway{.opacity = 0, .translateY = 12});
    if (toast.tone != PrFormaTone_Neutral) {
        FormaToneColors tone = formaTone(t, toast.tone);
        ui.div(e).size(8).mt(s.textSize * 0.75f - 4).shrink0().roundedFull().bg(tone.solid);
    }
    UiElement text = ui.div(e).flex1().minW(0).flexCol().gap(2);
    if (toast.title.size > 0)
        ui.div(text).semibold().leadingSnug().text(toast.title);
    if (toast.description.size > 0)
        ui.div(text).textColor(c.textMuted).leadingNormal().text(toast.description);
    bool closed = false;
    if (toast.action.size > 0) {
        PrLayoutNode action =
            prFormaButton(ui.handle(), e.node(), {.label = toast.action}, {.size = PrFormaSize_Small});
        if (prFormaActivated(ui.handle(), action)) {
            prUiSignal(context, e.node(), &kFormaOwner, kActedSignal);
            closed = true;
        }
    }
    UiElement closer = ui.div(e).absolute().top(8).end(8).size(22).flex().itemsCenter().justifyCenter()
        .rounded(s.radius).textColor(c.textMuted).textSize(16).cursorPointer().pressable().focusable();
    if (closer.hovered())
        closer.bg(formaOver(c.hover, c.surface)).textColor(c.text);
    formaFocusRing(closer, t, closer.focusVisible());
    closer.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Button, .actions = PrSemanticActionFlag_Press, .name = "Close"});
    formaIcon(ui, closer.node(), PrIconKind_Close, s.icon);
    closed = closed || prUiActivated(context, closer.node());

    // The toast's time runs while the pointer and the focus are away from its region, and the toast builds again at the
    // moment that it runs out. A round builds it when the hold changes, so the time since the last build ran unless
    // that build saw it held.
    ToastTime& time = ui.state<ToastTime>(e.node());
    PrClockTime now = ui.time();
    bool held = prUiIsHovered(context, toaster) || prUiIsFocusWithin(context, toaster);
    if (time.started && !time.held)
        time.ran += now - time.last;
    time.started = true;
    time.last = now;
    time.held = held;
    double shows = toast.milliseconds > 0 ? toast.milliseconds : kShows;
    if (time.ran >= shows)
        closed = true;
    else if (!held && shows < kPrF64Infinity)
        prUiRequestMotionAt(context, e.node(), now + (shows - time.ran));
    if (closed)
        prUiSignal(context, e.node(), &kFormaOwner, kClosedSignal);

    bool urgent = toast.tone == PrFormaTone_Warning || toast.tone == PrFormaTone_Danger;
    e.semantics(PrSemanticNodeDesc{
        .role = PrSemanticRole(urgent ? PrSemanticRole_Alert : PrSemanticRole_Status),
        .name = toast.title,
        .description = toast.description,
    });
    return e.node();
}

bool prFormaToastClosed(PrUiBuilder* builder, PrLayoutNode toast) {
    return prUiSignaled(prUiBuilderUi(builder), toast, &kFormaOwner, kClosedSignal);
}

bool prFormaToastActed(PrUiBuilder* builder, PrLayoutNode toast) {
    return prUiSignaled(prUiBuilderUi(builder), toast, &kFormaOwner, kActedSignal);
}
