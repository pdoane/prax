// The geometry of scrollbars.

#include "layout/src/layout_scrollbar.h"

#include "pr/float.h"

namespace pr_impl {

LayoutScrollbarParts layoutScrollbarParts(const LayoutScrollbarShape& shape) {
    const LayoutScrollbarShape& s = shape;
    LayoutScrollbarParts parts{};
    const PrRect& r = s.inner;
    bool overlay = s.room <= 0;
    float band = overlay ? kLayoutOverlayBand : s.room;
    bool vertical = (s.shown & PrLayoutScrollFlag_Y) != 0;
    bool horizontal = (s.shown & PrLayoutScrollFlag_X) != 0;
    if (vertical) {
        float x = s.left ? r.left : r.right - band;
        float top = !overlay && (s.gutters & LayoutSideFlag_Top) != 0 ? r.top + band : r.top;
        bool cut = horizontal && (overlay || (s.gutters & LayoutSideFlag_Bottom) != 0);
        parts.track[1] = PrRect{x, top, x + band, r.bottom - (cut ? band : 0)};
        parts.tracks[1] = true;
    }
    if (horizontal) {
        float left = r.left;
        float right = r.right;
        if (overlay) {
            left += vertical && s.left ? band : 0;
            right -= vertical && !s.left ? band : 0;
        } else {
            left += (s.gutters & LayoutSideFlag_Left) != 0 ? band : 0;
            right -= (s.gutters & LayoutSideFlag_Right) != 0 ? band : 0;
        }
        parts.track[0] = PrRect{left, r.bottom - band, right, r.bottom};
        parts.tracks[0] = true;
    }
    if (!overlay && vertical && horizontal) {
        float x = s.left ? r.left : r.right - band;
        parts.corner = PrRect{x, r.bottom - band, x + band, r.bottom};
        parts.cornered = true;
    }
    // A thumb that takes room is as thick as 8px is of 15px, and an overlay's is thin until it shows wide, at the outer
    // side of its band. Each is centered across its track, and runs along it from 2px past its start to 2px short of
    // its end, as much of that as the scrollport is of the content, and at least twice its wide thickness.
    constexpr float kInset = 2;
    float classic = prF32Max(1, prF32Round(s.room * 8 / 15));
    float atLeast = overlay ? kLayoutOverlayWide : classic;
    const float ports[2] = {s.port.x, s.port.y};
    const float contents[2] = {s.content.x, s.content.y};
    const float offsets[2] = {s.offset.x, s.offset.y};
    const float least[2] = {s.range.left, s.range.top};
    const float most[2] = {s.range.right, s.range.bottom};
    for (uint32_t axis = 0; axis < 2; ++axis) {
        if (!parts.tracks[axis])
            continue;
        bool wide = (s.wide & (axis == 0 ? PrLayoutScrollFlag_X : PrLayoutScrollFlag_Y)) != 0;
        float thickness = overlay ? (wide ? kLayoutOverlayWide : kLayoutOverlayThin) : classic;
        parts.thickness[axis] = thickness;
        const PrRect& t = parts.track[axis];
        float start = axis == 0 ? t.left : t.top;
        float end = axis == 0 ? t.right : t.bottom;
        float length = end - start - 2 * kInset;
        if (!(most[axis] > least[axis]) || !(contents[axis] > 0) || length <= 0)
            continue;
        float thumb = prF32Max(prF32Min(length, length * ports[axis] / contents[axis]), prF32Min(length, 2 * atLeast));
        parts.travel[axis] = length - thumb;
        float along = start + kInset + (offsets[axis] - least[axis]) / (most[axis] - least[axis]) * (length - thumb);
        // Across the track: centered, or for a thin overlay at its outer side, as far in as a wide one reaches.
        float margin = (band - kLayoutOverlayWide) / 2;
        float across = 0;
        if (axis == 1) {
            if (!overlay || wide)
                across = t.left + (band - thickness) / 2;
            else
                across = s.left ? t.left + margin : t.right - margin - thickness;
            parts.thumb[1] = PrRect{across, along, across + thickness, along + thumb};
        } else {
            across = !overlay || wide ? t.top + (band - thickness) / 2 : t.bottom - margin - thickness;
            parts.thumb[0] = PrRect{along, across, along + thumb, across + thickness};
        }
        parts.thumbs[axis] = true;
    }
    return parts;
}

} // namespace pr_impl
