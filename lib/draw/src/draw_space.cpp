// Spaces as a consumer walks the transforms, and snapping in them.

#include "draw/src/draw_space.h"

#include "pr/float.h"
#include "pr/vec.h"

namespace pr_impl {

namespace {

// The minimum ratio of the smallest to the largest factor by which a transform scales a length near a point. Below it,
// the transform collapses. A rotation or uniform scale keeps the ratio at 1.
constexpr double kCollapse = 1e-6;

// Returns true if the transform collapses the plane or is not finite. It collapses if its smallest scale is a vanishing
// fraction of its largest. The test is of the transform in floats, which maps geometry.
bool collapses(const PrAffine2& t) {
    const float values[6] = {t.a, t.b, t.c, t.d, t.e, t.f};
    for (float value : values) {
        if (!prF32IsFinite(value))
            return true;
    }
    double a = double(t.a);
    double b = double(t.b);
    double c = double(t.c);
    double d = double(t.d);
    double determinant = prF64Abs(a * d - c * b);
    double squares = a * a + b * b + c * c + d * d;
    double largest = (squares + prF64Sqrt(prF64Max(squares * squares - 4 * determinant * determinant, 0))) / 2;
    return !(largest > 0) || determinant <= kCollapse * largest;
}

// How a snap space maps the axes of its space onto the target's: each onto one of the target's axes, either way round,
// or not.
enum {
    Alignment_None,
    Alignment_Straight,         // x onto x and y onto y
    Alignment_Swapped,          // x onto y and y onto x
};
typedef uint8_t Alignment;

Alignment alignmentOf(const PrDAffine2& s) {
    if (s.b == 0 && s.c == 0 && s.a != 0 && s.d != 0)
        return Alignment_Straight;
    if (s.a == 0 && s.d == 0 && s.b != 0 && s.c != 0)
        return Alignment_Swapped;
    return Alignment_None;
}

// Returns `at` rounded to the nearest whole number, half up.
double roundHalfUp(double at) {
    return prF64Floor(at + 0.5);
}

// Returns the coordinate `x` along x, or `y` along y, of the snap space `s` with alignment `a`, moved to where it lies
// on the nearest target pixel.
double snapX(const PrDAffine2& s, Alignment a, double x) {
    if (a == Alignment_Straight)
        return (roundHalfUp(s.a * x + s.e) - s.e) / s.a;
    return (roundHalfUp(s.b * x + s.f) - s.f) / s.b;
}
double snapY(const PrDAffine2& s, Alignment a, double y) {
    if (a == Alignment_Straight)
        return (roundHalfUp(s.d * y + s.f) - s.f) / s.d;
    return (roundHalfUp(s.c * y + s.e) - s.e) / s.c;
}

// Returns `width` rounded to a whole number of target pixels, and to at least one target pixel if `width` is positive.
// `scale` is the number of target pixels per unit along the axis of `width`. The result is in units.
float snapWidth(float width, double scale) {
    if (width <= 0 || scale <= 0)
        return width;
    double pixels = roundHalfUp(double(width) * scale);
    return float((pixels < 1 ? 1 : pixels) / scale);
}

PrRect snapRect(const PrDAffine2& s, Alignment a, PrRect r) {
    return PrRect{
        float(snapX(s, a, double(r.left))), float(snapY(s, a, double(r.top))),
        float(snapX(s, a, double(r.right))), float(snapY(s, a, double(r.bottom))),
    };
}

} // namespace

DrawSpace drawSpaceFromDAffine2(PrDAffine2 transform) {
    PrAffine2 affine = prAffine2FromDAffine2(transform);
    return DrawSpace{.daffine = transform, .affine = affine, .snap = transform, .degenerate = collapses(affine)};
}

DrawSpace drawSpacePush(const DrawSpace* space, const PrDrawTransform* transform) {
    PrDAffine2 affine = transform->affine;
    // A snapped origin moves to where the snap space puts it on a target pixel, and a snapped rectangle stretches to
    // its rounded edges.
    Alignment alignment = alignmentOf(space->snap);
    if (alignment != Alignment_None && (transform->snap & PrDrawSnapFlag_Rect) != 0 && affine.b == 0 && affine.c == 0) {
        PrVec2 extent = transform->snapExtent;
        double left = snapX(space->snap, alignment, affine.e);
        double top = snapY(space->snap, alignment, affine.f);
        double right = snapX(space->snap, alignment, affine.e + affine.a * double(extent.x));
        double bottom = snapY(space->snap, alignment, affine.f + affine.d * double(extent.y));
        if (extent.x > 0)
            affine.a = (right - left) / double(extent.x);
        if (extent.y > 0)
            affine.d = (bottom - top) / double(extent.y);
        affine.e = left;
        affine.f = top;
    } else if (alignment != Alignment_None) {
        if ((transform->snap & PrDrawSnapFlag_X) != 0)
            affine.e = snapX(space->snap, alignment, affine.e);
        if ((transform->snap & PrDrawSnapFlag_Y) != 0)
            affine.f = snapY(space->snap, alignment, affine.f);
    }
    bool apart = (transform->snap & PrDrawSnapFlag_Apart) != 0;
    if (affine.a == 1 && affine.b == 0 && affine.c == 0 && affine.d == 1) {
        DrawSpace next = drawSpaceMoved(space, PrDVec2{affine.e, affine.f});
        if (apart)
            next.snap = space->snap;
        return next;
    }
    DrawSpace next = drawSpaceFromDAffine2(prDAffine2Concat(affine, space->daffine));
    next.snap = apart ? space->snap : prDAffine2Concat(affine, space->snap);
    next.degenerate = next.degenerate || space->degenerate;
    return next;
}

DrawSpace drawSpaceMoved(const DrawSpace* space, PrDVec2 offset) {
    // A translation moves the plane without changing how it collapses, unless it is not finite.
    PrDAffine2 m = space->daffine;
    DrawSpace next = *space;
    next.daffine.e = m.a * offset.x + m.c * offset.y + m.e;
    next.daffine.f = m.b * offset.x + m.d * offset.y + m.f;
    next.affine.e = float(next.daffine.e);
    next.affine.f = float(next.daffine.f);
    PrDAffine2 s = space->snap;
    next.snap.e = s.a * offset.x + s.c * offset.y + s.e;
    next.snap.f = s.b * offset.x + s.d * offset.y + s.f;
    next.degenerate = space->degenerate || !prF32IsFinite(next.affine.e) || !prF32IsFinite(next.affine.f);
    return next;
}

PrRect drawSpaceSnapRect(const DrawSpace* space, PrRect rect) {
    Alignment a = alignmentOf(space->snap);
    return a != Alignment_None ? snapRect(space->snap, a, rect) : rect;
}

PrDrawBorder drawSpaceSnapBorder(const DrawSpace* space, const PrDrawBorder* border) {
    PrDrawBorder out = *border;
    const PrDAffine2& s = space->snap;
    Alignment a = alignmentOf(s);
    if (a == Alignment_None)
        return out;
    out.shape.rect = snapRect(s, a, border->shape.rect);
    double scaleX = prF64Abs(a == Alignment_Straight ? s.a : s.b);
    double scaleY = prF64Abs(a == Alignment_Straight ? s.d : s.c);
    for (uint32_t side = 0; side < PrRectSide_Count; ++side) {
        bool horizontal = side == PrRectSide_Left || side == PrRectSide_Right;
        out.sides[side].width = snapWidth(border->sides[side].width, horizontal ? scaleX : scaleY);
    }
    return out;
}

PrRect drawSpaceSnapTile(const DrawSpace* space, const PrDrawBrush* brush) {
    const PrRect& exact = brush->image.tiles.tile;
    const PrDAffine2& s = space->snap;
    Alignment a = alignmentOf(s);
    const PrAffine2& t = brush->transform;
    bool straight = t.b == 0 && t.c == 0 && prF32Abs(t.a) == 1 && prF32Abs(t.d) == 1;
    bool turned = t.a == 0 && t.d == 0 && prF32Abs(t.b) == 1 && prF32Abs(t.c) == 1;
    PrAffine2 back{};
    if (a == Alignment_None || brush->kind != PrDrawBrushKind_Image || brush->space != PrDrawBrushSpace_User ||
            !(straight || turned) || !prAffine2Invert(t, &back))
        return exact;
    PrRect placed = prAffine2MapRect(t, exact);
    PrRect snapped = snapRect(s, a, placed);
    const PrDrawTiles& tiles = brush->image.tiles;
    bool padX = (turned ? tiles.y : tiles.x) == PrDrawExtend_Pad;
    bool padY = (turned ? tiles.x : tiles.y) == PrDrawExtend_Pad;
    PrRect shifted{
        snapped.left, snapped.top, padX ? snapped.right : snapped.left + (placed.right - placed.left),
        padY ? snapped.bottom : snapped.top + (placed.bottom - placed.top),
    };
    // A tile already on target pixels keeps its exact edges, which mapping there and back could round.
    bool same = shifted.left == placed.left && shifted.top == placed.top && shifted.right == placed.right &&
        shifted.bottom == placed.bottom;
    return same ? exact : prAffine2MapRect(back, shifted);
}

PrDrawGeometry drawSpaceSnapGeometry(const DrawSpace* space, const PrDrawGeometry* geometry, PrDrawEdges edges) {
    PrDrawGeometry g = *geometry;
    if (edges != PrDrawEdges_Snapped)
        return g;
    if (g.kind == PrDrawGeometryKind_Rect)
        g.rect = drawSpaceSnapRect(space, g.rect);
    else if (g.kind == PrDrawGeometryKind_CornerRect)
        g.cornerRect.rect = drawSpaceSnapRect(space, g.cornerRect.rect);
    return g;
}

PrDrawBrush drawSpaceSnapBrush(const DrawSpace* space, const PrDrawBrush* brush, PrDrawEdges edges) {
    PrDrawBrush b = *brush;
    if (edges == PrDrawEdges_Snapped && b.kind == PrDrawBrushKind_Image)
        b.image.tiles.tile = drawSpaceSnapTile(space, brush);
    return b;
}

} // namespace pr_impl
