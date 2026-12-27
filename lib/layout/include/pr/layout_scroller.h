// Scrollers: what moves scroll containers for a user and for a program, for every client of layout alike: the HTML view
// and its documents, lib/ui, and the compositor.
//
// A scroll moves along a chain of links, from the innermost outward, which its caller builds: from the box under a
// wheel's point, from the focused box for a key, or from a box that a program scrolls. A link is a scroll container,
// which the scroller moves within its range along the axes that a user may scroll, or a taker, which takes what it can
// of a delta itself, as a widget that pans its own content does. Each link passes what it does not take to the links
// after it, along the axes that it chains (css-overscroll-1/#scroll-chaining).
//
// The scroller reads and moves the links through its host, so that it serves a layout tree, the documents of a page and
// their frames, or a compositor's scenes in the same way. A link is a node of an owner, such as a document or a content
// that a compositor embeds, which the host knows them by.
//
// A smooth scroll takes √d / 60 seconds over a distance of d px along its longer axis, at most
// kPrLayoutSmoothScrollMaxTime, eased as CSS's `ease`. A longer scroll takes longer, but less than in proportion, so
// that a short one is quick and a long one is still followed. A scroll that starts while another of the same container
// runs starts from where that one is, toward its own target, over the time of its own distance. Each step goes on from
// where the container is, so that what else moves it, as scroll anchoring does, moves the target as far, and a scroll
// to an edge of the range keeps to that edge as the range changes, as the content grows. cssom-view-1 leaves the timing
// to the user agent (cssom-view-1/#concept-smooth-scroll).
//
// Times are on the clock that the caller keeps to. A smooth scroll that starts at the absent time starts at the next
// step (prLayoutScrollerStep), as one that a host starts before it has a frame's time does.

#pragma once

#include "pr/base.h"
#include "pr/clock.h"
#include "pr/layout_query.h"
#include "pr/layout_scrollbars.h"
#include "pr/layout_tree.h"
#include "pr/layout_unit.h"
#include "pr/layout_wheel.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The longest that a smooth scroll takes, in milliseconds.
PR_CONSTANT double kPrLayoutSmoothScrollMaxTime = 1500;

// Returns the time, in milliseconds, that a smooth scroll from `from` to `to` takes.
double prLayoutSmoothScrollTime(PrLayoutScrollVec from, PrLayoutScrollVec to);

// A link of a scroll's chain: a node of an owner, which the host knows them by. A scroll container's node is
// kPrLayoutNodeNone for its owner's viewport.
PR_NO_PADDING_BEGIN
typedef struct PrLayoutScrollLink {
    uint64_t owner;
    PrLayoutNode node;
} PrLayoutScrollLink;
PR_NO_PADDING_END

// What a link is.
enum {
    PrLayoutScrollLinkKind_Container,   // a scroll container, which the scroller moves
    PrLayoutScrollLinkKind_Taker,       // what takes deltas itself, through the host
};
typedef uint8_t PrLayoutScrollLinkKind;

// What a link is now. A container has an offset within its range, and a scrollport of `port` units. `userAxes` are the
// axes along which a user may scroll a container, or along which a taker takes. `chainAxes` are the axes along which it
// passes on what it does not take.
typedef struct PrLayoutScrollLinkInfo {
    PrLayoutScrollLinkKind kind;
    PrLayoutScrollFlags userAxes;
    PrLayoutScrollFlags chainAxes;
    PrLayoutScrollVec offset;
    PrLayoutScrollRange range;
    PrLayoutVec port;
} PrLayoutScrollLinkInfo;

// What a scroller reads and moves the links through. Each callback is called with `context`.
typedef struct PrLayoutScrollerHost {
    void* PR_NULLABLE context;

    // Writes what `link` is to `out`, and returns true, or returns false if it is no longer there.
    bool (*describe)(void* PR_NULLABLE context, PrLayoutScrollLink link, PrLayoutScrollLinkInfo* out);

    // Moves the container `link` to `offset`, which is within its range.
    void (*move)(void* PR_NULLABLE context, PrLayoutScrollLink link, PrLayoutScrollVec offset);

    // Gives the taker `link` `delta` of a user's scroll, and returns what it took of it. Null for a host without
    // takers.
    PrLayoutVec (*PR_NULLABLE take)(void* PR_NULLABLE context, PrLayoutScrollLink link, PrLayoutVec delta);

    // Tells the host that `link` took part of a user's scroll: a container that moved or started to move, or a taker
    // that took some of it. A host delivers the user's event to it, for example. Null for none.
    void (*PR_NULLABLE took)(void* PR_NULLABLE context, PrLayoutScrollLink link);

    // For a host that runs the smooth scrolls of its containers itself, as a document that fires events as they move
    // does: starts a smooth scroll of the container `link` to `offset`, within its range, from where it is, and writes
    // where `link` is heading to `out`. With these, the scroller decides only where its scrolls go. Null for a host
    // whose smooth scrolls the scroller runs.
    void (*PR_NULLABLE glide)(void* PR_NULLABLE context, PrLayoutScrollLink link, PrLayoutScrollVec offset);
    void (*PR_NULLABLE heading)(void* PR_NULLABLE context, PrLayoutScrollLink link, PrLayoutScrollVec* out);
} PrLayoutScrollerHost;

// What moves the containers of a host's chains.
typedef struct PrLayoutScroller PrLayoutScroller;

// Creates a scroller over `host`, which it copies, or destroys one.
PrLayoutScroller* prLayoutScrollerCreate(const PrLayoutScrollerHost* host);
void prLayoutScrollerDestroy(PrLayoutScroller* PR_NULLABLE scroller);

// How a user's scroll moves.
enum {
    PrLayoutScrollerFlag_Chains = 1u << 0,  // what a link does not take passes to the links after it
    PrLayoutScrollerFlag_Smooth = 1u << 1,  // each container moves smoothly, from where it is heading
};
typedef uint8_t PrLayoutScrollerFlags;

// What a user's scroll did: the part of its delta that no link took, and the first link that took part of it.
typedef struct PrLayoutScrolled {
    PrLayoutVec rest;
    bool moved;
    PrLayoutScrollLink mover;
} PrLayoutScrolled;

// Scrolls by `delta` along the `count` links of `chain`, as a user's scroll does, at `time`. Each container moves
// within its range along the axes that a user may scroll it, from where a smooth scroll of it is heading if it moves
// smoothly, so that scrolls in quick succession add up. A container that moves at once stops its smooth scroll.
PrLayoutScrolled prLayoutScrollerScrollBy(PrLayoutScroller* scroller, const PrLayoutScrollLink* chain, uint32_t count,
    PrLayoutVec delta, PrLayoutScrollerFlags flags, PrClockTime time);

// Scrolls by a user's wheel of `phase` at `point` and `time`, as prLayoutScrollerScrollBy does, chaining. Wheels form
// sequences (prLayoutWheelSequenceNext): the first link that a sequence moves takes the rest of the sequence alone, and
// stops at its end, so that a gesture scrolls one container. The next sequence starts from `chain` again.
PrLayoutScrolled prLayoutScrollerWheel(PrLayoutScroller* scroller, const PrLayoutScrollLink* chain, uint32_t count,
    PrLayoutVec point, PrLayoutVec delta, PrLayoutWheelPhase phase, PrLayoutScrollerFlags flags, PrClockTime time);

// How far a key scrolls.
enum {
    PrLayoutScrollKey_Line,     // a line of `line` units, as an arrow does
    PrLayoutScrollKey_Page,     // the scrollport less a line, as Page Up, Page Down and Space do
    PrLayoutScrollKey_End,      // to the start or the end of the range, as Home and End do
};
typedef uint8_t PrLayoutScrollKey;

// Scrolls as a key does, along the axis and the way of `direction`, a unit vector along one axis, at `time`: the first
// container of `chain` that a user may scroll that way, and that has room to move, moves as far as `key` says and room
// allows, measured from where it is heading. A container without room whose overscroll behavior contains the axis keeps
// the key from the containers after it (css-overscroll-1/#scroll-chaining). Returns true if a container moves.
bool prLayoutScrollerKey(PrLayoutScroller* scroller, const PrLayoutScrollLink* chain, uint32_t count,
    PrLayoutScrollKey key, PrVec2 direction, PrLayoutUnit line, PrLayoutScrollerFlags flags, PrClockTime time);

// Scrolls the container `link` to `offset`, within its range, as a program does: smoothly from where it is if `smooth`,
// and otherwise at once, which stops a smooth scroll of it.
void prLayoutScrollerScrollTo(PrLayoutScroller* scroller, PrLayoutScrollLink link, PrLayoutScrollVec offset, bool smooth,
    PrClockTime time);

// Returns where the container `link` is heading: the target of its smooth scroll, or its offset. Writes it to `out`,
// and returns false if the container is not there.
bool prLayoutScrollerTarget(const PrLayoutScroller* scroller, PrLayoutScrollLink link, PrLayoutScrollVec* out);

// Stops the smooth scroll of `link`, if one runs, where it is, as a user's scroll of the container does
// (cssom-view-1/#smooth-scroll-aborted).
void prLayoutScrollerCancel(PrLayoutScroller* scroller, PrLayoutScrollLink link);

// Moves each container that scrolls smoothly to its offset at `time`, through the host. Calls `arrived`, if not null,
// with each container that reaches its target then, which no longer scrolls. A link that is gone stops its scroll, and
// one that has become a taker since its scroll started is given the rest of the scroll (PrLayoutScrollerHost::take) and
// stops; `arrived` is called with each. Returns true if any still scrolls, so that the caller makes another frame.
typedef void (*PrLayoutScrollArrivedFn)(void* PR_NULLABLE context, PrLayoutScrollLink link);
bool prLayoutScrollerStep(PrLayoutScroller* scroller, PrClockTime time, PrLayoutScrollArrivedFn PR_NULLABLE arrived,
    void* PR_NULLABLE context);

// Presses the scrollbar of the container `link` that `hit` found at `point`, and holds its thumb for a drag
// (prLayoutScrollerDragScrollbar): a press on the track first moves the thumb's center to the point. `point` is in the
// space that the hit test took it in. Returns true if it holds a thumb, which a press on the scrollbars' corner, or on
// a scrollbar of a container that cannot move, does not.
bool prLayoutScrollerPressScrollbar(PrLayoutScroller* scroller, PrLayoutScrollLink link, const PrLayoutScrollbarHit* hit,
    PrVec2 point, PrClockTime time);

// Moves the held thumb with the pointer at `point`, as its press measured it, scrolling its container at once.
void prLayoutScrollerDragScrollbar(PrLayoutScroller* scroller, PrVec2 point, PrClockTime time);

// Lets go of the held thumb, if one is held.
void prLayoutScrollerReleaseScrollbar(PrLayoutScroller* scroller);

// Writes the container whose thumb is held and the thumb's axis, and returns true, or returns false if none is held.
bool prLayoutScrollerHeldScrollbar(const PrLayoutScroller* scroller, PrLayoutScrollLink* PR_NULLABLE link,
    PrLayoutScrollFlags* PR_NULLABLE axis);

// Returns true if any container scrolls smoothly, or `link` does.
bool prLayoutScrollerRunning(const PrLayoutScroller* scroller);
bool prLayoutScrollerScrolls(const PrLayoutScroller* scroller, PrLayoutScrollLink link);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
