// Places, as the planner's spaces compose them.

#include "pr/draw_place.h"

#include "draw/src/draw_space.h"

namespace pr_impl {

namespace {

DrawSpace spaceOf(const PrDrawPlace* place) {
    return DrawSpace{
        .daffine = place->transform,
        .affine = prAffine2FromDAffine2(place->transform),
        .snap = place->snap,
        .degenerate = place->degenerate,
    };
}

PrDrawPlace placeOf(const DrawSpace& space) {
    return PrDrawPlace{.transform = space.daffine, .snap = space.snap, .degenerate = space.degenerate};
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrDrawPlace prDrawPlaceFromDAffine2(PrDAffine2 transform) {
    return placeOf(drawSpaceFromDAffine2(transform));
}

PrDrawPlace prDrawPlacePush(const PrDrawPlace* place, const PrDrawTransform* transform) {
    DrawSpace space = spaceOf(place);
    return placeOf(drawSpacePush(&space, transform));
}

PrDrawPlace prDrawPlaceMoved(const PrDrawPlace* place, PrDVec2 offset) {
    DrawSpace space = spaceOf(place);
    return placeOf(drawSpaceMoved(&space, offset));
}
