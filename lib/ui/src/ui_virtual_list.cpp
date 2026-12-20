// Virtual lists in an immediate-mode frame: a list's window, its items, their measures, the room around them, and its
// scroll container's offset and range.

#include "pr/ui_virtual_list.h"

#include "pr/hash.h"
#include "pr/layout_query.h"
#include "pr/layout_style.h"
#include "pr/layout_tree.h"
#include "pr/raw_array.h"

namespace pr_impl {

namespace {

// The key under which a list keeps its state on its container.
constexpr char kUiVirtualListOwner = 0;

// The distance in px from its end within which a list shows its end, which a fraction of a pixel of rounding is.
constexpr double kEndReach = 0.5;

// The key of a held item's holder among the list's items.
constexpr PrUiKey kHolderKey = 0x686f6c646572;

// An item that a round created in the window.
struct VirtualItem {
    uint32_t item;
    PrLayoutNode node;
};

// What a list keeps between rounds.
struct VirtualListState {
    PrLayoutTree* tree;
    PrLayoutVirtualList* sizes;
    PrLayoutStyleIndex holderStyle; // the holder of a held item, which takes no room and shows nothing

    PrUiVirtualListDesc desc;         // what the round's build asked for
    PrLayoutVirtualListPort port;     // the scrollport and the room around the items at the last layout
    double paddingStart;              // the scroll padding at the start of the axis
    double paddingEnd;                // the scroll padding at its end
    int64_t placed;                   // the offset along the axis that the list last gave the container, in raw units
    int64_t placedEnd;                // the offset at the end of the range that the list last gave the container
    PrLayoutVirtualListWindow window; // the window of the round
    uint32_t focused;                 // the item that held focus when it was last created, or none
    uint32_t held;                    // the item that the round holds, or none
    uint32_t heldLast;                // the item that the last round held, which took no room, or none
    uint32_t revealing;               // the item that the list reveals again as it learns sizes around it, or none
    uint32_t focusing;                // the item that a key moved focus to, which takes it once it is created, or none
    int32_t heading;                  // the way that a move of focus goes on past an item that takes none: 1, -1 or 0
    RawArray<VirtualItem> items;      // the items of the window that the round created, which the next one measures
    bool unmeasured;                  // an item of the round has no measure from the last layout
    bool atEnd;                       // the list showed its end as last placed, or as the user's scroll left it
    bool following;                   // the round keeps the list at its end
    bool endHeld;                     // a scroll reached the end, which holds while the list learns the sizes there
};

// Returns the greatest offset of the list, at which it shows its end.
double endOffset(const VirtualListState& list) {
    return prLayoutVirtualListLength(list.sizes) + list.port.after - list.port.size;
}

// Returns true if the list shows its end.
bool showsEnd(const VirtualListState& list) {
    double end = endOffset(list);
    return end <= -list.port.before || prLayoutVirtualListOffset(list.sizes) >= end - kEndReach;
}

// Returns `item` where a splice of `removed` items at `at` for `added` moves it, or none if it removed it.
uint32_t spliced(uint32_t item, uint32_t at, uint32_t removed, uint32_t added) {
    if (item == kPrUiVirtualListNone || item < at)
        return item;
    if (item < at + removed)
        return kPrUiVirtualListNone;
    return item - removed + added;
}

// Returns the style of a held item's holder: a block out of flow that takes no room and clips what it holds. The caller
// releases it.
PrLayoutStyleIndex makeHolderStyle(PrLayoutTree* tree) {
    PrLayoutBoxStyle box = prLayoutBoxStyleDefault();
    box.display = PrLayoutDisplay_Block;
    box.position = PrLayoutPosition_Absolute;
    box.width = prLayoutLengthPx(0);
    box.height = prLayoutLengthPx(0);
    box.overflowX = PrLayoutOverflow_Clip;
    box.overflowY = PrLayoutOverflow_Clip;
    PrLayoutStyle record = prLayoutStyleDefault();
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleCreate(tree, &box);
    PrLayoutStyleIndex style = prLayoutStyleIntern(tree, &record);
    prLayoutStyleRetain(tree, style);
    return style;
}

void destroyList(void* state) {
    VirtualListState& list = *static_cast<VirtualListState*>(state);
    prLayoutVirtualListDestroy(list.sizes);
    prLayoutStyleRelease(list.tree, list.holderStyle);
    list.items.reset();
}

// Returns true if the list's items follow X.
bool alongX(const VirtualListState& list) {
    return (list.desc.axis & PrUiAxisFlag_X) != 0;
}

// Returns the component of `v` along the list's axis.
int64_t along(const VirtualListState& list, PrLayoutScrollVec v) {
    return alongX(list) ? v.x : v.y;
}

// Returns the list's offset as the container takes it, in raw units, past the room before the items: negative from an
// origin at the axis's end.
int64_t containerOffset(const VirtualListState& list, double offset) {
    double px = offset + list.port.before;
    return prLayoutScrollVecFromPx(PrDVec2{list.desc.reversed ? -px : px, 0}).x;
}

// Notes the offsets of the container over which the window's items cover the scrollport, so that a round keeps the
// build that chose the window while a scroll keeps the container's offset among them, and builds it again for the items
// past them (prUiScrollHolds). The window's first item bounds the offsets before, unless it is the list's first, and
// its last the offsets after, unless it is the list's last.
void holdWindow(PrUi* ui, const VirtualListState& list) {
    constexpr int64_t kNoLimit = INT64_MAX;
    uint32_t count = prLayoutVirtualListCount(list.sizes);
    int64_t before = -kNoLimit;
    int64_t after = kNoLimit;
    if (list.window.first < list.window.end && list.window.first > 0)
        before = containerOffset(list, prLayoutVirtualListStart(list.sizes, list.window.first));
    if (list.window.first < list.window.end && list.window.end < count)
        after = containerOffset(list, prLayoutVirtualListStart(list.sizes, list.window.end) - list.port.size);
    // A reversed list's offsets run toward its start.
    if (list.desc.reversed) {
        int64_t low = after == kNoLimit ? -kNoLimit : after;
        after = before == -kNoLimit ? kNoLimit : before;
        before = low;
    }
    PrLayoutScrollVec low{-kNoLimit, -kNoLimit};
    PrLayoutScrollVec high{kNoLimit, kNoLimit};
    (alongX(list) ? low.x : low.y) = before;
    (alongX(list) ? high.x : high.y) = after;
    prUiScrollHolds(ui, list.desc.container, low, high);
}

// Learns from the last layout the scrollport, the room that the container's content has before the items of the last
// round's window and after them, and the scroll padding along the axis, in the axis's direction.
void measurePort(PrUi* ui, VirtualListState& list) {
    PrLayoutTree* tree = list.tree;
    PrLayoutNode container = list.desc.container;
    bool x = alongX(list);
    bool reversed = list.desc.reversed;
    PrVec2 port{};
    list.port.size = prUiScrollport(ui, container, list.desc.axis, &port) ? double(x ? port.x : port.y) : 0;
    PrLayoutScrollInfo info{};
    if (!prLayoutNodeScrollInfo(tree, container, &info) || !info.scrollContainer)
        return;
    PrLayoutUnit padding[PrRectSide_Count] = {};
    if (prLayoutNodeScrollPadding(tree, container, padding)) {
        PrRectSide low = x ? PrRectSide_Left : PrRectSide_Top;
        PrRectSide high = x ? PrRectSide_Right : PrRectSide_Bottom;
        PrRectSide start = reversed ? high : low;
        PrRectSide end = reversed ? low : high;
        list.paddingStart = double(prLayoutUnitToPx(padding[start]));
        list.paddingEnd = double(prLayoutUnitToPx(padding[end]));
    }
    if (list.items.count == 0)
        return;
    // The items and the content, from the unscrolled scrollport's top left.
    PrRect box = prLayoutRectToPx(prLayoutNodeBounds(tree, container, PrLayoutCoordinates_Layout));
    PrVec2 origin{box.left + prLayoutUnitToPx(info.portOffset.x), box.top + prLayoutUnitToPx(info.portOffset.y)};
    auto from = [&](PrLayoutNode node) {
        PrRect r = prLayoutRectToPx(prLayoutNodeBounds(tree, node, PrLayoutCoordinates_Layout));
        return PrRect{r.left - origin.x, r.top - origin.y, r.right - origin.x, r.bottom - origin.y};
    };
    PrRect first = from(list.items.data[0].node);
    PrRect last = from(list.items.data[list.items.count - 1].node);
    PrRect content = prLayoutRectToPx(info.content);
    PrVec2 extent{prLayoutUnitToPx(info.portExtent.x), prLayoutUnitToPx(info.portExtent.y)};
    double before = 0;
    double after = 0;
    if (x && !reversed) {
        before = double(first.left);
        after = double(content.right - last.right);
    } else if (x) {
        before = double(extent.x - first.right);
        after = double(last.left - content.left);
    } else if (!reversed) {
        before = double(first.top);
        after = double(content.bottom - last.bottom);
    } else {
        before = double(extent.y - first.bottom);
        after = double(last.top - content.top);
    }
    list.port.before = before > 0 ? before : 0;
    // The scrolling area is never shorter than the scrollport, so the room after the items is learned only from content
    // that is longer, as a window of too few items, before the list knows its scrollport, is not.
    double length = double(x ? content.right - content.left : content.bottom - content.top);
    if (length > list.port.size + kEndReach)
        list.port.after = after > 0 ? after : 0;
}

// Returns `v` with its component along the list's axis replaced by `value`.
PrLayoutScrollVec withAlong(const VirtualListState& list, PrLayoutScrollVec v, int64_t value) {
    return alongX(list) ? PrLayoutScrollVec{value, v.y} : PrLayoutScrollVec{v.x, value};
}

// Scrolls the list by the least that shows `item` in the area that the scroll padding leaves, once the list counts it.
void reveal(VirtualListState& list, uint32_t item) {
    if (item >= prLayoutVirtualListCount(list.sizes))
        return;
    double start = prLayoutVirtualListStart(list.sizes, item);
    double end = prLayoutVirtualListStart(list.sizes, item + 1);
    prLayoutVirtualListReveal(list.sizes, start - list.paddingStart, end + list.paddingEnd);
}

// Moves focus to `item`: reveals it, and focuses it as the list creates it, or if it takes no focus, the nearest item
// past it that does, a step of `heading` at a time, or none for a heading of 0.
void focusItem(VirtualListState& list, uint32_t item, int32_t heading) {
    list.focusing = item;
    list.heading = heading;
    reveal(list, item);
    list.revealing = item;
    list.following = false;
}

// Returns the item that `key` moves focus to from `from` in a list of `count` items, or none for a key that moves it
// nowhere, and writes to `heading` the way that the move goes on past an item that takes no focus: toward the end for
// the keys that move toward it and for Home, and toward the start for the others. A page is the scrollport less its
// scroll padding, and at least an item.
uint32_t keyTarget(const VirtualListState& list, PrAppKey key, uint32_t from, uint32_t count, int32_t* heading) {
    bool x = alongX(list);
    bool reversed = list.desc.reversed;
    PrAppKey forward = x ? PrAppKey_Right : PrAppKey_Down;
    PrAppKey backward = x ? PrAppKey_Left : PrAppKey_Up;
    PrAppKey next = reversed ? backward : forward;
    PrAppKey back = reversed ? forward : backward;
    uint32_t after = from + 1 < count ? from + 1 : from;
    uint32_t before = from > 0 ? from - 1 : from;
    double page = list.port.size - list.paddingStart - list.paddingEnd;
    double start = prLayoutVirtualListStart(list.sizes, from);
    *heading = key == next || key == PrAppKey_Home || key == PrAppKey_PageDown ? 1 : -1;
    if (key == next)
        return after;
    if (key == back)
        return before;
    if (key == PrAppKey_Home)
        return 0;
    if (key == PrAppKey_End)
        return count - 1;
    if (key == PrAppKey_PageDown) {
        uint32_t to = prLayoutVirtualListItemAt(list.sizes, start + page);
        return to > from ? to : after;
    }
    if (key == PrAppKey_PageUp) {
        uint32_t to = prLayoutVirtualListItemAt(list.sizes, start - page);
        return to < from ? to : before;
    }
    return kPrUiVirtualListNone;
}

// Claims the keys that move focus among the items, and moves it from the focused item by each that the round pressed:
// the list reveals the item that focus moves to, and focuses it as it creates it.
void moveFocus(PrUi* ui, VirtualListState& list, uint32_t count) {
    bool x = alongX(list);
    const PrAppKey keys[] = {
        PrAppKey(x ? PrAppKey_Left : PrAppKey_Up),
        PrAppKey(x ? PrAppKey_Right : PrAppKey_Down),
        PrAppKey_Home,
        PrAppKey_End,
        PrAppKey_PageUp,
        PrAppKey_PageDown,
    };
    for (PrAppKey key : keys) {
        if (!prUiKeyPressed(ui, list.desc.container, key, 0))
            continue;
        uint32_t from = list.focusing != kPrUiVirtualListNone ? list.focusing : list.focused;
        if (from == kPrUiVirtualListNone || from >= count)
            continue;
        int32_t heading = 0;
        uint32_t to = keyTarget(list, key, from, count, &heading);
        if (to != kPrUiVirtualListNone)
            focusItem(list, to, heading);
    }
}

// Returns the node that the round created for `item` in the window, or none.
PrLayoutNode createdNode(const VirtualListState& list, uint32_t item) {
    for (uint32_t i = 0; i < list.items.count; ++i) {
        if (list.items.data[i].item == item)
            return list.items.data[i].node;
    }
    return kPrLayoutNodeNone;
}

// Focuses the item that a move of focus reached, once the round created it, which its flags say takes focus, or else
// goes on past it to the next item that does, which it reveals, through the items that the round created, and in the
// rounds that create the others. A move that reaches the end of the list leaves focus where it was, and reveals it.
void settleFocus(PrUi* ui, VirtualListState& list) {
    uint32_t count = prLayoutVirtualListCount(list.sizes);
    while (list.focusing != kPrUiVirtualListNone) {
        PrLayoutNode node = createdNode(list, list.focusing);
        if (node == kPrLayoutNodeNone)
            return;
        if ((prUiFlags(ui, node) & PrUiFlag_Focusable) != 0 && !prUiIsDisabled(ui, node)) {
            prUiSetFocus(ui, node);
            list.focusing = kPrUiVirtualListNone;
            return;
        }
        int64_t next = int64_t(list.focusing) + list.heading;
        uint32_t to = list.heading != 0 && next >= 0 && next < int64_t(count) ? uint32_t(next) : list.focused;
        list.focusing = to != list.focused ? to : kPrUiVirtualListNone;
        list.revealing = to;
        reveal(list, to);
    }
}

// Gives the container the window that the round created and the list's offset, once the build has created the items and
// the list has measured them, and asks for another round while what the round created is not what the list would create
// now.
void place(void* context, PrUi* ui) {
    VirtualListState& list = *static_cast<VirtualListState*>(context);
    PrLayoutTree* tree = list.tree;
    PrLayoutNode container = list.desc.container;
    PrLayoutVirtualList* sizes = list.sizes;
    settleFocus(ui, list);
    // A reveal, and a scroll to the end, end with a round that learns no sizes.
    if (!list.unmeasured) {
        list.revealing = kPrUiVirtualListNone;
        list.endHeld = false;
    }
    double port = list.port.size;
    double total = list.port.before + prLayoutVirtualListLength(sizes) + list.port.after;
    uint32_t first = list.window.first < list.window.end ? list.window.first : 0;
    double top = prLayoutVirtualListStart(sizes, first);
    double start = 0;
    double end = total;
    if (list.desc.reversed) {
        start = port - total;
        end = port;
        top = -top;
    }
    auto vec = [&](double px) {
        PrDVec2 v = alongX(list) ? PrDVec2{px, 0} : PrDVec2{0, px};
        return prLayoutScrollVecFromPx(v);
    };
    PrLayoutVirtualScroll window{
        .axes = PrLayoutScrollFlags(alongX(list) ? PrLayoutScrollFlag_X : PrLayoutScrollFlag_Y),
        .start = vec(start),
        .end = vec(end),
        .base = vec(top),
    };
    prLayoutNodeSetVirtualScroll(tree, container, window);
    list.atEnd = showsEnd(list);
    list.placed = containerOffset(list, prLayoutVirtualListOffset(sizes));
    list.placedEnd = containerOffset(list, endOffset(list));
    PrLayoutScrollVec offset = prLayoutNodeScroll(tree, container);
    if (along(list, offset) != list.placed)
        prLayoutNodeSetScroll(tree, container, withAlong(list, offset, list.placed));
    PrLayoutVirtualListWindow now = prLayoutVirtualListWindow(sizes, double(list.desc.overscan));
    // The list chooses its window again in the next round, which builds what holds it again.
    if (list.unmeasured || now.first != list.window.first || now.end != list.window.end) {
        prUiRequestMotion(ui, container);
        prUiRequestRound(ui, PrUiRoundTiming_ThisFrame);
    }
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// A list's state, which the context keeps on its container.
struct PrUiVirtualList : VirtualListState {};

PrUiVirtualList* prUiVirtualList(PrUi* ui, const PrUiVirtualListDesc* desc) {
    PR_ASSERT(desc->axis == PrUiAxisFlag_X || desc->axis == PrUiAxisFlag_Y);
    PrUiVirtualList& list = *static_cast<PrUiVirtualList*>(prUiStateWithDestroy(ui, desc->container,
        &kUiVirtualListOwner, 0, sizeof(PrUiVirtualList), destroyList));
    PrLayoutTree* tree = prUiTree(ui);
    if (list.sizes == nullptr) {
        list.tree = tree;
        list.holderStyle = makeHolderStyle(tree);
        list.focused = list.held = list.heldLast = list.revealing = list.focusing = kPrUiVirtualListNone;
        list.atEnd = true;
    }
    list.desc = *desc;
    // The state moves between rounds, so the estimate that reads its size is given again in each.
    PrLayoutVirtualListSizeFn estimate = desc->estimate;
    void* context = desc->context;
    if (estimate == nullptr) {
        estimate = [](void* state, uint32_t) { return static_cast<PrUiVirtualList*>(state)->desc.size; };
        context = &list;
    }
    if (list.sizes == nullptr)
        list.sizes = prLayoutVirtualListCreate(estimate, context);
    else
        prLayoutVirtualListSetEstimate(list.sizes, estimate, context);

    // The sizes of the items of the last round's window, as its layout gave them, so that the window is chosen from
    // them, and the room around them.
    for (uint32_t i = 0; i < list.items.count; ++i) {
        const VirtualItem& created = list.items.data[i];
        PrRect box = prLayoutRectToPx(prLayoutNodeBounds(tree, created.node, PrLayoutCoordinates_Layout));
        float size = alongX(list) ? box.right - box.left : box.bottom - box.top;
        if (created.item < prLayoutVirtualListCount(list.sizes))
            prLayoutVirtualListSetSize(list.sizes, created.item, size);
    }
    measurePort(ui, list);
    list.items.clear();
    prLayoutVirtualListSetPort(list.sizes, list.port);

    // The move that a scroller gave the container since the list last placed it, as the user's wheel, keys and
    // scrollbars do, from what the list showed, which holds as the sizes above it change. A move to the end of the
    // range that the list gave the container goes to the list's end, which holds as the list learns the sizes there. A
    // user's scroll ends a reveal.
    int64_t offset = along(list, prLayoutNodeScroll(tree, desc->container));
    if (offset != list.placed) {
        double moved = prLayoutScrollVecToPx(PrLayoutScrollVec{offset - list.placed, 0}).x;
        double remaining = prLayoutScrollVecToPx(PrLayoutScrollVec{list.placedEnd - offset, 0}).x;
        list.placed = offset;
        list.revealing = kPrUiVirtualListNone;
        list.endHeld = (desc->reversed ? -remaining : remaining) <= kEndReach;
        double from = prLayoutVirtualListOffset(list.sizes);
        prLayoutVirtualListScrollTo(list.sizes, list.endHeld ? endOffset(list) : from + (desc->reversed ? -moved : moved));
        list.atEnd = showsEnd(list);
    }
    // A list that showed its end keeps to it, as the items that it gains in the round are counted, unless it reveals an
    // item.
    list.following = desc->followsEnd && list.atEnd && list.revealing == kPrUiVirtualListNone;
    return &list;
}

PrLayoutVirtualList* prUiVirtualListSizes(PrUiVirtualList* list) {
    return list->sizes;
}

void prUiVirtualListSplice(PrUiVirtualList* list, uint32_t at, uint32_t removed, uint32_t added) {
    prLayoutVirtualListSplice(list->sizes, at, removed, added);
    list->focused = spliced(list->focused, at, removed, added);
    list->held = spliced(list->held, at, removed, added);
    list->revealing = spliced(list->revealing, at, removed, added);
    list->focusing = spliced(list->focusing, at, removed, added);
}

void prUiVirtualListReset(PrUiVirtualList* list, uint32_t count) {
    prLayoutVirtualListReset(list->sizes, count);
    if (list->focused != kPrUiVirtualListNone && list->focused >= count)
        list->focused = kPrUiVirtualListNone;
    if (list->held != kPrUiVirtualListNone && list->held >= count)
        list->held = kPrUiVirtualListNone;
    if (list->revealing != kPrUiVirtualListNone && list->revealing >= count)
        list->revealing = kPrUiVirtualListNone;
    if (list->focusing != kPrUiVirtualListNone && list->focusing >= count)
        list->focusing = kPrUiVirtualListNone;
}

PrUiVirtualListWindow prUiVirtualListWindow(PrUi* ui, PrUiVirtualList* list, uint32_t count) {
    // The items that the list gains at its end take the indices that a reveal or a move of focus may already name.
    uint32_t had = prLayoutVirtualListCount(list->sizes);
    if (count > had)
        prLayoutVirtualListSplice(list->sizes, had, 0, count - had);
    else if (count < had)
        prUiVirtualListSplice(list, count, had - count, 0);
    if (list->following || list->endHeld)
        prLayoutVirtualListScrollTo(list->sizes, endOffset(*list));
    if (list->desc.keys)
        moveFocus(ui, *list, count);
    // A reveal holds while the sizes around its item are learned, so that the window is chosen around it.
    if (list->revealing != kPrUiVirtualListNone)
        reveal(*list, list->revealing);
    list->window = prLayoutVirtualListWindow(list->sizes, double(list->desc.overscan));
    list->heldLast = list->held;
    list->held = kPrUiVirtualListNone;
    uint32_t focused = list->focused;
    if (focused != kPrUiVirtualListNone && (focused < list->window.first || focused >= list->window.end))
        list->held = focused;
    list->unmeasured = false;
    holdWindow(ui, *list);
    prUiDefer(ui, place, list);
    return PrUiVirtualListWindow{.first = list->window.first, .end = list->window.end, .held = list->held};
}

PrLayoutNode prUiVirtualListItem(PrUiBuilder* builder, PrUiVirtualList* list, uint32_t item, PrUiKey key) {
    PR_ASSERT(key != 0);
    PrUi* ui = prUiBuilderUi(builder);
    const PrUiVirtualListDesc& desc = list->desc;
    bool held = item == list->held;
    PrLayoutNode parent = desc.parent != kPrLayoutNodeNone ? desc.parent : desc.container;
    if (held)
        parent = prUiElement(ui, parent, kHolderKey, list->holderStyle, 0);
    PrLayoutNode node = prUiBuilderMovable(builder, parent, prHashMixKeys(uint64_t(desc.container), key));
    if (prUiIsFocusWithin(ui, node))
        list->focused = item;
    else if (list->focused == item)
        list->focused = kPrUiVirtualListNone;
    if (held)
        return node;
    // An item that the last round held took no room, so it has no measure until a layout gives it its room.
    list->items.push(VirtualItem{.item = item, .node = node});
    PrVec2 extent{};
    if (item == list->heldLast || !prUiExtent(ui, node, desc.axis, &extent))
        list->unmeasured = true;
    return node;
}

void prUiVirtualListReveal(PrUi* ui, PrUiVirtualList* list, uint32_t item) {
    reveal(*list, item);
    list->revealing = item;
    list->following = false;
    prUiRequestRound(ui, PrUiRoundTiming_ThisFrame);
}

void prUiVirtualListFocus(PrUi* ui, PrUiVirtualList* list, uint32_t item) {
    focusItem(*list, item, 0);
    prUiRequestRound(ui, PrUiRoundTiming_ThisFrame);
}

void prUiVirtualListScrollToEnd(PrUi* ui, PrUiVirtualList* list) {
    list->revealing = kPrUiVirtualListNone;
    list->following = true;
    list->atEnd = true;
    prLayoutVirtualListScrollTo(list->sizes, endOffset(*list));
    prUiRequestRound(ui, PrUiRoundTiming_ThisFrame);
}

bool prUiVirtualListAtEnd(const PrUiVirtualList* list) {
    return list->atEnd;
}
