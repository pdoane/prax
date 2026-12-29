#include "pr/forma_message_scroller.h"

#include "pr/forma_button.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// The distance in px from its end within which a scroller is at its end, which a fraction of a pixel of rounding is.
constexpr float kEndReach = 0.5f;

// What a scroller's transcript provides: its viewport, and the list of its rows for a scroller that virtualizes.
struct MessageScroller {
    PrLayoutNode viewport;
    PrUiVirtualList* PR_NULLABLE list;
};

// Returns what `transcript` provides.
const MessageScroller& scrollerOf(UiBuilder& ui, PrLayoutNode transcript) {
    PrLayoutNode provider = kPrLayoutNodeNone;
    const MessageScroller* scroller = ui.context<MessageScroller>(transcript, 0, &provider);
    PR_ASSERT(scroller != nullptr && provider == transcript);
    return *scroller;
}

// Returns the space between the rows of a transcript, half of which each row has on each side, so that a row's place
// does not depend on the rows around it.
float rowGap(const PrFormaSizes& s) {
    return s.gap * 2.5f;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaMessageScroller(PrUiBuilder* builder, PrLayoutNode parent, PrFormaMessageScroller scroller) {
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    UiElement e = ui.div(parent, scroller.key).relative().flex().flexCol().sizeFull().minH(0);
    UiElement viewport = ui.div(e).flex1().minH(0).flexCol().overflowYAuto().scrollbarWidth(PrLayoutScrollbarWidth_Thin)
        .scrollbarColor(c.borderStrong, formaFade(c.borderStrong, 0)).scrollP(s.padding);
    // The rows of a scroller that does not virtualize run from the viewport's bottom, which is its scroll origin: it
    // opens at its end and stays there as rows arrive, rows added above leave what it shows in place, and scroll
    // anchoring holds what it shows while it is scrolled away from its end (css-overflow-3/#scroll-origin). The list of
    // a scroller that virtualizes follows its end so.
    if (!scroller.virtualized)
        viewport.flexColReverse();
    bool scrolls = formaScrollFocus(ui, viewport, t, PrUiAxisFlag_Y);
    viewport.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Region, .name = scroller.name});
    // The transcript fills the viewport at least, so that a short one starts at its top.
    float pad = s.padding * 1.5f;
    float half = rowGap(s) / 2;
    UiElement log = ui.div(viewport).shrink0().minH(uiFull()).flexCol().px(pad).py(pad > half ? pad - half : 0);
    PrSemanticStateFlags busy = scroller.busy ? PrSemanticStateFlag_Busy : 0;
    log.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Log, .states = busy});
    PrUiVirtualList* list = nullptr;
    if (scroller.virtualized) {
        float size = scroller.rowSize > 0 ? scroller.rowSize : s.control * 2;
        list = formaProvideRows(ui, {
            .container = viewport.node(),
            .parent = log.node(),
            .size = size,
            .followsEnd = true,
        });
    }
    ui.provide<MessageScroller>(log.node()) = MessageScroller{.viewport = viewport.node(), .list = list};

    // Away from the end, a button over the bottom of the view scrolls back to it.
    PrLayoutScrollVec target{};
    prUiScrollTarget(context, viewport.node(), &target);
    bool away = list != nullptr ? !prUiVirtualListAtEnd(list) : prLayoutScrollVecToPx(target).y < -double(kEndReach);
    if (scrolls && away) {
        UiElement place = ui.div(e).absolute().bottom(s.padding).insetX(0).flex().justifyCenter().pointerEventsNone();
        UiElement holder = ui.div(place).pointerEventsAuto().rounded(s.radius).shadowMd();
        PrLayoutNode jump = prFormaButton(builder, holder.node(), {
            .label = "Scroll to the latest message",
            .icon = PrIconKind_ChevronDown,
            .iconOnly = true,
        }, {.variant = PrFormaButtonVariant_Secondary, .size = PrFormaSize_Small});
        if (prFormaActivated(builder, jump))
            prFormaMessageScrollerScrollToEnd(builder, log.node(), PrUiScrollBehavior_Smooth);
    }
    return log.node();
}

void prFormaMessageScrollerScrollToEnd(PrUiBuilder* builder, PrLayoutNode transcript, PrUiScrollBehavior behavior) {
    UiBuilder ui(builder);
    const MessageScroller& scroller = scrollerOf(ui, transcript);
    if (scroller.list != nullptr) {
        prUiVirtualListScrollToEnd(ui.ui(), scroller.list);
        return;
    }
    PrLayoutScrollVec target{};
    prUiScrollTarget(ui.ui(), scroller.viewport, &target);
    prUiScrollTo(ui.ui(), scroller.viewport, PrLayoutScrollVec{.x = target.x, .y = 0}, behavior);
}

PrLayoutNode prFormaMessageScrollerRow(PrUiBuilder* builder, PrLayoutNode transcript, PrFormaMessageScrollerRow row) {
    UiBuilder ui(builder);
    float half = rowGap(formaTokens(ui, transcript).sizes) / 2;
    return UiElement(&ui, formaRow(ui, transcript, row.key, row.index)).flexCol().py(half).node();
}

PrLayoutNode prFormaMessageScrollerHistory(PrUiBuilder* builder, PrLayoutNode transcript, PrUiKey key) {
    UiBuilder ui(builder);
    float half = rowGap(formaTokens(ui, transcript).sizes) / 2;
    return ui.div(transcript, key).flex().justifyCenter().py(half).overflowAnchorNone().node();
}
