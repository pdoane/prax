// Lowering: drawing values broken into simpler parts. Borders are in draw_border.cpp.

#include "pr/draw_lower.h"
#include "draw/src/draw_lower.h"

#include "pr/color_space.h"
#include "pr/float.h"
#include "pr/hash.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/path_stroke.h"
#include "pr/raw_array.h"
#include "pr/vec.h"

#include "draw/src/draw_bounds.h"

namespace pr_impl {

namespace {

// Thresholds in each space's units. A polar color whose chroma or saturation is below the threshold has a powerless
// hue.
constexpr double kPowerlessLch = 1e-2;
constexpr double kPowerlessOklch = 4e-5;
constexpr double kPowerlessJzczhz = 0.0000026;
constexpr double kPowerlessHsl = 1e-3;

// ---------------------------------------------------------------------------------------------------------------------
// Geometry and strokes

void addPolyline(PrPath* out, const PrVec2* points, uint32_t count, bool closed) {
    prPathMoveTo(out, points[0]);
    for (uint32_t i = 1; i < count; ++i)
        prPathLineTo(out, points[i]);
    if (count == 1)
        prPathLineTo(out, points[0]);
    if (closed)
        prPathClose(out);
}

// Appends each contour of `path` to `closed` or `open`, depending on whether the contour is closed.
void splitContours(const PrPath* path, PrPath* closed, PrPath* open) {
    const PrPathVerb* verbs = prPathVerbs(path);
    const PrVec2* points = prPathPoints(path);
    uint32_t count = prPathVerbCount(path);
    uint32_t verb = 0;
    uint32_t point = 0;
    while (verb < count) {
        uint32_t end = verb + 1;
        while (end < count && verbs[end] != PrPathVerb_Move)
            ++end;
        PrPath* into = verbs[end - 1] == PrPathVerb_Close ? closed : open;
        for (uint32_t i = verb; i < end; ++i) {
            switch (verbs[i]) {
                case PrPathVerb_Move:
                    prPathMoveTo(into, points[point++]);
                    break;
                case PrPathVerb_Line:
                    prPathLineTo(into, points[point++]);
                    break;
                case PrPathVerb_Quad:
                    prPathQuadTo(into, points[point], points[point + 1]);
                    point += 2;
                    break;
                case PrPathVerb_Cubic:
                    prPathCubicTo(into, points[point], points[point + 1], points[point + 2]);
                    point += 3;
                    break;
                case PrPathVerb_Close:
                    prPathClose(into);
                    break;
            }
        }
        verb = end;
    }
}

// Strokes `geometry` at `widthFactor` times the stroke's width into target space, and appends the outline to `out`.
void strokeInto(const PrDrawStroke* stroke, const PrPath* geometry, PrAffine2 transform,
        float tolerance, float widthFactor, PrPathPolyline* out) {
    if (prPathVerbCount(geometry) == 0)
        return;
    PrPathStroke shape = stroke->shape;
    shape.width *= widthFactor;
    if (prAffine2IsSimilarity(transform)) {
        // Strokes in device space, with lengths scaled by the transform's scale, and the direction of a contour of zero
        // length mapped with the geometry.
        PrPath* mapped = prPathCreate();
        prPathAddPath(mapped, geometry, transform);
        PrVec2 direction = shape.zeroLengthDirection;
        shape.zeroLengthDirection = PrVec2{
            transform.a * direction.x + transform.c * direction.y,
            transform.b * direction.x + transform.d * direction.y,
        };
        RawArray<float> dashes;
        float scale = prAffine2MaxScale(transform);
        shape.width *= scale;
        shape.dashOffset *= scale;
        for (uint32_t i = 0; i < shape.dashCount; ++i)
            dashes.push(shape.dashes[i] * scale);
        shape.dashes = dashes.data;
        prPathStrokeOutline(mapped, &shape, tolerance, out);
        dashes.reset();
        prPathDestroy(mapped);
        return;
    }
    float scale = prAffine2MaxScale(transform);
    if (!(scale > 0))
        return;
    uint32_t first = out->pointCount;
    prPathStrokeOutline(geometry, &shape, tolerance / scale, out);
    for (uint32_t i = first; i < out->pointCount; ++i)
        out->points[i] = prAffine2MapPoint(transform, out->points[i]);
}

// ---------------------------------------------------------------------------------------------------------------------
// Gradients

// Returns true if a color's hue is powerless, such as for a gray.
bool huePowerless(PrColorSpace space, const double c[3]) {
    switch (space) {
        case PrColorSpace_Lch:
            return c[1] < kPowerlessLch;
        case PrColorSpace_Oklch:
            return c[1] < kPowerlessOklch;
        case PrColorSpace_Jzczhz:
            return c[1] <= kPowerlessJzczhz;
        case PrColorSpace_Hsl:
            return c[1] < kPowerlessHsl || c[2] <= 0 || c[2] >= 100;
        case PrColorSpace_Hwb:
            return c[1] + c[2] >= 100 - kPowerlessHsl;
        default:
            return false;
    }
}

// A stop in the interpolation space. Its channels other than hue are premultiplied, unless the ramp mixes straight.
struct SpaceStop {
    float offset;
    float hint;
    double channels[3];
    double alpha;
    bool powerless;
};

struct Ramp {
    const PrDrawBrush* brush;
    PrColorSpace space;
    uint32_t hue;
    bool straight;              // stops interpolate color and alpha separately
    RawArray<SpaceStop> stops;
};

void prepareStops(Ramp& ramp) {
    const PrDrawBrush* brush = ramp.brush;
    float previous = -kPrF32Infinity;
    for (uint32_t i = 0; i < brush->stopCount; ++i) {
        const PrDrawColorStop& stop = brush->stops[i];
        SpaceStop s{};
        s.offset = prF32Max(stop.offset, previous);
        previous = s.offset;
        s.hint = stop.hint;
        PrColor color = stop.color;
        double rgb[3] = {double(color.r), double(color.g), double(color.b)};
        prColorConvert(PrColorSpace_Srgb, ramp.space, rgb, s.channels);
        s.alpha = double(prF32Clamp(color.a, 0, 1));
        s.powerless = huePowerless(ramp.space, s.channels);
        if (stop.hasHue && ramp.hue < 3) {
            s.channels[ramp.hue] = double(stop.hue);
            s.powerless = false;
        }
        for (uint32_t c = 0; c < 3 && !ramp.straight; ++c) {
            if (c != ramp.hue)
                s.channels[c] *= s.alpha;
        }
        ramp.stops.push(s);
    }
}

// Adjusts the two hues so that interpolating between them goes in the requested direction.
void fixHues(PrColorHueMethod mode, double* h1, double* h2) {
    double a = *h1 - 360 * prF64Floor(*h1 / 360);
    double b = *h2 - 360 * prF64Floor(*h2 / 360);
    double d = b - a;
    switch (mode) {
        case PrColorHueMethod_Longer:
            if (d > 0 && d < 180)
                a += 360;
            else if (d > -180 && d <= 0)
                b += 360;
            break;
        case PrColorHueMethod_Increasing:
            if (b < a)
                b += 360;
            break;
        case PrColorHueMethod_Decreasing:
            if (a < b)
                a += 360;
            break;
        default:
            if (d > 180)
                a += 360;
            else if (d < -180)
                b += 360;
            break;
    }
    *h1 = a;
    *h2 = b;
}

// Computes the color a fraction `f` of the way from stop `a` to stop `b`, in the interpolation space, premultiplied as
// the stops are, and its alpha. A hint moves the point at which the two colors mix evenly.
void mixStops(const Ramp& ramp, const SpaceStop& a, const SpaceStop& b, float f, double out[3], double* alpha) {
    if (a.hint > 0 && a.hint != 0.5f && f > 0)
        f = prF32Pow(f, prF32Log(0.5f) / prF32Log(a.hint));
    double h1 = 0;
    double h2 = 0;
    if (ramp.hue < 3) {
        // A powerless hue is missing, and takes the hue of the stop that it mixes with.
        h1 = a.channels[ramp.hue];
        h2 = b.channels[ramp.hue];
        if (a.powerless && !b.powerless)
            h1 = h2;
        else if (b.powerless && !a.powerless)
            h2 = h1;
        fixHues(ramp.brush->hueMethod, &h1, &h2);
    }
    for (uint32_t c = 0; c < 3; ++c) {
        double from = c == ramp.hue ? h1 : a.channels[c];
        double to = c == ramp.hue ? h2 : b.channels[c];
        out[c] = from + (to - from) * double(f);
    }
    *alpha = a.alpha + (b.alpha - a.alpha) * double(f);
}

// A piece of a ramp, and the stops that its colors mix: one stop for a piece of one color.
struct RampSpan {
    float start;
    float end;
    uint32_t a;
    uint32_t b;
    bool flat;                  // the piece has one color
    bool linear;                // the piece's colors mix linearly in the ramp's output space
};

// Returns true if two stops have the same color in the interpolation space.
bool sameStop(const SpaceStop& a, const SpaceStop& b) {
    return a.alpha == b.alpha && a.powerless == b.powerless && a.channels[0] == b.channels[0] &&
        a.channels[1] == b.channels[1] && a.channels[2] == b.channels[2];
}

// Calls `f` with each piece of the ramp, whose colors are in `space`. The pieces cover the parameter from -1 to 2: the
// first stop's color before 0, then from 0 to 1 one color before the first stop, a piece between each pair of stops
// that are apart, and one color after the last, then the last stop's color past 1.
template <typename F>
void eachSpan(const Ramp& ramp, PrColorSpace space, F f) {
    const RawArray<SpaceStop>& s = ramp.stops;
    if (s.count == 0) {
        f(RampSpan{.start = -1, .end = 2, .flat = true});
        return;
    }
    f(RampSpan{.start = -1, .end = 0, .flat = true});
    if (s.data[0].offset > 0)
        f(RampSpan{.start = 0, .end = prF32Min(s.data[0].offset, 1), .flat = true});
    for (uint32_t i = 0; i + 1 < s.count; ++i) {
        const SpaceStop& a = s.data[i];
        const SpaceStop& b = s.data[i + 1];
        float start = prF32Max(a.offset, 0);
        float end = prF32Min(b.offset, 1);
        if (!(end > start))
            continue;
        bool flat = sameStop(a, b);
        // A ramp that mixes straight is linear in the premultiplied output only where its alpha or its color is
        // constant.
        bool sameColor =
            a.channels[0] == b.channels[0] && a.channels[1] == b.channels[1] && a.channels[2] == b.channels[2];
        bool linear = ramp.space == space && ramp.hue >= 3 && (a.hint <= 0 || a.hint == 0.5f) &&
            (!ramp.straight || a.alpha == b.alpha || sameColor);
        f(RampSpan{.start = start, .end = end, .a = i, .b = i + 1, .flat = flat, .linear = linear});
    }
    if (s.last().offset < 1)
        f(RampSpan{.start = prF32Max(s.last().offset, 0), .end = 1, .a = s.count - 1, .b = s.count - 1, .flat = true});
    f(RampSpan{.start = 1, .end = 2, .a = s.count - 1, .b = s.count - 1, .flat = true});
}

// A radial gradient's parameter at a point: the largest t whose circle, of nonnegative radius, passes through it. What
// does not change from point to point is computed once.
struct Radial {
    PrVec2 focal;
    PrVec2 cd;                  // from the start circle's center to the end circle's
    float r0;
    float dr;
    float a;
    float inverse;
    bool none;                  // the circles are one, and no point has a parameter
    bool linear;                // the equation is linear in t

    explicit Radial(const PrDrawBrush& brush) {
        focal = brush.radial.start;
        r0 = brush.radial.startRadius;
        cd = brush.radial.end - focal;
        dr = brush.radial.endRadius - r0;
        a = prVec2Dot(cd, cd) - dr * dr;
        none = prVec2Dot(cd, cd) == 0 && dr == 0;
        linear = prF32Abs(a) < 1e-6f * prF32Max(prVec2Dot(cd, cd), dr * dr);
        inverse = linear ? 0 : 1 / a;
    }

    // Returns the parameter at `point`, or NaN where the gradient paints nothing.
    float at(PrVec2 point) const {
        PrVec2 pd = point - focal;
        float b = prVec2Dot(pd, cd) + r0 * dr;
        float c = prVec2Dot(pd, pd) - r0 * r0;
        if (none)
            return kPrF32Nan;
        if (linear) {
            float root = b != 0 ? c / (2 * b) : kPrF32Nan;
            return r0 + root * dr >= 0 ? root : kPrF32Nan;
        }
        float discriminant = b * b - a * c;
        if (discriminant < 0)
            return kPrF32Nan;
        float root = prF32Sqrt(discriminant);
        float t1 = (b + root) * inverse;
        float t2 = (b - root) * inverse;
        float larger = prF32Max(t1, t2);
        float smaller = prF32Min(t1, t2);
        return r0 + larger * dr >= 0 ? larger : r0 + smaller * dr >= 0 ? smaller : kPrF32Nan;
    }
};

// Prepares the ramp of the brush's stops in its interpolation space.
void prepareRamp(const PrDrawBrush* brush, Ramp& ramp) {
    ramp.brush = brush;
    bool known = prColorSpaceModel(brush->interpolationSpace) != PrColorModel_Count;
    ramp.space = known ? brush->interpolationSpace : PrColorSpace_Srgb;
    ramp.hue = prColorSpaceHueChannel(ramp.space);
    ramp.straight = brush->interpolationAlpha == PrDrawAlpha_Straight;
    prepareStops(ramp);
}

// ---------------------------------------------------------------------------------------------------------------------
// Decorations and images

// The maximum number of lines that a wavy decoration's centerline flattens to.
constexpr uint32_t kWaveMaxLines = 65536;

// The stops of a gradient's piece of two colors whose alpha varies, for a format that mixes straight: enough that
// straight mixing between them stays close to the premultiplied ramp.
constexpr uint32_t kAlphaSteps = 16;

// The tiles of the middle part of a nine-slice's axis, from `start` over `size` of brush space, whose copies are `tile`
// long before they fit as `mode` says (DrawSliceTiles).
DrawSliceTiles tilesOf(PrDrawSliceMode mode, float start, float size, float tile) {
    if (mode == PrDrawSliceMode_Stretch || !(tile > 0) || !(size > 0) || !prF32IsFinite(size / tile))
        return DrawSliceTiles{};
    if (mode == PrDrawSliceMode_Round) {
        float step = size / prF32Max(prF32Round(size / tile), 1);
        return DrawSliceTiles{.start = start, .copy = step, .period = step};
    }
    if (mode == PrDrawSliceMode_Space) {
        float n = prF32Floor(size / tile);
        if (n < 1)
            return DrawSliceTiles{.period = 1};
        float gap = (size - n * tile) / (n + 1);
        return DrawSliceTiles{.start = start + gap, .copy = tile, .period = tile + gap};
    }
    // Repeat: one copy is centered, and the rest extend outward from it, cut at both ends.
    return DrawSliceTiles{.start = start + size / 2 - tile / 2, .copy = tile, .period = tile};
}

// Returns how far inside its corner box a corner reaches its curve along the diagonal, as a fraction of its radii: the
// rectangle inside that point of each corner lies inside the shape. A concave corner reaches no closer than its radii.
float cornerInset(float shape) {
    if (!(shape >= 0))
        return 1;
    // A superellipse of exponent n = 2^shape meets the diagonal at 2^(-1/n) of its radii from its center.
    return prF32Min(1, 1 - prF32Exp2(-1 / prF32Exp2(shape)) + 0.01f);
}

} // namespace

uint64_t drawGradientRampHash(const PrDrawBrush* brush, PrColor color) {
    const uint32_t mode = uint32_t(brush->interpolationSpace) | uint32_t(brush->hueMethod) << 8 |
        uint32_t(brush->interpolationAlpha) << 16 | uint32_t(brush->extend == PrDrawExtend_None) << 24;
    uint64_t h = prHashBytes(&color, sizeof(color), mode);
    return prHashBytes(brush->stops, sizeof(PrDrawColorStop) * brush->stopCount, h);
}

bool drawGradientRampEquals(const PrDrawBrush* a, PrColor aColor, const PrDrawBrush* b, PrColor bColor) {
    return a->interpolationSpace == b->interpolationSpace && a->hueMethod == b->hueMethod &&
        a->interpolationAlpha == b->interpolationAlpha && a->stopCount == b->stopCount &&
        (a->extend == PrDrawExtend_None) == (b->extend == PrDrawExtend_None) &&
        prMemEquals(&aColor, &bColor, sizeof(PrColor)) &&
        (a->stopCount == 0 || prMemEquals(a->stops, b->stops, sizeof(PrDrawColorStop) * a->stopCount));
}

// ---------------------------------------------------------------------------------------------------------------------
// Geometry and strokes

PrRect drawInscribedRect(PrAffine2 toSurface, PrRect rect) {
    if (prAffine2IsAxisAligned(toSurface))
        return prAffine2MapRect(toSurface, rect);
    PrVec2 c = prAffine2MapPoint(toSurface, PrVec2{(rect.left + rect.right) / 2, (rect.top + rect.bottom) / 2});
    float hw = prRectWidth(rect) / 2;
    float hh = prRectHeight(rect) / 2;
    PrVec2 u{toSurface.a * hw, toSurface.b * hw};
    PrVec2 v{toSurface.c * hh, toSurface.d * hh};
    float det = u.x * v.y - v.x * u.y;
    if (!(prF32Abs(det) > 0) || !(hw > 0) || !(hh > 0))
        return PrRect{};
    const float p[2] = {prF32Abs(v.y / det), prF32Abs(u.y / det)};
    const float q[2] = {prF32Abs(v.x / det), prF32Abs(u.x / det)};
    auto fits = [&](float a, float b) {
        return a >= 0 && b >= 0 && p[0] * a + q[0] * b <= 1.0001f && p[1] * a + q[1] * b <= 1.0001f;
    };
    float bestA = 0;
    float bestB = 0;
    auto consider = [&](float a, float b) {
        if (fits(a, b) && a * b > bestA * bestB) {
            bestA = a;
            bestB = b;
        }
    };
    for (uint32_t k = 0; k < 2; ++k) {
        if (p[k] > 0 && q[k] > 0)
            consider(1 / (2 * p[k]), 1 / (2 * q[k]));
    }
    float both = p[0] * q[1] - p[1] * q[0];
    if (prF32Abs(both) > 0)
        consider((q[1] - q[0]) / both, (p[0] - p[1]) / both);
    if (!(bestA > 0 && bestB > 0) || !prF32IsFinite(bestA) || !prF32IsFinite(bestB))
        return PrRect{};
    return PrRect{c.x - bestA, c.y - bestB, c.x + bestA, c.y + bestB};
}

PrRect drawPlanCornerRectInterior(const PrDrawPlanCornerRect& shape) {
    const PrDrawPlanCornerRect& s = shape;
    float dx[4];
    float dy[4];
    for (uint32_t i = 0; i < 4; ++i) {
        PrVec2 r = s.radii[i];
        bool round = r.x > 0 && r.y > 0;
        float f = round ? cornerInset(s.shapes[i]) : 0;
        dx[i] = round ? r.x * f : 0;
        dy[i] = round ? r.y * f : 0;
    }
    const PrRect& r = s.rect;
    return PrRect{
        r.left + prF32Max(dx[PrRectCorner_TopLeft], dx[PrRectCorner_BottomLeft]),
        r.top + prF32Max(dy[PrRectCorner_TopLeft], dy[PrRectCorner_TopRight]),
        r.right - prF32Max(dx[PrRectCorner_TopRight], dx[PrRectCorner_BottomRight]),
        r.bottom - prF32Max(dy[PrRectCorner_BottomRight], dy[PrRectCorner_BottomLeft]),
    };
}

PrDrawPlanCornerRect drawPlanCornerRect(const PrCornerRect& shape) {
    PrCornerRect fitted = prCornerRectFit(shape);
    PrDrawPlanCornerRect out{.rect = shape.rect};
    for (uint32_t i = 0; i < 4; ++i) {
        const PrCorner& corner = fitted.corners[i];
        bool square = prCornerIsSquare(corner);
        out.radii[i] = square ? PrVec2{0, 0} : corner.radii;
        out.shapes[i] = square ? 1 : corner.shape;
    }
    return out;
}

// ---------------------------------------------------------------------------------------------------------------------
// Gradients

bool drawGeometryCornerRect(const PrDrawGeometry* geometry, PrCornerRect* out) {
    const PrDrawGeometry& g = *geometry;
    switch (g.kind) {
        case PrDrawGeometryKind_Rect:
            *out = PrCornerRect{.rect = g.rect};
            return true;
        case PrDrawGeometryKind_CornerRect:
            *out = g.cornerRect;
            return true;
        case PrDrawGeometryKind_Ellipse: {
            PrVec2 c = g.ellipse.center;
            PrVec2 r = g.ellipse.radii;
            PrCorner round = prCornerRound(r);
            *out = PrCornerRect{PrRect{c.x - r.x, c.y - r.y, c.x + r.x, c.y + r.y}, {round, round, round, round}};
            return true;
        }
        default:
            return false;
    }
}

bool drawStrokeAsDrawn(const PrDrawStroke* stroke, PrAffine2 toTarget, bool aliased, PrDrawStroke* out, float* fade) {
    *fade = 1;
    if (!(stroke->shape.width > 0))
        return false;
    float scale = prAffine2MaxScale(toTarget);
    if (!(scale > 0) || !prF32IsFinite(scale))
        return false;
    *out = *stroke;
    float pixels = stroke->shape.width * scale;
    if (!aliased && pixels < 1) {
        *fade = pixels;
        out->shape.width /= pixels;
    }
    return true;
}

void drawStrokeLower(const PrPath* path, const PrDrawStroke* stroke, PrAffine2 transform, float tolerance,
        PrPathPolyline* out) {
    if (!(stroke->shape.width > 0))
        return;
    if (stroke->align == PrDrawStrokeAlign_Center) {
        strokeInto(stroke, path, transform, tolerance, 1, out);
        return;
    }
    // The closed contours stroked at twice the width, cut to the inside or outside of their region, and the open
    // contours stroked centered.
    PrPath* closed = prPathCreate();
    PrPath* open = prPathCreate();
    splitContours(path, closed, open);
    PrPathPolyline doubled{};
    PrPathPolyline region{};
    strokeInto(stroke, closed, transform, tolerance, 2, &doubled);
    prPathFlatten(closed, transform, tolerance, PrPathFlattening_Inside, &region);
    bool inside = stroke->align == PrDrawStrokeAlign_Inside;
    PrPathPolylineOp op = inside ? PrPathPolylineOp_Intersect : PrPathPolylineOp_Difference;
    prPathPolylineCombine(&doubled, PrPathFillRule_NonZero, &region, PrPathFillRule_NonZero, op, out);
    strokeInto(stroke, open, transform, tolerance, 1, out);
    prPathPolylineReset(&doubled);
    prPathPolylineReset(&region);
    prPathDestroy(closed);
    prPathDestroy(open);
}

bool drawBrushFromTarget(const PrDrawBrush* brush, PrAffine2 transform, PrAffine2 target, PrRect bounds, PrAffine2* out) {
    PrAffine2 spaceToDevice = transform;
    switch (brush->space) {
        case PrDrawBrushSpace_ObjectBounds: {
            float width = prRectWidth(bounds);
            float height = prRectHeight(bounds);
            if (!(width > 0 && height > 0))
                return false;
            PrAffine2 unit = prAffine2Concat(prAffine2Scale(PrVec2{width, height}),
                prAffine2Translate(PrVec2{bounds.left, bounds.top}));
            spaceToDevice = prAffine2Concat(unit, transform);
            break;
        }
        case PrDrawBrushSpace_Target:
            spaceToDevice = target;
            break;
        default:
            break;
    }
    return prAffine2Invert(prAffine2Concat(brush->transform, spaceToDevice), out);
}

// ---------------------------------------------------------------------------------------------------------------------
// Shadows

bool drawShadowPlace(const PrDrawShadow* shadow, PrAffine2 toTarget, DrawShadowPlace* out) {
    const PrDrawShadow& s = *shadow;
    float scale = prAffine2MaxScale(toTarget);
    PrAffine2 placed = s.nonScaling ? prAffine2Concat(toTarget, prAffine2Translate(s.offset)) : toTarget;
    PrAffine2 fromPlaced{};
    if (!(scale > 0) || !prF32IsFinite(scale) || !prAffine2Invert(placed, &fromPlaced))
        return false;
    // The caster in the shadow's space, which differs from the caster's own space by a translation.
    PrCornerRect caster = prCornerRectFit(s.shape);
    caster.rect = prAffine2MapRect(prAffine2Concat(toTarget, fromPlaced), s.shape.rect);
    PrVec2 offset = s.nonScaling ? PrVec2{0, 0} : s.offset;
    PrCornerRect moved = prCornerRectFit(s.shape);
    moved.rect = prRectOffset(moved.rect, offset);
    float spread = s.kind == PrDrawShadowKind_Inner ? -s.spread : s.spread;
    const float by[PrRectSide_Count] = {prF32Abs(spread), prF32Abs(spread), prF32Abs(spread), prF32Abs(spread)};
    float sigma = prF32Max(s.sigma, 0);
    *out = DrawShadowPlace{
        .shape = spread >= 0 ? prCornerRectOutset(moved, by) : prCornerRectInset(moved, by),
        .caster = caster,
        .sigma = s.nonScaling ? sigma / scale : sigma,
        .toTarget = placed,
    };
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Decorations

uint32_t drawPatternPeriods(float periods) {
    float count = prF32Round(periods);
    return !(count >= 1) ? 1 : count > float(kPrDrawPatternMaxPeriods) ? kPrDrawPatternMaxPeriods : uint32_t(count);
}

uint32_t drawDecorationRects(const PrDrawDecoration* decoration, PrRect out[PR_NONNULL kDrawDecorationMaxRects]) {
    const PrDrawDecoration& d = *decoration;
    if (!(d.length > 0) || !(d.thickness > 0) || !prF32IsFinite(d.length) || !prF32IsFinite(d.thickness))
        return 0;
    // The decoration's center line runs through its origin. A double decoration's two lines are a thickness above and
    // below it.
    float half = d.thickness / 2;
    float left = d.origin.x;
    float right = d.origin.x + d.length;
    float y = d.origin.y;
    switch (d.style) {
        case PrDrawDecorationStyle_Solid:
            out[0] = PrRect{left, y - half, right, y + half};
            return 1;
        case PrDrawDecorationStyle_Double:
            out[0] = PrRect{left, y - d.thickness - half, right, y - d.thickness + half};
            out[1] = PrRect{left, y + d.thickness - half, right, y + d.thickness + half};
            return 2;
        default:
            return 0;
    }
}

bool drawDecorationRectsApart(PrAffine2 toSurface, const PrRect* rects, uint32_t count) {
    PR_ASSERT(count <= kDrawDecorationMaxRects);
    const bool aligned = prAffine2IsAxisAligned(toSurface);
    PrIRect boxes[kDrawDecorationMaxRects];
    bool whole[kDrawDecorationMaxRects];
    for (uint32_t i = 0; i < count; ++i) {
        PrRect device = prAffine2MapRect(toSurface, rects[i]);
        boxes[i] = prIRectRoundOut(device);
        whole[i] = aligned && prRectIsOnPixels(device);
    }
    for (uint32_t i = 0; i < count; ++i) {
        for (uint32_t j = i + 1; j < count; ++j) {
            if (!(whole[i] && whole[j]) && prIRectOverlaps(boxes[i], boxes[j]))
                return false;
        }
    }
    return true;
}

void drawDecorationOutline(const PrDrawDecoration* decoration, float tolerance, PrPathPolyline* out) {
    const PrDrawDecoration& d = *decoration;
    if (!(d.length > 0) || !(d.thickness > 0) || !prF32IsFinite(d.length) || !prF32IsFinite(d.thickness) || !(tolerance > 0))
        return;
    float half = d.thickness / 2;
    float left = d.origin.x;
    float right = d.origin.x + d.length;
    float y = d.origin.y;
    auto addRect = [&](PrRect r) {
        prPathPolylineMoveTo(out, PrVec2{r.left, r.top});
        prPathPolylineLineTo(out, PrVec2{r.right, r.top});
        prPathPolylineLineTo(out, PrVec2{r.right, r.bottom});
        prPathPolylineLineTo(out, PrVec2{r.left, r.bottom});
        prPathPolylineClose(out);
    };
    switch (d.style) {
        case PrDrawDecorationStyle_Solid:
        case PrDrawDecorationStyle_Double: {
            PrRect rects[kDrawDecorationMaxRects];
            uint32_t count = drawDecorationRects(decoration, rects);
            for (uint32_t i = 0; i < count; ++i)
                addRect(rects[i]);
            return;
        }
        case PrDrawDecorationStyle_Dotted: {
            uint32_t n = drawPatternPeriods(d.length / (2 * d.thickness));
            float period = d.length / float(n);
            PrPath* dots = prPathCreate();
            for (uint32_t i = 0; i < n; ++i) {
                PrVec2 center{left + period * (float(i) + 0.5f), y};
                prPathEllipticArcTo(dots, center, PrVec2{half, half}, 0, 0, 2 * kPrF32Pi);
                prPathClose(dots);
            }
            prPathFlatten(dots, prAffine2Identity(), tolerance, PrPathFlattening_Balanced, out);
            prPathDestroy(dots);
            return;
        }
        case PrDrawDecorationStyle_Dashed: {
            uint32_t n = drawPatternPeriods(d.length / (5 * d.thickness));
            float period = d.length / float(n);
            for (uint32_t i = 0; i < n; ++i) {
                float x = left + period * float(i);
                addRect(PrRect{x, y - half, x + period * 3 / 5, y + half});
            }
            return;
        }
        case PrDrawDecorationStyle_Wavy: {
            if (!(d.wavelength > 0) || !prF32IsFinite(d.wavelength) || !prF32IsFinite(d.amplitude)) {
                addRect(PrRect{left, y - half, right, y + half});
                return;
            }
            // The centerline is made of lines whose chords stay within the tolerance of the sine. Their spacing comes
            // from the sine's greatest curvature: a chord over dx lies at most A k^2 dx^2 / 8 from the sine. A wave
            // with more periods than kPrDrawPatternMaxPeriods has its wavelength stretched to fit that many periods,
            // and it has at most kWaveMaxLines lines.
            float wavelength = prF32Max(d.wavelength, d.length / float(kPrDrawPatternMaxPeriods));
            float k = 2 * kPrF32Pi / wavelength;
            float bend = prF32Abs(d.amplitude) * k * k;
            float dx = bend > 0 ? prF32Sqrt(8 * tolerance / bend) : d.length;
            float count = prF32Ceil(d.length / dx);
            uint32_t lines = !(count >= 1) ? 1 : count > float(kWaveMaxLines) ? kWaveMaxLines : uint32_t(count);
            PrPath* wave = prPathCreate();
            for (uint32_t i = 0; i <= lines; ++i) {
                float x = d.length * float(i) / float(lines);
                PrVec2 p{left + x, y + d.amplitude * prF32Sin(k * (x + d.phase))};
                if (i == 0)
                    prPathMoveTo(wave, p);
                else
                    prPathLineTo(wave, p);
            }
            PrPathStroke stroke = prPathStrokeDefault();
            stroke.width = d.thickness;
            stroke.join = PrPathJoin_Round;
            prPathStrokeOutline(wave, &stroke, tolerance, out);
            prPathDestroy(wave);
            return;
        }
        default:
            return;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Images

bool drawNineSliceMap(const PrDrawNineSlice* slices, PrRect source, PrRect destination, DrawNineSliceMap* out) {
    const PrDrawNineSlice& n = *slices;
    float imageWidth = prRectWidth(source);
    float imageHeight = prRectHeight(source);
    float dw = prRectWidth(destination);
    float dh = prRectHeight(destination);
    if (!(imageWidth > 0 && imageHeight > 0 && dw > 0 && dh > 0))
        return false;
    float st = prF32Clamp(n.slices[PrRectSide_Top], 0, imageHeight);
    float sr = prF32Clamp(n.slices[PrRectSide_Right], 0, imageWidth);
    float sb = prF32Clamp(n.slices[PrRectSide_Bottom], 0, imageHeight);
    float sl = prF32Clamp(n.slices[PrRectSide_Left], 0, imageWidth);
    float wt = prF32Max(n.widths[PrRectSide_Top], 0);
    float wr = prF32Max(n.widths[PrRectSide_Right], 0);
    float wb = prF32Max(n.widths[PrRectSide_Bottom], 0);
    float wl = prF32Max(n.widths[PrRectSide_Left], 0);
    float factor = 1;
    if (wl + wr > dw)
        factor = prF32Min(factor, dw / (wl + wr));
    if (wt + wb > dh)
        factor = prF32Min(factor, dh / (wt + wb));
    wt *= factor;
    wr *= factor;
    wb *= factor;
    wl *= factor;
    DrawNineSliceMap m{
        .destinationX = {destination.left, destination.left + wl, destination.right - wr, destination.right},
        .destinationY = {destination.top, destination.top + wt, destination.bottom - wb, destination.bottom},
        .sourceX = {source.left, source.left + sl, source.left + prF32Max(imageWidth - sr, sl), source.right},
        .sourceY = {source.top, source.top + st, source.top + prF32Max(imageHeight - sb, st), source.bottom},
    };
    // The middle parts tile with copies scaled as the edges across them: the top and bottom edges' rows, the left and
    // right edges' columns, and the center as the top (or bottom) edge across and the left (or right) edge down.
    float middleWidth = m.sourceX[2] - m.sourceX[1];
    float middleHeight = m.sourceY[2] - m.sourceY[1];
    float topRow = st > 0 ? wt / st : 1;
    float bottomRow = sb > 0 ? wb / sb : 1;
    float leftColumn = sl > 0 ? wl / sl : 1;
    float rightColumn = sr > 0 ? wr / sr : 1;
    float across = st > 0 ? wt / st : sb > 0 ? wb / sb : 1;
    float down = sl > 0 ? wl / sl : sr > 0 ? wr / sr : 1;
    const float rows[3] = {topRow, across, bottomRow};
    const float columns[3] = {leftColumn, down, rightColumn};
    float x1 = m.destinationX[1];
    float y1 = m.destinationY[1];
    float middleX = m.destinationX[2] - x1;
    float middleY = m.destinationY[2] - y1;
    for (uint32_t i = 0; i < 3; ++i) {
        m.tilesX[i] = tilesOf(n.horizontal, x1, middleX, middleWidth * rows[i]);
        m.tilesY[i] = tilesOf(n.vertical, y1, middleY, middleHeight * columns[i]);
    }
    *out = m;
    return true;
}

uint32_t drawNineSlicePieces(const DrawNineSliceMap& map, PrRect area, PrDrawImageRect* PR_NULLABLE out,
        uint32_t capacity) {
    const DrawNineSliceMap& n = map;
    // The copies along an axis of a part that meet `low` to `high`: `count` of them from the part's `first`th, each cut
    // to the part. They are counted, not walked, so that counting costs the same whatever the number of copies, which a
    // page controls.
    struct Spans {
        double first;
        uint64_t count;
        float d0;
        float d1;
        float s0;
        float s1;
        DrawSliceTiles tiles;
        bool tiled;

        void span(uint64_t k, float* from, float* to, float* source0, float* source1) const {
            *from = d0;
            *to = d1;
            *source0 = s0;
            *source1 = s1;
            if (!tiled)
                return;
            float at = tiles.start + float(first + double(k)) * tiles.period;
            float scale = (s1 - s0) / tiles.copy;
            *from = prF32Max(at, d0);
            *to = prF32Min(at + tiles.copy, d1);
            *source0 = s0 + (*from - at) * scale;
            *source1 = s0 + (*to - at) * scale;
        }
    };
    auto spans = [](const float* d, const float* s, const DrawSliceTiles& tiles, uint32_t part, float low, float high) {
        Spans o{.d0 = d[part], .d1 = d[part + 1], .s0 = s[part], .s1 = s[part + 1], .tiles = tiles};
        double lo = prF64Max(double(d[part]), double(low));
        double hi = prF64Min(double(d[part + 1]), double(high));
        if (!(s[part + 1] > s[part]) || !(hi > lo))
            return o;
        if (part != 1 || tiles.period == 0) {
            o.count = 1;
            return o;
        }
        if (!(tiles.copy > 0) || !(tiles.period > 0))
            return o;
        o.tiled = true;
        // Copies' places in floats, as Spans::span places them.
        auto at = [&](double k) { return double(tiles.start + float(k) * tiles.period); };
        double period = double(tiles.period);
        double first = prF64Floor((lo - double(tiles.start)) / period);
        if (at(first) + double(tiles.copy) <= lo)
            first += 1;
        double last = prF64Ceil((hi - double(tiles.start)) / period) - 1;
        if (at(last) >= hi)
            last -= 1;
        o.first = first;
        o.count = last >= first ? uint64_t(prF64Min(last - first + 1, 1e18)) : 0;
        return o;
    };
    constexpr uint64_t kMost = 0xffffffffu;
    auto least = [](uint64_t a, uint64_t b) { return a < b ? a : b; };
    uint64_t count = 0;
    uint32_t written = 0;
    for (uint32_t row = 0; row < 3; ++row) {
        for (uint32_t column = 0; column < 3; ++column) {
            Spans xs = spans(n.destinationX, n.sourceX, n.tilesX[row], column, area.left, area.right);
            Spans ys = spans(n.destinationY, n.sourceY, n.tilesY[column], row, area.top, area.bottom);
            count += least(least(xs.count, kMost) * least(ys.count, kMost), kMost);
            for (uint64_t j = 0; out != nullptr && j < ys.count && written < capacity; ++j) {
                for (uint64_t i = 0; i < xs.count && written < capacity; ++i) {
                    PrDrawImageRect& piece = out[written++];
                    xs.span(i, &piece.destination.left, &piece.destination.right, &piece.source.left,
                        &piece.source.right);
                    ys.span(j, &piece.destination.top, &piece.destination.bottom, &piece.source.top,
                        &piece.source.bottom);
                }
            }
        }
    }
    return uint32_t(least(count, kMost));
}

} // namespace pr_impl

using namespace pr_impl;

// ---------------------------------------------------------------------------------------------------------------------
// Geometry and strokes

void prDrawGeometryToPath(const PrDrawGeometry* geometry, PrPath* out) {
    const PrDrawGeometry& g = *geometry;
    switch (g.kind) {
        case PrDrawGeometryKind_Rect:
            if (prRectIsEmpty(g.rect)) {
                PrVec2 sides[4] = {
                    {g.rect.left, g.rect.top},
                    {g.rect.right, g.rect.top},
                    {g.rect.right, g.rect.bottom},
                    {g.rect.left, g.rect.bottom},
                };
                addPolyline(out, sides, 4, true);
            } else {
                prPathAddRect(out, g.rect);
            }
            break;
        case PrDrawGeometryKind_CornerRect:
            prPathAddCornerRect(out, g.cornerRect);
            break;
        case PrDrawGeometryKind_Ellipse:
            prPathAddEllipse(out, g.ellipse.center, g.ellipse.radii, 0);
            break;
        case PrDrawGeometryKind_Line:
            prPathMoveTo(out, g.line.start);
            prPathLineTo(out, g.line.end);
            break;
        case PrDrawGeometryKind_Polyline: {
            const PrPathPolyline& polyline = *g.polyline;
            for (uint32_t i = 0; i < polyline.contourCount; ++i) {
                uint32_t start = polyline.contours[i];
                uint32_t end = prPathPolylineContourEnd(&polyline, i);
                if (end > start)
                    addPolyline(out, polyline.points + start, end - start, prPathPolylineContourIsClosed(&polyline, i));
            }
            break;
        }
        case PrDrawGeometryKind_Path:
            prPathAddPath(out, g.path, prAffine2Identity());
            break;
        default:
            break;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Brushes

bool prDrawGradientParameter(const PrDrawBrush* brush, PrVec2 point, float* t) {
    switch (brush->kind) {
        case PrDrawBrushKind_Linear: {
            PrVec2 d = brush->linear.end - brush->linear.start;
            float length = prVec2Dot(d, d);
            if (!(length > 0))
                return false;
            *t = prVec2Dot(point - brush->linear.start, d) / length;
            return true;
        }
        case PrDrawBrushKind_Radial: {
            float root = Radial(*brush).at(point);
            *t = root;
            return !prF32IsNan(root);
        }
        case PrDrawBrushKind_Conic: {
            PrVec2 d = point - brush->conic.center;
            float turn = (prF32Atan2(d.y, d.x) - brush->conic.angle) / (2 * kPrF32Pi);
            *t = turn - prF32Floor(turn);
            return true;
        }
        case PrDrawBrushKind_Diamond: {
            PrVec2 r = brush->diamond.radii;
            if (!(r.x > 0 && r.y > 0))
                return false;
            PrVec2 d = point - brush->diamond.center;
            *t = prF32Abs(d.x) / r.x + prF32Abs(d.y) / r.y;
            return true;
        }
        default:
            return false;
    }
}

void prDrawGradientParameters(const PrDrawBrush* brush, PrVec2 start, PrVec2 step, uint32_t count, float* out) {
    switch (brush->kind) {
        case PrDrawBrushKind_Linear: {
            // The parameter moves by a constant step.
            PrVec2 d = brush->linear.end - brush->linear.start;
            float length = prVec2Dot(d, d);
            float t0 = length > 0 ? prVec2Dot(start - brush->linear.start, d) / length : kPrF32Nan;
            float dt = length > 0 ? prVec2Dot(step, d) / length : 0;
            for (uint32_t i = 0; i < count; ++i)
                out[i] = t0 + dt * float(i);
            break;
        }
        case PrDrawBrushKind_Radial: {
            const Radial radial(*brush);
            for (uint32_t i = 0; i < count; ++i)
                out[i] = radial.at(PrVec2{start.x + step.x * float(i), start.y + step.y * float(i)});
            break;
        }
        default:
            for (uint32_t i = 0; i < count; ++i) {
                float t = 0;
                PrVec2 p{start.x + step.x * float(i), start.y + step.y * float(i)};
                out[i] = prDrawGradientParameter(brush, p, &t) ? t : kPrF32Nan;
            }
            break;
    }
    // As prDrawGradientExtend, a loop for each extend, which keeps NaN.
    switch (brush->extend) {
        case PrDrawExtend_None:
            for (uint32_t i = 0; i < count; ++i)
                out[i] = out[i] >= 0 && out[i] <= 1 ? out[i] : kPrF32Nan;
            break;
        case PrDrawExtend_Repeat:
        case PrDrawExtend_Reflect:
            for (uint32_t i = 0; i < count; ++i) {
                float t = out[i];
                if (!prF32IsNan(t))
                    prDrawGradientExtend(brush->extend, &t);
                out[i] = t;
            }
            break;
        default:
            for (uint32_t i = 0; i < count; ++i)
                out[i] = out[i] < -1 ? -1 : out[i] > 2 ? 2 : out[i];
            break;
    }
}

bool prDrawGradientExtend(PrDrawExtend extend, float* t) {
    float v = *t;
    if (extend == PrDrawExtend_None && !(v >= 0 && v <= 1))
        return false;
    // Pad keeps which end a point lies past: below 0 or above 1.
    const bool pad = extend != PrDrawExtend_Repeat && extend != PrDrawExtend_Reflect;
    if (!prF32IsFinite(v)) {
        *t = prF32IsNan(v) ? 0 : v > 0 ? (pad ? 2 : 1) : (pad ? -1 : 0);
        return true;
    }
    switch (extend) {
        case PrDrawExtend_Repeat:
            *t = v - prF32Floor(v);
            break;
        case PrDrawExtend_Reflect: {
            float m = v - 2 * prF32Floor(v / 2);
            *t = m > 1 ? 2 - m : m;
            break;
        }
        default:
            *t = prF32Clamp(v, -1, 2);
            break;
    }
    return true;
}

uint32_t prDrawGradientRampMaxPieces(uint32_t stopCount) {
    return stopCount + 3;
}

uint32_t prDrawGradientRampMaxColors(uint32_t stopCount, uint32_t resolution) {
    // The pieces between 0 and 1 span at most 1, and each piece has up to two colors besides its steps.
    return resolution + 2 * prDrawGradientRampMaxPieces(stopCount);
}

uint32_t prDrawGradientRamp(const PrDrawBrush* brush, PrColor color, PrColorSpace space, uint32_t resolution,
        PrDrawRampPiece* pieces, PrColor* colors) {
    Ramp ramp{};
    prepareRamp(brush, ramp);
    const SpaceStop transparent{};
    const float alphaOf = prF32Clamp(color.a, 0, 1);
    uint32_t pieceCount = 0;
    uint32_t colorCount = 0;
    eachSpan(ramp, space, [&](const RampSpan& span) {
        uint32_t count = 1;
        if (!span.flat) {
            float steps = prF32Ceil(float(resolution) * (span.end - span.start));
            count = span.linear || steps < 1 ? 2 : uint32_t(steps) + 1;
        }
        pieces[pieceCount++] = PrDrawRampPiece{.start = span.start, .end = span.end, .first = colorCount, .count = count};
        const SpaceStop& a = ramp.stops.count != 0 ? ramp.stops.data[span.a] : transparent;
        const SpaceStop& b = ramp.stops.count != 0 ? ramp.stops.data[span.b] : transparent;
        for (uint32_t k = 0; k < count; ++k) {
            // The last color is at the piece's end exactly.
            float t = span.start;
            if (k + 1 == count && k != 0)
                t = span.end;
            else if (k != 0)
                t += (span.end - span.start) * float(k) / float(count - 1);
            float f = span.a == span.b ? 0 : prF32Clamp((t - a.offset) / (b.offset - a.offset), 0, 1);
            double channels[3];
            double alpha = 0;
            mixStops(ramp, a, b, f, channels, &alpha);
            if (alpha > 0 && !ramp.straight) {
                for (uint32_t c = 0; c < 3; ++c) {
                    if (c != ramp.hue)
                        channels[c] /= alpha;
                }
            }
            prColorConvert(ramp.space, space, channels, channels);
            float alphaOut = float(alpha) * alphaOf;
            colors[colorCount++] = PrColor{
                float(channels[0]) * color.r * alphaOut,
                float(channels[1]) * color.g * alphaOut,
                float(channels[2]) * color.b * alphaOut, alphaOut,
            };
        }
    });
    ramp.stops.reset();
    return pieceCount;
}

uint32_t prDrawRampPieceAt(const PrDrawRampPiece* pieces, uint32_t count, float t, uint32_t hint) {
    // The first piece that `t` does not lie past. The last piece ends at 2, past every parameter.
    uint32_t low = hint < count && pieces[hint].start <= t ? hint : 0;
    uint32_t high = count - 1;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2;
        if (t > pieces[middle].end || (t == pieces[middle].end && t < 1))
            low = middle + 1;
        else
            high = middle;
    }
    return low;
}

PrColor prDrawRampColor(const PrDrawRampPiece* piece, const PrColor* colors, float t) {
    const PrColor* c = colors + piece->first;
    if (piece->count == 1)
        return c[0];
    float x = (t - piece->start) / (piece->end - piece->start) * float(piece->count - 1);
    float i = prF32Clamp(prF32Floor(x), 0, float(piece->count - 2));
    float f = prF32Clamp(x - i, 0, 1);
    const PrColor& a = c[uint32_t(i)];
    const PrColor& b = c[uint32_t(i) + 1];
    return PrColor{a.r + (b.r - a.r) * f, a.g + (b.g - a.g) * f, a.b + (b.b - a.b) * f, a.a + (b.a - a.a) * f};
}

uint32_t prDrawGradientStopsMax(uint32_t stopCount, uint32_t resolution) {
    // Each piece's colors, and the steps of a piece of two colors whose alpha varies, each with its end.
    return prDrawGradientRampMaxColors(stopCount, resolution) + prDrawGradientRampMaxPieces(stopCount) * (kAlphaSteps + 1);
}

uint32_t prDrawGradientStops(const PrDrawBrush* brush, PrColor color, PrDrawAlpha alpha, uint32_t resolution,
        PrDrawGradientStop* out) {
    RawArray<PrDrawRampPiece> pieces;
    RawArray<PrColor> colors;
    pieces.resize(prDrawGradientRampMaxPieces(brush->stopCount));
    colors.resize(prDrawGradientRampMaxColors(brush->stopCount, resolution));
    uint32_t pieceCount = prDrawGradientRamp(brush, color, PrColorSpace_Srgb, resolution, pieces.data, colors.data);
    uint32_t count = 0;
    auto add = [&](float offset, PrColor premultiplied) {
        PrColor c = premultiplied;
        c.a = prF32Clamp(c.a, 0, 1);
        float scale = c.a > 0 ? 1 / c.a : 0;
        PrDrawGradientStop stop{prF32Clamp(offset, 0, 1), PrColor{c.r * scale, c.g * scale, c.b * scale, c.a}};
        // A stop that repeats the last one adds nothing, and of three stops at one offset the middle one shows nowhere.
        if (count != 0 && out[count - 1].offset == stop.offset &&
                prMemEquals(&out[count - 1].color, &stop.color, sizeof(PrColor)))
            return;
        if (count >= 2 && out[count - 1].offset == stop.offset && out[count - 2].offset == stop.offset)
            --count;
        out[count++] = stop;
    };
    for (uint32_t i = 0; i < pieceCount; ++i) {
        const PrDrawRampPiece& piece = pieces.data[i];
        float start = prF32Max(piece.start, 0);
        float end = prF32Min(piece.end, 1);
        if (start > end || (start == end && (piece.end <= 0 || piece.start >= 1)))
            continue;
        const PrColor* c = colors.data + piece.first;
        uint32_t steps = piece.count > 1 ? piece.count - 1 : 1;
        if (alpha == PrDrawAlpha_Straight && piece.count == 2 && c[0].a != c[1].a)
            steps = kAlphaSteps;
        for (uint32_t k = 0; k <= steps; ++k) {
            float t = start + (end - start) * float(k) / float(steps);
            add(t, prDrawRampColor(&piece, colors.data, t));
        }
    }
    if (count == 0)
        add(0, PrColor{0, 0, 0, 0});
    pieces.reset();
    colors.reset();
    return count;
}

// ---------------------------------------------------------------------------------------------------------------------
// Borders

float prDrawHalfPlaneArea(float distance, PrVec2 gradient) {
    // The pixel's half-diagonals along the line's normal: the gradient's components u >= v, measured as the distance
    // is, so that nothing is normalized. The area is linear in the distance while the line crosses both sides of the
    // pixel that run along the major axis, and quadratic where it cuts off a corner. A pixel that the line misses,
    // which is most of them, costs two comparisons.
    float u = prF32Max(prF32Abs(gradient.x), prF32Abs(gradient.y));
    float v = prF32Min(prF32Abs(gradient.x), prF32Abs(gradient.y));
    float reach = (u + v) / 2;
    float m = prF32Abs(distance);
    if (!(m < reach))
        return distance > 0 ? 1.0f : 0.0f;
    if (m <= (u - v) / 2)
        return 0.5f + distance / u;
    float t = reach - m;
    float corner = t * t / (2 * u * v);
    return distance > 0 ? 1 - corner : corner;
}
