// Scrollers (pr/layout_scroller.h).

#include "pr/layout_scroller.h"

#include "pr/alloc.h"
#include "pr/float.h"
#include "pr/layout_animation.h"
#include "pr/raw_array.h"

namespace pr_impl {

namespace {

// The edges of a container's range that a smooth scroll is headed to.
enum {
    ScrollEdge_Left = 1u << 0,
    ScrollEdge_Top = 1u << 1,
    ScrollEdge_Right = 1u << 2,
    ScrollEdge_Bottom = 1u << 3,
};
typedef uint8_t ScrollEdges;

// A smooth scroll of a container: to where, when it started and how long it takes, the offset that it last gave the
// container, and how much of the way it had eased then. It goes on from where the container is, so that what else moved
// the container, as scroll anchoring does, moves its target with it.
struct SmoothScroll {
    PrLayoutScrollLink link;
    PrLayoutScrollVec to;
    PrClockTime start;
    double duration;
    PrLayoutScrollVec placed;
    double eased;
    ScrollEdges edges;          // the edges that it keeps to as the range changes
};

// A scroller (PrLayoutScroller): its host, its smooth scrolls, and the wheel sequence with the link that it latched.
struct LayoutScroller {
    PrLayoutScrollerHost host;
    RawArray<SmoothScroll> scrolls;
    PrLayoutWheelSequence wheels;
    bool latched;
    PrLayoutScrollLink latch;

    // The thumb that a press holds, if `holding`: its container, its axis, the scroll px per px of its track, the
    // container's offset and the pointer's point along the axis as the drag began.
    bool holding;
    PrLayoutScrollLink held;
    PrLayoutScrollFlags heldAxis;
    float perPx;
    PrLayoutScrollVec heldFrom;
    float heldAlong;
};

bool sameLink(PrLayoutScrollLink a, PrLayoutScrollLink b) {
    return a.owner == b.owner && a.node == b.node;
}

SmoothScroll* PR_NULLABLE scrollOf(LayoutScroller* s, PrLayoutScrollLink link) {
    for (uint32_t i = 0; i < s->scrolls.count; ++i) {
        if (sameLink(s->scrolls.data[i].link, link))
            return &s->scrolls.data[i];
    }
    return nullptr;
}

// Returns the offset `progress` of the way from `from` to `to`, rounded to the layout unit.
PrLayoutScrollVec between(PrLayoutScrollVec from, PrLayoutScrollVec to, double progress) {
    return PrLayoutScrollVec{
        from.x + int64_t(prF64Round(double(to.x - from.x) * progress)),
        from.y + int64_t(prF64Round(double(to.y - from.y) * progress)),
    };
}

// Returns where the container `link`, whose offset is `offset`, is heading: the target of its smooth scroll, or its
// offset.
PrLayoutScrollVec headingOf(LayoutScroller* s, PrLayoutScrollLink link, PrLayoutScrollVec offset) {
    if (s->host.heading != nullptr) {
        PrLayoutScrollVec heading = offset;
        s->host.heading(s->host.context, link, &heading);
        return heading;
    }
    const SmoothScroll* running = scrollOf(s, link);
    return running != nullptr ? running->to : offset;
}

// Returns the edges of `range` that a scroll from `from` to `to` heads to, along the axes that it moves along.
ScrollEdges edgesOf(PrLayoutScrollVec from, PrLayoutScrollVec to, PrLayoutScrollRange range) {
    ScrollEdges edges = 0;
    if (to.x != from.x && to.x == range.left)
        edges |= ScrollEdge_Left;
    if (to.x != from.x && to.x == range.right)
        edges |= ScrollEdge_Right;
    if (to.y != from.y && to.y == range.top)
        edges |= ScrollEdge_Top;
    if (to.y != from.y && to.y == range.bottom)
        edges |= ScrollEdge_Bottom;
    return edges;
}

// Starts a smooth scroll of `link` from `from`, its offset now, to `to`, within `range`, in place of one that runs, or
// has the host start it.
void startSmooth(LayoutScroller* s, PrLayoutScrollLink link, PrLayoutScrollVec from, PrLayoutScrollVec to,
        PrLayoutScrollRange range, PrClockTime time) {
    if (s->host.glide != nullptr) {
        s->host.glide(s->host.context, link, to);
        return;
    }
    SmoothScroll scroll{
        .link = link,
        .to = to,
        .start = time,
        .duration = prLayoutSmoothScrollTime(from, to),
        .placed = from,
        .eased = 0,
        .edges = edgesOf(from, to, range),
    };
    if (SmoothScroll* running = scrollOf(s, link))
        *running = scroll;
    else
        s->scrolls.push(scroll);
}

void cancelSmooth(LayoutScroller* s, PrLayoutScrollLink link) {
    for (uint32_t i = 0; i < s->scrolls.count; ++i) {
        if (sameLink(s->scrolls.data[i].link, link)) {
            s->scrolls.data[i] = s->scrolls.last();
            s->scrolls.pop();
            return;
        }
    }
}

// Scrolls along the chain, as prLayoutScrollerScrollBy describes.
PrLayoutScrolled scrollAlong(LayoutScroller* s, const PrLayoutScrollLink* chain, uint32_t count, PrLayoutVec delta,
        PrLayoutScrollerFlags flags, PrClockTime time) {
    bool chains = (flags & PrLayoutScrollerFlag_Chains) != 0;
    bool smooth = (flags & PrLayoutScrollerFlag_Smooth) != 0;
    PrLayoutScrolled out{.rest = delta};
    for (uint32_t i = 0; i < count && out.rest != PrLayoutVec{}; ++i) {
        PrLayoutScrollLink link = chain[i];
        PrLayoutScrollLinkInfo info{};
        if (!s->host.describe(s->host.context, link, &info))
            continue;
        PrLayoutVec offered{
            (info.userAxes & PrLayoutScrollFlag_X) != 0 ? out.rest.x : PrLayoutUnit{},
            (info.userAxes & PrLayoutScrollFlag_Y) != 0 ? out.rest.y : PrLayoutUnit{},
        };
        PrLayoutVec taken{};
        if (info.kind == PrLayoutScrollLinkKind_Taker) {
            if (offered != PrLayoutVec{} && s->host.take != nullptr)
                taken = s->host.take(s->host.context, link, offered);
        } else {
            // A smooth scroll goes on from the target of the one that runs, so that scrolls in quick succession add up.
            PrLayoutScrollVec from = smooth ? headingOf(s, link, info.offset) : info.offset;
            PrLayoutScrollVec to = prLayoutScrollClamp(from + prLayoutScrollVecFromVec(offered), info.range);
            if ((info.userAxes & PrLayoutScrollFlag_X) == 0)
                to.x = from.x;
            if ((info.userAxes & PrLayoutScrollFlag_Y) == 0)
                to.y = from.y;
            if (to != from) {
                if (smooth) {
                    startSmooth(s, link, info.offset, to, info.range, time);
                } else {
                    cancelSmooth(s, link);
                    s->host.move(s->host.context, link, to);
                }
                // What it took is at most what it was offered, which is a vector of units.
                taken = prLayoutScrollVecToVec(to - from);
            }
        }
        if (taken != PrLayoutVec{}) {
            if (s->host.took != nullptr)
                s->host.took(s->host.context, link);
            if (!out.moved) {
                out.moved = true;
                out.mover = link;
            }
        }
        out.rest -= taken;
        if (!chains)
            break;
        if ((info.chainAxes & PrLayoutScrollFlag_X) == 0)
            out.rest.x = PrLayoutUnit{};
        if ((info.chainAxes & PrLayoutScrollFlag_Y) == 0)
            out.rest.y = PrLayoutUnit{};
    }
    return out;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

struct PrLayoutScroller : LayoutScroller {};

double prLayoutSmoothScrollTime(PrLayoutScrollVec from, PrLayoutScrollVec to) {
    PrDVec2 distance = prLayoutScrollVecToPx(to - from);
    double dx = prF64Abs(distance.x);
    double dy = prF64Abs(distance.y);
    double time = prF64Sqrt(dx > dy ? dx : dy) * 1000 / 60;
    return time < kPrLayoutSmoothScrollMaxTime ? time : kPrLayoutSmoothScrollMaxTime;
}

PrLayoutScroller* prLayoutScrollerCreate(const PrLayoutScrollerHost* host) {
    PrLayoutScroller* scroller = allocZeroed<PrLayoutScroller>();
    scroller->host = *host;
    return scroller;
}

void prLayoutScrollerDestroy(PrLayoutScroller* PR_NULLABLE scroller) {
    if (scroller == nullptr)
        return;
    scroller->scrolls.reset();
    prMemoryFree(scroller);
}

PrLayoutScrolled prLayoutScrollerScrollBy(PrLayoutScroller* scroller, const PrLayoutScrollLink* chain, uint32_t count,
        PrLayoutVec delta, PrLayoutScrollerFlags flags, PrClockTime time) {
    return scrollAlong(scroller, chain, count, delta, flags, time);
}

PrLayoutScrolled prLayoutScrollerWheel(PrLayoutScroller* scroller, const PrLayoutScrollLink* chain, uint32_t count,
        PrLayoutVec point, PrLayoutVec delta, PrLayoutWheelPhase phase, PrLayoutScrollerFlags flags, PrClockTime time) {
    LayoutScroller* s = scroller;
    // A wheel that continues the sequence goes to the link that the sequence latched, and no further: a gesture that
    // brings a container to its end stops there, and the next gesture chains past it.
    PrLayoutScrollLinkInfo info{};
    bool continues = prLayoutWheelSequenceNext(&s->wheels, point, time, phase);
    if (!continues || (s->latched && !s->host.describe(s->host.context, s->latch, &info)))
        s->latched = false;
    PrLayoutScrolled out{};
    if (s->latched) {
        out = scrollAlong(s, &s->latch, 1, delta, PrLayoutScrollerFlags(flags & ~PrLayoutScrollerFlag_Chains), time);
    } else {
        out = scrollAlong(s, chain, count, delta, flags | PrLayoutScrollerFlag_Chains, time);
        if (out.moved) {
            s->latched = true;
            s->latch = out.mover;
        }
    }
    if (out.moved)
        prLayoutWheelSequenceMoved(&s->wheels);
    return out;
}

bool prLayoutScrollerKey(PrLayoutScroller* scroller, const PrLayoutScrollLink* chain, uint32_t count,
        PrLayoutScrollKey key, PrVec2 direction, PrLayoutUnit line, PrLayoutScrollerFlags flags, PrClockTime time) {
    LayoutScroller* s = scroller;
    bool x = direction.x != 0;
    bool back = direction.x + direction.y < 0;
    PrLayoutScrollFlags axis = x ? PrLayoutScrollFlag_X : PrLayoutScrollFlag_Y;
    for (uint32_t i = 0; i < count; ++i) {
        PrLayoutScrollLinkInfo info{};
        if (!s->host.describe(s->host.context, chain[i], &info) || info.kind != PrLayoutScrollLinkKind_Container)
            continue;
        // The room is measured from where a smooth scroll that runs is heading, which the key's scroll goes on from.
        PrLayoutScrollVec heading = headingOf(s, chain[i], info.offset);
        int64_t at = x ? heading.x : heading.y;
        int64_t room = 0;
        if ((info.userAxes & axis) != 0) {
            int64_t least = x ? info.range.left : info.range.top;
            int64_t greatest = x ? info.range.right : info.range.bottom;
            room = back ? at - least : greatest - at;
        }
        if (room <= 0) {
            if ((info.chainAxes & axis) == 0)
                return false;
            continue;
        }
        int64_t extent = (x ? info.port.x : info.port.y).raw;
        int64_t distance = line.raw;
        if (key == PrLayoutScrollKey_Page && extent > 2 * distance)
            distance = extent - line.raw;
        if (key == PrLayoutScrollKey_End || distance > room)
            distance = room;
        PrLayoutScrollVec to = heading;
        if (x)
            to.x = back ? at - distance : at + distance;
        else
            to.y = back ? at - distance : at + distance;
        prLayoutScrollerScrollTo(scroller, chain[i], to, (flags & PrLayoutScrollerFlag_Smooth) != 0, time);
        return true;
    }
    return false;
}

void prLayoutScrollerScrollTo(PrLayoutScroller* scroller, PrLayoutScrollLink link, PrLayoutScrollVec offset,
        bool smooth, PrClockTime time) {
    LayoutScroller* s = scroller;
    PrLayoutScrollLinkInfo info{};
    if (!s->host.describe(s->host.context, link, &info) || info.kind != PrLayoutScrollLinkKind_Container)
        return;
    PrLayoutScrollVec to = prLayoutScrollClamp(offset, info.range);
    if (smooth) {
        if (to != info.offset || scrollOf(s, link) != nullptr || s->host.glide != nullptr)
            startSmooth(s, link, info.offset, to, info.range, time);
        return;
    }
    cancelSmooth(s, link);
    if (to != info.offset)
        s->host.move(s->host.context, link, to);
}

bool prLayoutScrollerTarget(const PrLayoutScroller* scroller, PrLayoutScrollLink link, PrLayoutScrollVec* out) {
    LayoutScroller* s = const_cast<PrLayoutScroller*>(scroller);
    if (const SmoothScroll* running = scrollOf(s, link)) {
        *out = running->to;
        return true;
    }
    PrLayoutScrollLinkInfo info{};
    if (!s->host.describe(s->host.context, link, &info))
        return false;
    *out = headingOf(s, link, info.offset);
    return true;
}

void prLayoutScrollerCancel(PrLayoutScroller* scroller, PrLayoutScrollLink link) {
    cancelSmooth(scroller, link);
}

bool prLayoutScrollerStep(PrLayoutScroller* scroller, PrClockTime time, PrLayoutScrollArrivedFn PR_NULLABLE arrived,
        void* PR_NULLABLE context) {
    LayoutScroller* s = scroller;
    // CSS's `ease` (css-easing-2/#cubic-bezier-easing-functions).
    PrLayoutEasing ease{.x1 = 0.25, .y1 = 0.1, .x2 = 0.25, .y2 = 1, .kind = PrLayoutEasingKind_CubicBezier};
    // The scroller takes the step before it moves the containers, so that the host's moves and the arrivals may start
    // or stop a smooth scroll.
    struct Stepped {
        PrLayoutScrollLink link;
        PrLayoutScrollVec offset;
        PrLayoutScrollVec rest;     // what the scroll had yet to move before the step
        bool arrived;
    };
    RawArray<Stepped> stepped;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < s->scrolls.count; ++i) {
        SmoothScroll scroll = s->scrolls.data[i];
        // What the scroll had yet to move from where it last placed the container.
        PrLayoutScrollVec rest = scroll.to - scroll.placed;
        PrLayoutScrollLinkInfo info{};
        bool there = s->host.describe(s->host.context, scroll.link, &info);
        if (!there || info.kind != PrLayoutScrollLinkKind_Container) {
            stepped.push(Stepped{scroll.link, scroll.placed, rest, true});
            continue;
        }
        if (prClockTimeIsNone(scroll.start))
            scroll.start = time;
        // What moved the container since the last step moves the target as far, and the edges that the scroll heads to
        // stay its target as the range changes.
        scroll.to = scroll.to + (info.offset - scroll.placed);
        if ((scroll.edges & ScrollEdge_Left) != 0)
            scroll.to.x = info.range.left;
        if ((scroll.edges & ScrollEdge_Right) != 0)
            scroll.to.x = info.range.right;
        if ((scroll.edges & ScrollEdge_Top) != 0)
            scroll.to.y = info.range.top;
        if ((scroll.edges & ScrollEdge_Bottom) != 0)
            scroll.to.y = info.range.bottom;
        // The step covers the share of what remains that the easing gives the time since the last.
        double input = scroll.duration > 0 ? (time - scroll.start) / scroll.duration : 1;
        bool done = input >= 1;
        double eased = done ? 1 : prLayoutEase(&ease, input, false);
        double share = scroll.eased < 1 ? (eased - scroll.eased) / (1 - scroll.eased) : 1;
        PrLayoutScrollVec offset = prLayoutScrollClamp(between(info.offset, scroll.to, share), info.range);
        scroll.placed = offset;
        scroll.eased = eased;
        if (!done)
            s->scrolls.data[kept++] = scroll;
        stepped.push(Stepped{scroll.link, offset, rest, done});
    }
    s->scrolls.count = kept;
    for (const Stepped& step : stepped) {
        PrLayoutScrollLinkInfo info{};
        bool there = s->host.describe(s->host.context, step.link, &info);
        // A container that is gone stops its scroll, and one that has since become a taker takes the rest of it. Either
        // arrives where it stops.
        if (!there || info.kind != PrLayoutScrollLinkKind_Container) {
            cancelSmooth(s, step.link);
            if (there && s->host.take != nullptr && step.rest != PrLayoutScrollVec{})
                s->host.take(s->host.context, step.link, prLayoutScrollVecToVec(step.rest));
            if (arrived != nullptr)
                arrived(context, step.link);
            continue;
        }
        if (info.offset != step.offset)
            s->host.move(s->host.context, step.link, step.offset);
        if (step.arrived && arrived != nullptr)
            arrived(context, step.link);
    }
    stepped.reset();
    return s->scrolls.count != 0;
}

bool prLayoutScrollerPressScrollbar(PrLayoutScroller* scroller, PrLayoutScrollLink link, const PrLayoutScrollbarHit* hit,
        PrVec2 point, PrClockTime time) {
    LayoutScroller* s = scroller;
    s->holding = false;
    PrLayoutScrollLinkInfo info{};
    if (hit->part == PrLayoutScrollbarPart_Corner || hit->perPx == 0 || !s->host.describe(s->host.context, link, &info))
        return false;
    bool x = hit->axis == PrLayoutScrollFlag_X;
    float along = x ? point.x : point.y;
    // A press on the track moves the thumb's center to the point, and the drag goes on from there.
    if (hit->part != PrLayoutScrollbarPart_Thumb) {
        PrDVec2 at = prLayoutScrollVecToPx(info.offset);
        double moved = double(along - hit->thumbCenter) * double(hit->perPx);
        PrDVec2 to = x ? PrDVec2{at.x + moved, at.y} : PrDVec2{at.x, at.y + moved};
        prLayoutScrollerScrollTo(scroller, link, prLayoutScrollVecFromPx(to), false, time);
        s->host.describe(s->host.context, link, &info);
    }
    s->holding = true;
    s->held = link;
    s->heldAxis = hit->axis;
    s->perPx = hit->perPx;
    s->heldFrom = info.offset;
    s->heldAlong = along;
    return true;
}

void prLayoutScrollerDragScrollbar(PrLayoutScroller* scroller, PrVec2 point, PrClockTime time) {
    LayoutScroller* s = scroller;
    if (!s->holding)
        return;
    bool x = s->heldAxis == PrLayoutScrollFlag_X;
    PrDVec2 from = prLayoutScrollVecToPx(s->heldFrom);
    double moved = double((x ? point.x : point.y) - s->heldAlong) * double(s->perPx);
    PrDVec2 to = x ? PrDVec2{from.x + moved, from.y} : PrDVec2{from.x, from.y + moved};
    prLayoutScrollerScrollTo(scroller, s->held, prLayoutScrollVecFromPx(to), false, time);
}

void prLayoutScrollerReleaseScrollbar(PrLayoutScroller* scroller) {
    scroller->holding = false;
}

bool prLayoutScrollerHeldScrollbar(const PrLayoutScroller* scroller, PrLayoutScrollLink* PR_NULLABLE link,
        PrLayoutScrollFlags* PR_NULLABLE axis) {
    if (!scroller->holding)
        return false;
    if (link != nullptr)
        *link = scroller->held;
    if (axis != nullptr)
        *axis = scroller->heldAxis;
    return true;
}

bool prLayoutScrollerRunning(const PrLayoutScroller* scroller) {
    return scroller->scrolls.count != 0;
}

bool prLayoutScrollerScrolls(const PrLayoutScroller* scroller, PrLayoutScrollLink link) {
    return scrollOf(const_cast<PrLayoutScroller*>(scroller), link) != nullptr;
}
