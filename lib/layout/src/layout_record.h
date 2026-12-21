// Recording: the draws and scopes that layout records into pictures (pr/draw_picture.h), in the forms it records them
// in, each from the values that it has at hand.

#pragma once

#include "pr/draw.h"
#include "pr/draw_picture.h"
#include "pr/geom.h"
#include "pr/path.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns true if a border side of `style` paints: any style but none and hidden.
inline bool layoutBorderStylePaints(PrDrawBorderStyle style) {
    return style != PrDrawBorderStyle_None && style != PrDrawBorderStyle_Hidden;
}

// Records a fill or a stroke of a rectangle, a rectangle with corners, an ellipse, a line or a path.
inline void layoutDrawRect(PrDrawRecorder* recorder, PrRect rect, PrDrawPaint paint) {
    PrDrawGeometry geometry = prDrawGeometryRect(rect);
    prDrawShape(recorder, geometry, paint);
}
inline void layoutDrawCornerRect(PrDrawRecorder* recorder, PrCornerRect shape, PrDrawPaint paint) {
    PrDrawGeometry geometry = prDrawGeometryCornerRect(shape);
    prDrawShape(recorder, geometry, paint);
}
inline void layoutDrawEllipse(PrDrawRecorder* recorder, PrVec2 center, PrVec2 radii, PrDrawPaint paint) {
    PrDrawGeometry geometry = prDrawGeometryEllipse(center, radii);
    prDrawShape(recorder, geometry, paint);
}
inline void layoutDrawLine(PrDrawRecorder* recorder, PrVec2 start, PrVec2 end, PrDrawPaint paint) {
    PrDrawGeometry geometry{.kind = PrDrawGeometryKind_Line};
    geometry.line.start = start;
    geometry.line.end = end;
    prDrawShape(recorder, geometry, paint);
}
inline void layoutDrawPath(PrDrawRecorder* recorder, const PrPath* path, PrPathFillRule rule, PrDrawPaint paint) {
    PrDrawGeometry geometry = prDrawGeometryPath(path, rule);
    prDrawShape(recorder, geometry, paint);
}

// Opens a clip to a rectangle or a rectangle with corners.
inline void layoutPushClipRect(PrDrawRecorder* recorder, PrRect rect, PrDrawEdges edges) {
    PrDrawClip clip{.geometry = prDrawGeometryRect(rect), .edges = edges};
    prDrawPushClip(recorder, clip);
}
inline void layoutPushClipCornerRect(PrDrawRecorder* recorder, PrCornerRect shape, PrDrawEdges edges) {
    PrDrawClip clip{.geometry = prDrawGeometryCornerRect(shape), .edges = edges};
    prDrawPushClip(recorder, clip);
}

// Opens a transform that snaps as `snap` says: of an affine map in doubles, or in floats, or of an affine map that fits
// a rectangle of `extent` from the origin to target pixels (PrDrawSnapFlag_Rect).
inline void layoutPushTransform(PrDrawRecorder* recorder, PrDAffine2 affine, PrDrawSnapFlags snap = 0) {
    PrDrawTransform transform{.affine = affine, .snap = snap};
    prDrawPushTransform(recorder, transform);
}
inline void layoutPushAffine(PrDrawRecorder* recorder, PrAffine2 affine) {
    layoutPushTransform(recorder, prDAffine2FromAffine2(affine));
}
inline void layoutPushRectTransform(PrDrawRecorder* recorder, PrDAffine2 affine, PrVec2 extent) {
    PrDrawTransform transform{.affine = affine, .snap = PrDrawSnapFlag_Rect, .snapExtent = extent};
    prDrawPushTransform(recorder, transform);
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
