// Places: where a reader of a picture draws as it walks the transforms from the root, composed as a renderer composes
// them, snapping included, so that a reader finds what a renderer would draw where.

#pragma once

#include "pr/base.h"
#include "pr/draw.h"
#include "pr/geom.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Where a reader draws: the composition of the transforms from the root, and the snap space, the composition without
// the transforms that snap apart, in which snapped edges round to target pixels (PrDrawSnapFlags).
typedef struct PrDrawPlace {
    PrDAffine2 transform;
    PrDAffine2 snap;
    bool degenerate;            // the place collapses the plane, and nothing in it draws
} PrDrawPlace;

// Returns the place of `transform` alone, as at the root.
PrDrawPlace prDrawPlaceFromDAffine2(PrDAffine2 transform);

// Returns the place inside `transform`, which applies before `place`. Its origin and its rectangle snap as its flags
// say, in the snap space of `place`.
PrDrawPlace prDrawPlacePush(const PrDrawPlace* place, const PrDrawTransform* transform);

// Returns `place` moved by `offset`, which applies before it, as inside an embedded picture.
PrDrawPlace prDrawPlaceMoved(const PrDrawPlace* place, PrDVec2 offset);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
