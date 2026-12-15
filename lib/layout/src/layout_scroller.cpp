// Scrollers (pr/layout_scroller.h).

#include "pr/layout_scroller.h"

#include "pr/alloc.h"
#include "pr/float.h"
#include "pr/layout_animation.h"
#include "pr/raw_array.h"

namespace pr_impl {

namespace {

// A smooth scroll of a container: from where, to where, when it started and how long it takes.
struct SmoothScroll {
    PrLayoutScrollLink link;
    PrLayoutVec from;
    PrLayoutVec to;
    PrLayoutVec at;                 // where the scroll last moved the container
    PrClockTime start;
    double duration;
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
    PrLayoutVec heldFrom;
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
PrLayoutVec between(PrLayoutVec from, PrLayoutVec to, double progress) {
    return PrLayoutVec{
        PrLayoutUnit{int32_t(prF64Round(from.x.raw + (to.x.raw - from.x.raw) * progress))},
        PrLayoutUnit{int32_t(prF64Round(from.y.raw + (to.y.raw - from.y.raw) * progress))},
    };
}

PrLayoutUnit clampUnit(PrLayoutUnit unit, PrLayoutUnit least, PrLayoutUnit greatest) {
    return unit < least ? least : unit > greatest ? greatest : unit;
}

// Returns `offset` within the range of a container.
PrLayoutVec clampOffset(PrLayoutVec offset, PrLayoutRect range) {
    return PrLayoutVec{clampUnit(offset.x, range.left, range.right), clampUnit(offset.y, range.top, range.bottom)};
}

// Returns where the container `link`, whose offset is `offset`, is heading: the target of its smooth scroll, or its
// offset.
PrLayoutVec headingOf(LayoutScroller* s, PrLayoutScrollLink link, PrLayoutVec offset) {
    if (s->host.heading != nullptr) {
        PrLayoutVec heading = offset;
        s->host.heading(s->host.context, link, &heading);
        return heading;
    }
    const SmoothScroll* running = scrollOf(s, link);
    return running != nullptr ? running->to : offset;
}

// Starts a smooth scroll of `link` from `from`, its offset now, to `to`, in place of one that runs, or has the host
// start it.
void startSmooth(LayoutScroller* s, PrLayoutScrollLink link, PrLayoutVec from, PrLayoutVec to, PrClockTime time) {
    if (s->host.glide != nullptr) {
        s->host.glide(s->host.context, link, to);
        return;
    }
    SmoothScroll scroll{link, from, to, from, time, prLayoutSmoothScrollTime(from, to)};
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
            PrLayoutVec from = smooth ? headingOf(s, link, info.offset) : info.offset;
            PrLayoutVec to = clampOffset(from + offered, info.range);
            if ((info.userAxes & PrLayoutScrollFlag_X) == 0)
                to.x = from.x;
            if ((info.userAxes & PrLayoutScrollFlag_Y) == 0)
                to.y = from.y;
            if (to != from) {
                if (smooth) {
                    startSmooth(s, link, info.offset, to, time);
                } else {
                    cancelSmooth(s, link);
                    s->host.move(s->host.context, link, to);
                }
                taken = to - from;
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

double prLayoutSmoothScrollTime(PrLayoutVec from, PrLayoutVec to) {
    double dx = prF64Abs(double(prLayoutUnitToPx(to.x) - prLayoutUnitToPx(from.x)));
    double dy = prF64Abs(double(prLayoutUnitToPx(to.y) - prLayoutUnitToPx(from.y)));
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
        PrLayoutVec heading = headingOf(s, chain[i], info.offset);
        PrLayoutUnit at = x ? heading.x : heading.y;
        PrLayoutUnit room{};
        if ((info.userAxes & axis) != 0) {
            PrLayoutUnit least = x ? info.range.left : info.range.top;
            PrLayoutUnit greatest = x ? info.range.right : info.range.bottom;
            room = back ? at - least : greatest - at;
        }
        if (room <= PrLayoutUnit{}) {
            if ((info.chainAxes & axis) == 0)
                return false;
            continue;
        }
        PrLayoutUnit extent = x ? info.port.x : info.port.y;
        PrLayoutUnit distance = line;
        if (key == PrLayoutScrollKey_Page && extent > line + line)
            distance = extent - line;
        if (key == PrLayoutScrollKey_End || distance > room)
            distance = room;
        PrLayoutVec to = heading;
        if (x)
            to.x = back ? at - distance : at + distance;
        else
            to.y = back ? at - distance : at + distance;
        prLayoutScrollerScrollTo(scroller, chain[i], to, (flags & PrLayoutScrollerFlag_Smooth) != 0, time);
        return true;
    }
    return false;
}

void prLayoutScrollerScrollTo(PrLayoutScroller* scroller, PrLayoutScrollLink link, PrLayoutVec offset, bool smooth,
        PrClockTime time) {
    LayoutScroller* s = scroller;
    PrLayoutScrollLinkInfo info{};
    if (!s->host.describe(s->host.context, link, &info) || info.kind != PrLayoutScrollLinkKind_Container)
        return;
    PrLayoutVec to = clampOffset(offset, info.range);
    if (smooth) {
        if (to != info.offset || scrollOf(s, link) != nullptr || s->host.glide != nullptr)
            startSmooth(s, link, info.offset, to, time);
        return;
    }
    cancelSmooth(s, link);
    if (to != info.offset)
        s->host.move(s->host.context, link, to);
}

bool prLayoutScrollerTarget(const PrLayoutScroller* scroller, PrLayoutScrollLink link, PrLayoutVec* out) {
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
        PrLayoutVec offset;
        PrLayoutVec rest;           // what the scroll had yet to move before the step
        bool arrived;
    };
    RawArray<Stepped> stepped;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < s->scrolls.count; ++i) {
        SmoothScroll scroll = s->scrolls.data[i];
        if (prClockTimeIsNone(scroll.start))
            scroll.start = time;
        double input = scroll.duration > 0 ? (time - scroll.start) / scroll.duration : 1;
        bool done = input >= 1;
        PrLayoutVec offset = done ? scroll.to : between(scroll.from, scroll.to, prLayoutEase(&ease, input, false));
        if (!done)
            s->scrolls.data[kept++] = scroll;
        stepped.push(Stepped{scroll.link, offset, scroll.to - scroll.at, done});
    }
    s->scrolls.count = kept;
    for (const Stepped& step : stepped) {
        PrLayoutScrollLinkInfo info{};
        bool there = s->host.describe(s->host.context, step.link, &info);
        // A container that is gone stops its scroll, and one that has since become a taker takes the rest of it. Either
        // arrives where it stops.
        if (!there || info.kind != PrLayoutScrollLinkKind_Container) {
            cancelSmooth(s, step.link);
            if (there && s->host.take != nullptr && step.rest != PrLayoutVec{})
                s->host.take(s->host.context, step.link, step.rest);
            if (arrived != nullptr)
                arrived(context, step.link);
            continue;
        }
        // The host's move may start another scroll of the container, which goes on from where this one moved it.
        if (SmoothScroll* running = scrollOf(s, step.link))
            running->at = step.offset;
        if (info.offset != step.offset)
            s->host.move(s->host.context, step.link, clampOffset(step.offset, info.range));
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
        PrVec2 at = prLayoutVecToPx(info.offset);
        float moved = (along - hit->thumbCenter) * hit->perPx;
        PrVec2 to = x ? PrVec2{at.x + moved, at.y} : PrVec2{at.x, at.y + moved};
        prLayoutScrollerScrollTo(scroller, link, prLayoutVecFromPx(to), false, time);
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
    PrVec2 from = prLayoutVecToPx(s->heldFrom);
    float moved = ((x ? point.x : point.y) - s->heldAlong) * s->perPx;
    PrVec2 to = x ? PrVec2{from.x + moved, from.y} : PrVec2{from.x, from.y + moved};
    prLayoutScrollerScrollTo(scroller, s->held, prLayoutVecFromPx(to), false, time);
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
