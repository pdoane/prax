// The geometry of a scroll container's scrollbars, which painting draws and hit testing finds, so that the two agree.

#pragma once

#include "pr/geom.h"
#include "pr/layout_query.h"

#include "layout/src/layout_fragment.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// An overlay's scrollbar, which takes no room: the band along the box's edge that the pointer finds it in and that its
// track fills while it shows wide, and its thumb's thickness when thin and when wide, in px.
constexpr float kLayoutOverlayBand = kPrLayoutScrollbarOverlayBand;
constexpr float kLayoutOverlayThin = 6;
constexpr float kLayoutOverlayWide = 8;

// A scroll container's scrollbars, in px: its inner border edge `inner`, the room that each scrollbar takes at the
// sides `gutters`, or zero for an overlay, the axes along which they show, whether the vertical one stands at the left,
// the overlay's axes that show wide, and the scrollport's extent, the scroll range and the offset that place the
// thumbs. The content that the range scrolls over is as long as the range and the scrollport together.
struct LayoutScrollbarShape {
    PrRect inner;
    float room;
    LayoutSideFlags gutters;
    PrLayoutScrollFlags shown;
    bool left;
    PrLayoutScrollFlags wide;
    PrVec2 port;
    PrRect range;
    PrVec2 offset;
};

// The parts of a container's scrollbars, by axis, 0 for the horizontal scrollbar and 1 for the vertical: each track,
// its thumb if the content overflows along it, the thumb's thickness, and how far the thumb travels along its track
// over the scroll range. A container whose scrollbars take room has a corner between two of them.
struct LayoutScrollbarParts {
    PrRect track[2];
    PrRect thumb[2];
    float thickness[2];
    float travel[2];
    bool tracks[2];
    bool thumbs[2];
    bool cornered;
    PrRect corner;
};

// Returns the parts of the scrollbars of `shape`.
LayoutScrollbarParts layoutScrollbarParts(const LayoutScrollbarShape& shape);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
