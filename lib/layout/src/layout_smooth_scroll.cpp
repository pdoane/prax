// Smooth scrolls.

#include "pr/layout_smooth_scroll.h"

#include "pr/alloc.h"
#include "pr/float.h"
#include "pr/layout_animation.h"
#include "pr/raw_array.h"

namespace pr_impl {

namespace {

// A smooth scroll of a container: from where, to where, when it started and how long it takes.
struct SmoothScroll {
    PrLayoutNode node;
    PrLayoutVec from;
    PrLayoutVec to;
    double start;
    double duration;
};

// The smooth scrolls of a tree (PrLayoutSmoothScrolls).
struct LayoutSmoothScrolls {
    RawArray<SmoothScroll> scrolls;
};

SmoothScroll* scrollOf(LayoutSmoothScrolls* s, PrLayoutNode node) {
    for (uint32_t i = 0; i < s->scrolls.count; ++i) {
        if (s->scrolls.data[i].node == node)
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

} // namespace

} // namespace pr_impl

using namespace pr_impl;

struct PrLayoutSmoothScrolls : LayoutSmoothScrolls {};

double prLayoutSmoothScrollTime(PrLayoutVec from, PrLayoutVec to) {
    double dx = prF64Abs(double(prLayoutUnitToPx(to.x) - prLayoutUnitToPx(from.x)));
    double dy = prF64Abs(double(prLayoutUnitToPx(to.y) - prLayoutUnitToPx(from.y)));
    double time = prF64Sqrt(dx > dy ? dx : dy) / 60;
    return time < kPrLayoutSmoothScrollMaxTime ? time : kPrLayoutSmoothScrollMaxTime;
}

PrLayoutSmoothScrolls* prLayoutSmoothScrollsCreate(void) {
    return allocZeroed<PrLayoutSmoothScrolls>();
}

void prLayoutSmoothScrollsDestroy(PrLayoutSmoothScrolls* scrolls) {
    scrolls->scrolls.reset();
    prMemoryFree(scrolls);
}

void prLayoutSmoothScrollsStart(PrLayoutSmoothScrolls* scrolls, PrLayoutNode node, PrLayoutVec from, PrLayoutVec to,
        double time) {
    SmoothScroll scroll{node, from, to, time, prLayoutSmoothScrollTime(from, to)};
    if (SmoothScroll* running = scrollOf(scrolls, node))
        *running = scroll;
    else
        scrolls->scrolls.push(scroll);
}

bool prLayoutSmoothScrollsTarget(const PrLayoutSmoothScrolls* scrolls, PrLayoutNode node, PrLayoutVec* out) {
    const SmoothScroll* running = scrollOf(const_cast<PrLayoutSmoothScrolls*>(scrolls), node);
    if (running == nullptr)
        return false;
    *out = running->to;
    return true;
}

void prLayoutSmoothScrollsCancel(PrLayoutSmoothScrolls* scrolls, PrLayoutNode node) {
    for (uint32_t i = 0; i < scrolls->scrolls.count; ++i) {
        if (scrolls->scrolls.data[i].node == node) {
            scrolls->scrolls.data[i] = scrolls->scrolls.last();
            scrolls->scrolls.pop();
            return;
        }
    }
}

bool prLayoutSmoothScrollsStep(PrLayoutSmoothScrolls* scrolls, double time, PrLayoutSmoothScrollFn apply,
        void* PR_NULLABLE context) {
    // CSS's `ease` (css-easing-2/#cubic-bezier-easing-functions).
    PrLayoutEasing ease{.x1 = 0.25, .y1 = 0.1, .x2 = 0.25, .y2 = 1, .kind = PrLayoutEasingKind_CubicBezier};
    // The set takes the step before it gives the offsets out, so that `apply` may start or stop a smooth scroll.
    struct Applied {
        PrLayoutNode node;
        PrLayoutVec offset;
        bool arrived;
    };
    RawArray<Applied> applied;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < scrolls->scrolls.count; ++i) {
        SmoothScroll scroll = scrolls->scrolls.data[i];
        double input = scroll.duration > 0 ? (time - scroll.start) / scroll.duration : 1;
        bool arrived = input >= 1;
        PrLayoutVec offset = arrived ? scroll.to : between(scroll.from, scroll.to, prLayoutEase(&ease, input, false));
        if (!arrived)
            scrolls->scrolls.data[kept++] = scroll;
        applied.push(Applied{scroll.node, offset, arrived});
    }
    scrolls->scrolls.count = kept;
    for (const Applied& a : applied.span())
        apply(context, a.node, a.offset, a.arrived);
    applied.reset();
    return prLayoutSmoothScrollsRunning(scrolls);
}

bool prLayoutSmoothScrollsRunning(const PrLayoutSmoothScrolls* scrolls) {
    return scrolls->scrolls.count != 0;
}
