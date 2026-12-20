// Scrollbars: their activity, and hit testing them.

#include "pr/layout_scrollbars.h"

#include "pr/alloc.h"
#include "pr/layout_scene.h"
#include "pr/raw_array.h"

#include "layout/src/layout_box.h"
#include "layout/src/layout_cache.h"
#include "layout/src/layout_scrollbar.h"
#include "layout/src/layout_tree.h"

namespace pr_impl {

namespace {

// A scroll container that a noted frame played: its node, the offset that it played at, and when it was last active, or
// the absent time if it has not been.
struct ScrollbarEntry {
    PrLayoutNode node;
    PrLayoutScrollVec offset;
    PrClockTime active;
    bool seen;
};

// The activity of a tree's scroll containers (PrLayoutScrollbarActivity).
struct LayoutScrollbarActivity {
    bool whileActive;
    RawArray<ScrollbarEntry> entries;

    // The scrollbars that the pointer is over, and those of their thumbs that it is over or holds.
    PrLayoutNode pointer;
    PrLayoutScrollFlags hovered;
    PrLayoutScrollFlags thumbHovered;
    PrLayoutScrollFlags pressed;
};

ScrollbarEntry* entryOf(LayoutScrollbarActivity* a, PrLayoutNode node) {
    for (uint32_t i = 0; i < a->entries.count; ++i) {
        if (a->entries.data[i].node == node)
            return &a->entries.data[i];
    }
    return nullptr;
}

const ScrollbarEntry* entryOf(const LayoutScrollbarActivity* a, PrLayoutNode node) {
    return entryOf(const_cast<LayoutScrollbarActivity*>(a), node);
}

// Returns true if the pointer is over the scrollbars of `node` or holds one of their thumbs.
bool held(const LayoutScrollbarActivity* a, PrLayoutNode node) {
    return a->pointer == node && (a->hovered | a->pressed) != 0;
}

// Returns the opacity of the scrollbars of a container last active at `active`, at `time`, when they show only while
// active.
float opacityAt(PrClockTime active, PrClockTime time) {
    if (prClockTimeIsNone(active))
        return 0;
    double since = time - active;
    if (since <= kPrLayoutScrollbarLinger)
        return 1;
    if (since >= kPrLayoutScrollbarLinger + kPrLayoutScrollbarFade)
        return 0;
    return float(1 - (since - kPrLayoutScrollbarLinger) / kPrLayoutScrollbarFade);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

struct PrLayoutScrollbarActivity : LayoutScrollbarActivity {};

PrLayoutScrollbarActivity* prLayoutScrollbarActivityCreate(void) {
    PrLayoutScrollbarActivity* a = allocZeroed<PrLayoutScrollbarActivity>();
    a->pointer = kPrLayoutNodeNone;
    return a;
}

void prLayoutScrollbarActivityDestroy(PrLayoutScrollbarActivity* activity) {
    activity->entries.reset();
    prMemoryFree(activity);
}

void prLayoutScrollbarActivitySetWhileActive(PrLayoutScrollbarActivity* activity, bool whileActive) {
    activity->whileActive = whileActive;
}

void prLayoutScrollbarActivityNoteScrolls(PrLayoutScrollbarActivity* activity, const PrLayoutSceneScroll* PR_NULLABLE scrolls,
        uint32_t count, PrClockTime time) {
    for (uint32_t i = 0; i < activity->entries.count; ++i)
        activity->entries.data[i].seen = false;
    for (uint32_t i = 0; i < count; ++i) {
        const PrLayoutSceneScroll& s = scrolls[i];
        ScrollbarEntry* e = entryOf(activity, s.node);
        if (e == nullptr) {
            activity->entries.push(ScrollbarEntry{s.node, s.offset, prClockTimeNone(), true});
            continue;
        }
        if (e->offset != s.offset)
            e->active = time;
        e->offset = s.offset;
        e->seen = true;
    }
    // A container that the frame does not play is gone, or no longer scrolls.
    uint32_t kept = 0;
    for (uint32_t i = 0; i < activity->entries.count; ++i) {
        if (activity->entries.data[i].seen)
            activity->entries.data[kept++] = activity->entries.data[i];
    }
    activity->entries.count = kept;
}

bool prLayoutScrollbarActivityNotePointer(PrLayoutScrollbarActivity* activity, PrLayoutNode node,
        PrLayoutScrollFlags hovered, PrLayoutScrollFlags thumbHovered, PrLayoutScrollFlags pressed, PrClockTime time) {
    bool changed = node != activity->pointer || hovered != activity->hovered ||
        thumbHovered != activity->thumbHovered || pressed != activity->pressed;
    // Scrollbars that the pointer leaves linger as after a scroll, and so do those that it is over.
    if (held(activity, activity->pointer)) {
        if (ScrollbarEntry* e = entryOf(activity, activity->pointer))
            e->active = time;
    }
    activity->pointer = node;
    activity->hovered = hovered;
    activity->thumbHovered = thumbHovered;
    activity->pressed = pressed;
    if (held(activity, node)) {
        if (ScrollbarEntry* e = entryOf(activity, node))
            e->active = time;
    }
    return changed;
}

bool prLayoutScrollbarActivityShows(const PrLayoutScrollbarActivity* activity, PrLayoutNode node, PrClockTime time) {
    if (!activity->whileActive || held(activity, node))
        return true;
    const ScrollbarEntry* e = entryOf(activity, node);
    return e != nullptr && opacityAt(e->active, time) > 0;
}

uint32_t prLayoutScrollbarActivityStates(const PrLayoutScrollbarActivity* activity, PrClockTime time,
        PrLayoutScrollbarState* PR_NULLABLE out, uint32_t capacity, float* rest, PrClockTime* next) {
    *rest = activity->whileActive ? 0 : 1;
    *next = prClockTimeNone();
    uint32_t count = 0;
    auto add = [&](const PrLayoutScrollbarState& state) {
        if (count < capacity && out != nullptr)
            out[count] = state;
        ++count;
    };
    for (uint32_t i = 0; i < activity->entries.count; ++i) {
        const ScrollbarEntry& e = activity->entries.data[i];
        PrLayoutScrollbarState state{.node = e.node, .opacity = 1};
        if (activity->pointer == e.node) {
            state.hovered = activity->hovered;
            state.thumbHovered = activity->thumbHovered;
            state.pressed = activity->pressed;
        }
        if (activity->whileActive && !held(activity, e.node)) {
            state.opacity = opacityAt(e.active, time);
            // The state changes when the linger ends and on every frame of the fade.
            if (!prClockTimeIsNone(e.active)) {
                double since = time - e.active;
                if (since < kPrLayoutScrollbarLinger)
                    *next = prClockTimeEarliest(*next, e.active + kPrLayoutScrollbarLinger);
                else if (since < kPrLayoutScrollbarLinger + kPrLayoutScrollbarFade)
                    *next = prClockTimeEarliest(*next, time);
            }
        }
        if (state.opacity != *rest || (state.hovered | state.thumbHovered | state.pressed) != 0)
            add(state);
    }
    return count;
}

bool prLayoutNodeScrollbarHit(PrLayoutTree* tree, PrLayoutNode node, PrLayoutVec point, PrLayoutScrollbarHit* out) {
    LayoutTree* t = tree;
    uint32_t index = layoutNodeIndex(t, node);
    // The scrolling area of a box that is no scroll container reads each of its children.
    if (index != kPrLayoutNodeNone && !layoutNodeIsScrollContainer(t, index))
        return false;
    PrLayoutScrollInfo info{};
    if (!prLayoutNodeScrollInfo(tree, node, &info) || !info.scrollContainer || info.scrollbars == 0)
        return false;
    LayoutNodeIndex owner = index == kPrLayoutNodeNone ? t->root : index;
    if (owner == kPrLayoutNodeNone)
        return false;
    const LayoutFragment* fragment = index == kPrLayoutNodeNone ? t->fragment : layoutCachePlaced(t->cache, index);
    if (fragment == nullptr || fragment->kind != LayoutFragmentKind_Box)
        return false;
    const PrLayoutBoxStyle& box = layoutBoxStyle(t->styles, layoutTreeNode(t, owner).style);
    PrLayoutRect inner = layoutRectAt(kLayoutVecZero, info.extent);
    if (index != kPrLayoutNodeNone) {
        PrLayoutRect bounds = prLayoutNodeBounds(tree, node, PrLayoutCoordinates_Viewport);
        inner = PrLayoutRect{
            bounds.left + box.border[PrRectSide_Left], bounds.top + box.border[PrRectSide_Top],
            bounds.right - box.border[PrRectSide_Right], bounds.bottom - box.border[PrRectSide_Bottom],
        };
    }
    LayoutMode mode = layoutOwnMode(t, owner);
    LayoutScrollbarShape shape{
        .inner = prLayoutRectToPx(inner),
        .room = prLayoutUnitToPx(layoutScrollbarRoom(t, box)),
        .gutters = fragment->box.gutters,
        .shown = info.scrollbars,
        .left = layoutIsHorizontal(mode) && mode.direction == PrTextDirection_Rtl,
        .wide = info.scrollbars,
        .port = prLayoutVecToPx(info.portExtent),
        .range = prLayoutScrollRangeToPx(info.range),
        .offset = prLayoutScrollVecToPxFloat(info.offset),
    };
    LayoutScrollbarParts parts = layoutScrollbarParts(shape);
    PrVec2 at = prLayoutVecToPx(point);
    auto inside = [&](const PrRect& r) { return at.x >= r.left && at.x < r.right && at.y >= r.top && at.y < r.bottom; };
    if (parts.cornered && inside(parts.corner)) {
        *out = PrLayoutScrollbarHit{.part = PrLayoutScrollbarPart_Corner};
        return true;
    }
    for (uint32_t axis = 0; axis < 2; ++axis) {
        if (!parts.tracks[axis] || !inside(parts.track[axis]))
            continue;
        PrLayoutScrollbarHit hit{.axis = PrLayoutScrollFlags(axis == 0 ? PrLayoutScrollFlag_X : PrLayoutScrollFlag_Y)};
        if (parts.thumbs[axis]) {
            const PrRect& thumb = parts.thumb[axis];
            float along = axis == 0 ? at.x : at.y;
            float from = axis == 0 ? thumb.left : thumb.top;
            float to = axis == 0 ? thumb.right : thumb.bottom;
            hit.part = PrLayoutScrollbarPart_Thumb;
            if (along < from)
                hit.part = PrLayoutScrollbarPart_TrackBefore;
            else if (along >= to)
                hit.part = PrLayoutScrollbarPart_TrackAfter;
            hit.thumbCenter = (from + to) / 2;
            float span = axis == 0 ? shape.range.right - shape.range.left : shape.range.bottom - shape.range.top;
            hit.perPx = parts.travel[axis] > 0 ? span / parts.travel[axis] : 0;
        }
        *out = hit;
        return true;
    }
    return false;
}
