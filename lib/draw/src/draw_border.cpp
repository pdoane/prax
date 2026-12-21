// Borders: one analysis of a border, and what each consumer reads of it.
//
// A border's contours are the outer shape inset by fractions of each side's width. If sides differ, each side's bands
// are polygons that pair points of an outer contour with points of an inner one. A band starts at the point where the
// line between the corners of the outer and inner rectangles crosses one corner's curve. It ends at the point where the
// next such line crosses the next corner's curve. Neighboring sides therefore share their dividing edges, and the
// region between two such lines is the side's wedge, which is convex.
//
// Dashes and dots lie along the side's contour at one half, between the points where the dividing lines cross it: a
// dash is that contour stroked, and a dot a disc as wide as the side. Each is cut to the side's wedge where it meets a
// corner, and a dash along a corner's curve that a stroke does not band exactly to the border's ring, so every piece is
// one outline, which needs no cut where it draws.

#include "draw/src/draw_border.h"

#include "pr/float.h"
#include "pr/mem.h"
#include "pr/path_stroke.h"
#include "pr/raw_array.h"
#include "pr/vec.h"

#include "draw/src/draw_lower.h"

namespace pr_impl {

namespace {

// The number of bisection steps used to find the point where a line crosses a corner's curve.
constexpr uint32_t kCrossingSteps = 32;

// How a band paints its side's color.
enum {
    BandPaint_Plain,            // the color itself
    BandPaint_Light,            // in the light tone (painted)
    BandPaint_Dark,             // in the dark tone
};
typedef uint8_t BandPaint;

// A band of a side that a style paints between two contours, and how it paints the side's color.
struct Band {
    float from;
    float to;
    BandPaint paint;
};

// The tones in which groove, ridge, inset and outset bands paint a side's color, to give the illusion of depth: light
// falls from the top left, so a band that faces it is light and a band that faces away is dark. The dark tone scales
// the color's channels by kDrawBorderShade. The light tone is the color itself if its largest channel is at least
// kDrawBorderLightMin. A darker color has each channel raised by the same amount, so that its largest channel is
// kDrawBorderLightMin. Mid and light colors therefore keep their own color as the lit band, and the largest channels of
// the two tones differ by at least 0.225 for every color, black included. Channels are encoded, and alpha is kept.
PrColor painted(PrColor color, BandPaint paint) {
    switch (paint) {
        case BandPaint_Dark:
            return PrColor{color.r * kDrawBorderShade, color.g * kDrawBorderShade, color.b * kDrawBorderShade, color.a};
        case BandPaint_Light: {
            float raise = kDrawBorderLightMin - prF32Max(color.r, prF32Max(color.g, color.b));
            if (!(raise > 0))
                return color;
            return PrColor{color.r + raise, color.g + raise, color.b + raise, color.a};
        }
        default:
            return color;
    }
}

uint32_t bandsOf(PrDrawBorderStyle style, uint32_t side, Band out[kPrDrawBorderMaxBands]) {
    // The light falls from the top left, so a side's band is dark where the style sinks it away from the light.
    bool topLeft = side == PrRectSide_Top || side == PrRectSide_Left;
    BandPaint sunk = topLeft ? BandPaint_Dark : BandPaint_Light;
    BandPaint raised = topLeft ? BandPaint_Light : BandPaint_Dark;
    switch (style) {
        case PrDrawBorderStyle_Double:
            out[0] = Band{0, 1.0f / 3, BandPaint_Plain};
            out[1] = Band{2.0f / 3, 1, BandPaint_Plain};
            return 2;
        case PrDrawBorderStyle_Groove:
            out[0] = Band{0, 0.5f, sunk};
            out[1] = Band{0.5f, 1, raised};
            return 2;
        case PrDrawBorderStyle_Ridge:
            out[0] = Band{0, 0.5f, raised};
            out[1] = Band{0.5f, 1, sunk};
            return 2;
        case PrDrawBorderStyle_Inset:
            out[0] = Band{0, 1, sunk};
            return 1;
        case PrDrawBorderStyle_Outset:
            out[0] = Band{0, 1, raised};
            return 1;
        default:
            out[0] = Band{0, 1, BandPaint_Plain};
            return 1;
    }
}

// Returns the color that a side's brush multiplies: the side's color, or white at its brush's opacity.
PrColor colorOf(const PrDrawBorderSide& side) {
    return side.brush != nullptr ? PrColor{1, 1, 1, side.brush->opacity} : PrColor(side.color);
}

bool brushEquals(const PrDrawBrush* PR_NULLABLE a, const PrDrawBrush* PR_NULLABLE b) {
    if (a == b)
        return true;
    if (a == nullptr || b == nullptr)
        return false;
    // Compares the records without their stops, which are compared by value.
    PrDrawBrush x = *a;
    PrDrawBrush y = *b;
    x.stops = nullptr;
    y.stops = nullptr;
    return prMemEquals(&x, &y, sizeof(PrDrawBrush)) &&
        (a->stopCount == 0 || prMemEquals(a->stops, b->stops, sizeof(PrDrawColorStop) * a->stopCount));
}

bool paints(const PrDrawBorderSide& side) {
    return side.width > 0 && side.style != PrDrawBorderStyle_None && side.style != PrDrawBorderStyle_Hidden;
}

bool patterned(const PrDrawBorderSide& side) {
    return side.style == PrDrawBorderStyle_Dashed || side.style == PrDrawBorderStyle_Dotted;
}

// Returns the side whose style and paint every side shares, if the border is one area, or null. A border with a side
// that paints nothing is not one area, whatever that side's style: the area's outer and inner contours would meet along
// the side, and a side of no width draws as a side of no style does.
const PrDrawBorderSide* PR_NULLABLE uniformSide(const PrDrawBorder* border) {
    const PrDrawBorderSide* first = nullptr;
    for (const PrDrawBorderSide& side : border->sides) {
        if (!paints(side))
            return nullptr;
        if (first == nullptr) {
            if (side.style != PrDrawBorderStyle_Solid && side.style != PrDrawBorderStyle_Double)
                return nullptr;
            first = &side;
        } else if (side.style != first->style || !brushEquals(side.brush, first->brush) ||
                !prMemEquals(&side.color, &first->color, sizeof(PrColor16))) {
            return nullptr;
        }
    }
    return first;
}

// Returns true if two sides draw the same dots, so that one side can draw a corner's dot whole.
bool dotsEquals(const PrDrawBorderSide& a, const PrDrawBorderSide& b) {
    return a.style == PrDrawBorderStyle_Dotted && b.style == PrDrawBorderStyle_Dotted &&
        a.width == b.width && prMemEquals(&a.color, &b.color, sizeof(PrColor16)) && brushEquals(a.brush, b.brush);
}

uint32_t periodsOf(const PrDrawBorderSide& side, float length, float perWidth) {
    if (side.patternPeriods >= 1 && side.patternPeriods <= kPrDrawPatternMaxPeriods)
        return side.patternPeriods;
    return drawPatternPeriods(length / (perWidth * side.width));
}

float length(PrVec2 a) {
    return prF32Sqrt(a.x * a.x + a.y * a.y);
}

// Returns the point of the corner's curve at `t`, or the rectangle's corner for a corner without radii.
PrVec2 curvePoint(const PrCornerPlacement& p, float t) {
    if (!(p.radiusBefore > 0 && p.radiusAfter > 0))
        return p.point;
    return prCornerPlacementPoint(p, prCornerCurvePoint(p.shape, t));
}

bool curved(const PrCornerPlacement& p) {
    return p.radiusBefore > 0 && p.radiusAfter > 0;
}

// Returns the parameter at which the line from `from` toward `toward` crosses the corner's curve.
float crossing(const PrCornerPlacement& p, PrVec2 from, PrVec2 toward) {
    PrVec2 direction = toward - from;
    if (!curved(p) || length(direction) == 0)
        return 0.5f;
    auto side = [&](float t) { return prVec2Cross(direction, curvePoint(p, t) - from); };
    float low = 0;
    float high = 1;
    float lowSide = side(low);
    if ((lowSide > 0) == (side(high) > 0))
        return 0.5f;
    for (uint32_t i = 0; i < kCrossingSteps; ++i) {
        float middle = (low + high) / 2;
        if ((side(middle) > 0) == (lowSide > 0))
            low = middle;
        else
            high = middle;
    }
    return (low + high) / 2;
}

// Returns the number of lines that a span `span` of a corner's parameter needs to stay within the tolerance.
uint32_t curveSteps(const PrCornerPlacement& a, const PrCornerPlacement& b, float span, float tolerance) {
    float radius = prF32Max(prF32Max(a.radiusBefore, a.radiusAfter), prF32Max(b.radiusBefore, b.radiusAfter));
    if (!(radius > 0))
        return 1;
    float ratio = 1 - tolerance / radius;
    float step = ratio > 0 ? 2 * prF32Acos(ratio) : kPrF32Pi / 2;
    float sharpness = 1 + prF32Min(prF32Abs(a.shape) + prF32Abs(b.shape), 8);
    float steps = prF32Ceil(kPrF32Pi / 2 * span * sharpness / step);
    return steps < 1 ? 1 : steps > 256 ? 256 : uint32_t(steps);
}

// Keeps the part of the polygon where prVec2Dot(normal, p - at) >= 0, using `scratch`. A polygon that is not convex
// keeps its area, with edges of no area where the line divides it.
void clipPolygon(RawArray<PrVec2>& polygon, PrVec2 at, PrVec2 normal, RawArray<PrVec2>& scratch) {
    scratch.clear();
    for (uint32_t i = 0; i < polygon.count; ++i) {
        PrVec2 a = polygon.data[i];
        PrVec2 c = polygon.data[(i + 1) % polygon.count];
        float da = normal.x * (a.x - at.x) + normal.y * (a.y - at.y);
        float dc = normal.x * (c.x - at.x) + normal.y * (c.y - at.y);
        if (da >= 0)
            scratch.push(a);
        if ((da >= 0) != (dc >= 0))
            scratch.push(prVec2Lerp(a, c, da / (da - dc)));
    }
    polygon.clear();
    polygon.append(scratch.span());
}

// The state of lowering a border into pieces.
struct Lowering {
    const DrawBorderShape* shape;
    float tolerance;
    DrawBorderEmitFn emit;
    void* PR_NULLABLE context;
    PrPathPolyline piece;
    PrPathPolyline strokes;
    PrPathPolyline ring;
    PrPath* curve;
    RawArray<PrVec2> outer;         // a track's points along its outer contour, or a centerline's points
    RawArray<PrVec2> inner;         // a track's points along its inner contour
    RawArray<float> along;          // a centerline's arc length at each point
    RawArray<PrVec2> wedge;
    RawArray<PrVec2> polygon;
    RawArray<PrVec2> scratch;
};

const PrDrawBorder& borderOf(const Lowering& l) {
    return *l.shape->border;
}

PrVec2 outerCorner(const DrawBorderShape& s, uint32_t corner) {
    return prRectCornerPoint(s.fitted.rect, PrRectCorner(corner));
}

PrVec2 innerCorner(const DrawBorderShape& s, uint32_t corner) {
    return prRectCornerPoint(s.innerRect, PrRectCorner(corner));
}

// Pairs the two contours along a side, from the dividing line of the start corner to that of the end corner, into
// l.outer and l.inner.
void trackSide(Lowering& l, uint32_t side, const PrCornerRect& outer, const PrCornerRect& inner) {
    const DrawBorderShape& s = *l.shape;
    l.outer.clear();
    l.inner.clear();
    uint32_t corners[2] = {side, (side + 1) % 4};
    for (uint32_t k = 0; k < 2; ++k) {
        uint32_t corner = corners[k];
        PrCornerPlacement po = prCornerRectPlacement(outer, PrRectCorner(corner));
        PrCornerPlacement pi = prCornerRectPlacement(inner, PrRectCorner(corner));
        PrVec2 from = outerCorner(s, corner);
        PrVec2 toward = innerCorner(s, corner);
        float to = crossing(po, from, toward);
        float ti = crossing(pi, from, toward);
        // The start corner's part after its dividing line, and the end corner's part before it.
        float o0 = k == 0 ? to : 0;
        float o1 = k == 0 ? 1 : to;
        float i0 = k == 0 ? ti : 0;
        float i1 = k == 0 ? 1 : ti;
        uint32_t steps = curveSteps(po, pi, prF32Max(o1 - o0, i1 - i0), l.tolerance);
        for (uint32_t j = 0; j <= steps; ++j) {
            float u = float(j) / float(steps);
            l.outer.push(curvePoint(po, o0 + (o1 - o0) * u));
            l.inner.push(curvePoint(pi, i0 + (i1 - i0) * u));
        }
    }
}

// Appends the polygon of the track: outer points forward, then inner points back.
void addTrackPolygon(Lowering& l) {
    prPathPolylineMoveTo(&l.piece, l.outer.data[0]);
    for (uint32_t i = 1; i < l.outer.count; ++i)
        prPathPolylineLineTo(&l.piece, l.outer.data[i]);
    for (uint32_t k = l.inner.count; k > 0; --k)
        prPathPolylineLineTo(&l.piece, l.inner.data[k - 1]);
    prPathPolylineClose(&l.piece);
}

// Computes the side's wedge as a convex polygon into l.wedge. The wedge lies between the lines from its outer corners
// through its inner corners, and extends far past the border on the outside.
void wedgeOf(Lowering& l, uint32_t side) {
    const DrawBorderShape& s = *l.shape;
    RawArray<PrVec2>& out = l.wedge;
    out.clear();
    uint32_t c0 = side;
    uint32_t c1 = (side + 1) % 4;
    PrVec2 q0 = outerCorner(s, c0);
    PrVec2 q1 = outerCorner(s, c1);
    PrVec2 d0 = innerCorner(s, c0) - q0;
    PrVec2 d1 = innerCorner(s, c1) - q1;
    float far = prRectWidth(s.fitted.rect) + prRectHeight(s.fitted.rect);
    PrVec2 u0 = length(d0) > 0 ? d0 * (1 / length(d0)) : PrVec2{0, 0};
    PrVec2 u1 = length(d1) > 0 ? d1 * (1 / length(d1)) : PrVec2{0, 0};
    out.push(q0 - u0 * far);
    out.push(q1 - u1 * far);
    float denominator = prVec2Cross(u0, u1);
    float at = denominator != 0 ? prVec2Cross(q1 - q0, u1) / denominator : -1;
    if (at > 0) {
        out.push(q0 + u0 * at);
    } else {
        out.push(q1 + u1 * far);
        out.push(q0 + u0 * far);
    }
}

// Appends each contour of `in` cut to the side's wedge (l.wedge) to `out`.
void addWedged(Lowering& l, const PrPathPolyline& in, PrPathPolyline* out) {
    const RawArray<PrVec2>& w = l.wedge;
    // The wedge's winding decides which side of its edges lies inside.
    float area = 0;
    for (uint32_t i = 0; i < w.count; ++i)
        area += prVec2Cross(w.data[i], w.data[(i + 1) % w.count]);
    for (uint32_t c = 0; c < in.contourCount; ++c) {
        uint32_t start = in.contours[c];
        uint32_t end = prPathPolylineContourEnd(&in, c);
        l.polygon.clear();
        l.polygon.append(in.points + start, end - start);
        for (uint32_t i = 0; i < w.count && l.polygon.count >= 3; ++i) {
            PrVec2 d = w.data[(i + 1) % w.count] - w.data[i];
            clipPolygon(l.polygon, w.data[i], area > 0 ? PrVec2{-d.y, d.x} : PrVec2{d.y, -d.x}, l.scratch);
        }
        if (l.polygon.count < 3)
            continue;
        prPathPolylineMoveTo(out, l.polygon.data[0]);
        for (uint32_t i = 1; i < l.polygon.count; ++i)
            prPathPolylineLineTo(out, l.polygon.data[i]);
        prPathPolylineClose(out);
    }
}

void addContour(Lowering& l, const PrCornerRect& c, PrPathPolyline* out) {
    prPathClear(l.curve);
    prPathAddCornerRect(l.curve, c);
    prPathFlatten(l.curve, prAffine2Identity(), l.tolerance, PrPathFlattening_Balanced, out);
}

void emitPiece(Lowering& l, uint32_t side, PrColor color, PrPathFillRule rule) {
    if (l.piece.pointCount == 0)
        return;
    DrawBorderPiece piece{.side = PrRectSide(side), .rule = rule, .color = color};
    l.emit(l.context, &piece, &l.piece);
}

// Pushes the point to the centerline, unless it repeats the last one.
void pushCenter(Lowering& l, PrVec2 point) {
    if (l.outer.count != 0 && !(length(point - l.outer.last()) > 0))
        return;
    l.along.push(l.outer.count != 0 ? l.along.last() + length(point - l.outer.last()) : 0);
    l.outer.push(point);
}

// Pushes the points of the corner's curve from `t0` to `t1` to the centerline.
void pushCurve(Lowering& l, const PrCornerPlacement& p, float t0, float t1) {
    uint32_t steps = curveSteps(p, p, prF32Abs(t1 - t0), l.tolerance);
    for (uint32_t j = 0; j <= steps; ++j)
        pushCenter(l, curvePoint(p, t0 + (t1 - t0) * float(j) / float(steps)));
}

// Returns true if a stroke of a side's width along the corner's curve at one half covers the border's band there: the
// corner is a circle's quarter at least as wide as the sides that meet at it, which are as wide as each other, so its
// contours share their center.
bool bandAlongCurve(const DrawBorderShape& s, uint32_t corner) {
    const PrCorner& c = s.fitted.corners[corner];
    float before = s.widths[(corner + 3) % 4];
    float after = s.widths[corner];
    return c.shape == 1 && c.radii.x == c.radii.y && before == after && c.radii.x >= after;
}

// Where a side's centerline runs: the arc lengths where the corners' dividing lines cross it, and the part where a
// stroke of the side's width covers its band: between its corners' curves, or past a corner whose band a stroke along
// its curve covers (bandAlongCurve). A square corner runs the side straight on past it.
struct Centerline {
    float start;
    float end;
    float bandFrom;
    float bandTo;
};

// Writes the side's contour at one half to l.outer, with its arc lengths to l.along: the start corner's curve and the
// end corner's, each run on past its end along its tangent by `reach`.
Centerline centerlineOf(Lowering& l, uint32_t side, float reach) {
    const DrawBorderShape& s = *l.shape;
    l.outer.clear();
    l.along.clear();
    PrCornerRect half = drawBorderContour(s, 0.5f);
    uint32_t c0 = side;
    uint32_t c1 = (side + 1) % 4;
    PrCornerPlacement p0 = prCornerRectPlacement(half, PrRectCorner(c0));
    PrCornerPlacement p1 = prCornerRectPlacement(half, PrRectCorner(c1));
    PrVec2 before = curved(p0) ? p0.before : p0.after;
    PrVec2 after = curved(p1) ? p1.after : p1.before;
    float t0 = crossing(p0, outerCorner(s, c0), innerCorner(s, c0));
    float t1 = crossing(p1, outerCorner(s, c1), innerCorner(s, c1));
    Centerline c{.bandFrom = -kPrF32Infinity, .bandTo = kPrF32Infinity};
    pushCenter(l, curvePoint(p0, 0) - before * reach);
    pushCurve(l, p0, 0, t0);
    c.start = l.along.last();
    pushCurve(l, p0, t0, 1);
    if (curved(p0) && !bandAlongCurve(s, c0))
        c.bandFrom = l.along.last();
    if (curved(p1) && !bandAlongCurve(s, c1))
        c.bandTo = l.along.last();
    pushCurve(l, p1, 0, t1);
    c.end = l.along.last();
    pushCurve(l, p1, t1, 1);
    pushCenter(l, curvePoint(p1, 1) + after * reach);
    return c;
}

// Returns the centerline's point at arc length `at`.
PrVec2 centerAt(const Lowering& l, float at) {
    uint32_t i = 0;
    while (i + 2 < l.along.count && l.along.data[i + 1] < at)
        ++i;
    float span = l.along.data[i + 1] - l.along.data[i];
    float f = span > 0 ? prF32Clamp((at - l.along.data[i]) / span, 0, 1) : 0;
    return prVec2Lerp(l.outer.data[i], l.outer.data[i + 1], f);
}

// Appends the centerline from arc length `from` to `to`, as one open contour, to l.curve.
void addCenterPart(Lowering& l, float from, float to) {
    prPathMoveTo(l.curve, centerAt(l, from));
    for (uint32_t i = 0; i < l.along.count; ++i) {
        if (l.along.data[i] > from && l.along.data[i] < to)
            prPathLineTo(l.curve, l.outer.data[i]);
    }
    prPathLineTo(l.curve, centerAt(l, to));
}

// Lowers a dashed side: its centerline stroked in dashes, cut to its wedge. A dash is centered on each corner's
// dividing line, and the dashes fit the length between them, each three quarters of its period, so each gap crosses the
// whole band square to the centerline. A dash where the side runs straight, or along a curve whose band a stroke
// covers, is the side's width, which is its band. A dash along another corner's curve is as wide as the widest side
// beside it, cut to the border's ring, which the corner's curves and the sides' widths shape.
void lowerDashes(Lowering& l, uint32_t side) {
    const DrawBorderShape& s = *l.shape;
    const PrDrawBorderSide& d = borderOf(l).sides[side];
    float widest = prF32Max(s.widths[side], prF32Max(s.widths[(side + 3) % 4], s.widths[(side + 1) % 4]));
    float reach = widest + length(innerCorner(s, side) - outerCorner(s, side)) +
        length(innerCorner(s, (side + 1) % 4) - outerCorner(s, (side + 1) % 4));
    Centerline c = centerlineOf(l, side, reach);
    if (!(c.end > c.start))
        return;
    uint32_t n = periodsOf(d, c.end - c.start, 4);
    float period = (c.end - c.start) / float(n);
    float total = l.along.last();
    PrPathStroke stroke = prPathStrokeDefault();
    wedgeOf(l, side);
    prPathPolylineClear(&l.piece);
    prPathPolylineClear(&l.strokes);
    for (uint32_t k = 0; k <= n; ++k) {
        float center = c.start + float(k) * period;
        float from = prF32Max(center - period * 3 / 8, 0);
        float to = prF32Min(center + period * 3 / 8, total);
        bool banded = from >= c.bandFrom && to <= c.bandTo;
        prPathClear(l.curve);
        addCenterPart(l, from, to);
        stroke.width = banded ? s.widths[side] : 2 * widest;
        prPathPolylineClear(&l.ring);
        prPathStrokeOutline(l.curve, &stroke, l.tolerance, &l.ring);
        if (banded && k != 0 && k != n)
            prPathPolylineAddPolyline(&l.piece, &l.ring, prAffine2Identity());
        else
            addWedged(l, l.ring, banded ? &l.piece : &l.strokes);
    }
    if (l.strokes.pointCount != 0) {
        // The dashes along the corners' curves, cut to the ring within the wedge: its contours, each cut to the wedge,
        // fill it by the even-odd rule.
        PrPathPolyline& ring = l.ring;
        prPathPolylineClear(&ring);
        addContour(l, s.fitted, &ring);
        PrCornerRect inner = drawBorderContour(s, 1);
        if (!prRectIsEmpty(inner.rect))
            addContour(l, inner, &ring);
        PrPathPolyline wedged{};
        addWedged(l, ring, &wedged);
        prPathPolylineCombine(&l.strokes, PrPathFillRule_NonZero, &wedged, PrPathFillRule_EvenOdd,
            PrPathPolylineOp_Intersect, &l.piece);
        prPathPolylineReset(&wedged);
    }
    emitPiece(l, side, colorOf(d), PrPathFillRule_NonZero);
}

// Lowers a dotted side: discs as wide as the side along its centerline, one centered on each corner's dividing line and
// the rest fitted between them. A dot on a corner is cut to the side's wedge, unless the side that shares it has the
// same dots, in which case the side before the corner draws it whole.
void lowerDots(Lowering& l, uint32_t side) {
    const PrDrawBorder& border = borderOf(l);
    const PrDrawBorderSide& d = border.sides[side];
    bool shareStart = dotsEquals(d, border.sides[(side + 3) % 4]);
    bool shareEnd = dotsEquals(d, border.sides[(side + 1) % 4]);
    Centerline c = centerlineOf(l, side, 0);
    float start = c.start;
    uint32_t n = periodsOf(d, c.end - c.start, 2);
    float period = (c.end - c.start) / float(n);
    wedgeOf(l, side);
    prPathPolylineClear(&l.piece);
    for (uint32_t k = 0; k <= n; ++k) {
        bool corner = k == 0 || k == n;
        if (k == 0 && shareStart)
            continue;
        prPathClear(l.curve);
        prPathAddEllipse(l.curve, centerAt(l, start + float(k) * period), PrVec2{d.width / 2, d.width / 2}, 0);
        if (!corner || (k == n && shareEnd)) {
            prPathFlatten(l.curve, prAffine2Identity(), l.tolerance, PrPathFlattening_Balanced, &l.piece);
            continue;
        }
        prPathPolylineClear(&l.strokes);
        prPathFlatten(l.curve, prAffine2Identity(), l.tolerance, PrPathFlattening_Balanced, &l.strokes);
        addWedged(l, l.strokes, &l.piece);
    }
    emitPiece(l, side, colorOf(d), PrPathFillRule_NonZero);
}

void lowerSide(Lowering& l, uint32_t side) {
    const DrawBorderShape& s = *l.shape;
    const PrDrawBorderSide& d = borderOf(l).sides[side];
    if (!paints(d))
        return;
    if (d.style == PrDrawBorderStyle_Dashed) {
        lowerDashes(l, side);
        return;
    }
    if (d.style == PrDrawBorderStyle_Dotted) {
        lowerDots(l, side);
        return;
    }
    const DrawBorderBand* bands = s.bands[side];
    uint32_t count = s.bandCounts[side];
    for (uint32_t i = 0; i < count; ++i) {
        // Bands that paint alike share a piece.
        if (i != 0 && prMemEquals(&bands[i].color, &bands[i - 1].color, sizeof(PrColor)))
            continue;
        prPathPolylineClear(&l.piece);
        for (uint32_t j = i; j < count && prMemEquals(&bands[j].color, &bands[i].color, sizeof(PrColor)); ++j) {
            trackSide(l, side, drawBorderContour(s, bands[j].from), drawBorderContour(s, bands[j].to));
            addTrackPolygon(l);
        }
        emitPiece(l, side, bands[i].color, PrPathFillRule_NonZero);
    }
}

} // namespace

void drawBorderAnalyze(const PrDrawBorder* border, DrawBorderShape* out) {
    DrawBorderShape& s = *out;
    s = DrawBorderShape{.border = border, .fitted = prCornerRectFit(border->shape)};
    const PrRect& rect = border->shape.rect;
    s.finite = prF32IsFinite(rect.left) && prF32IsFinite(rect.top) && prF32IsFinite(rect.right) &&
        prF32IsFinite(rect.bottom);
    for (uint32_t side = 0; side < PrRectSide_Count; ++side) {
        const PrDrawBorderSide& d = border->sides[side];
        if (!paints(d))
            continue;
        s.widths[side] = d.width;
        s.finite = s.finite && prF32IsFinite(d.width);
        s.brushes = s.brushes || d.brush != nullptr;
        if (patterned(d)) {
            s.patterned = true;
            continue;
        }
        Band bands[kPrDrawBorderMaxBands];
        s.bandCounts[side] = uint8_t(bandsOf(d.style, side, bands));
        for (uint32_t i = 0; i < s.bandCounts[side]; ++i)
            s.bands[side][i] = DrawBorderBand{bands[i].from, bands[i].to, painted(colorOf(d), bands[i].paint)};
    }
    s.innerRect = PrRect{
        rect.left + s.widths[PrRectSide_Left], rect.top + s.widths[PrRectSide_Top],
        rect.right - s.widths[PrRectSide_Right], rect.bottom - s.widths[PrRectSide_Bottom],
    };
    s.uniform = uniformSide(border);
    s.square = true;
    for (const PrCorner& corner : s.fitted.corners)
        s.square = s.square && prCornerIsSquare(corner);
}

PrCornerRect drawBorderContour(const DrawBorderShape& shape, float fraction) {
    float insets[4];
    for (uint32_t i = 0; i < 4; ++i)
        insets[i] = shape.widths[i] * fraction;
    return prCornerRectInset(shape.fitted, insets);
}

uint32_t drawBorderRuns(const DrawBorderShape& shape, bool over, DrawBorderRun out[PR_NONNULL PrRectSide_Count]) {
    const DrawBorderShape& s = shape;
    if (s.uniform != nullptr || s.patterned || !s.finite)
        return 0;
    const PrDrawBorder& border = *s.border;
    const float* widths = s.widths;
    // Each side reaches inward by its width or by its corners' radii, whichever is greater, and opposite sides part
    // halfway between their reaches.
    const PrRect rect = s.fitted.rect;
    const PrCorner* c = s.fitted.corners;
    float top = prF32Max(widths[PrRectSide_Top],
        prF32Max(c[PrRectCorner_TopLeft].radii.y, c[PrRectCorner_TopRight].radii.y));
    float bottom = prF32Max(widths[PrRectSide_Bottom],
        prF32Max(c[PrRectCorner_BottomRight].radii.y, c[PrRectCorner_BottomLeft].radii.y));
    float left = prF32Max(widths[PrRectSide_Left],
        prF32Max(c[PrRectCorner_TopLeft].radii.x, c[PrRectCorner_BottomLeft].radii.x));
    float right = prF32Max(widths[PrRectSide_Right],
        prF32Max(c[PrRectCorner_TopRight].radii.x, c[PrRectCorner_BottomRight].radii.x));
    if (prRectIsEmpty(rect) || rect.top + top > rect.bottom - bottom || rect.left + left > rect.right - right)
        return 0;
    const PrVec2 split{(rect.left + left + rect.right - right) / 2, (rect.top + top + rect.bottom - bottom) / 2};
    // Where the reaches of opposite sides meet, the split lies on the inner edge of a side that paints, and the pixels
    // that antialias that edge fall in the quarters across the split.
    const bool meetX = rect.left + left == rect.right - right;
    const bool meetY = rect.top + top == rect.bottom - bottom;
    // Each corner's line from its outer corner through its inner one, positive toward the side after it. The line is
    // left unnormalized, so that it is exact at points of whole and half units, such as a pixel's center that it passes
    // through.
    float lines[PrRectCorner_Count][3]{};
    for (uint32_t k = 0; k < PrRectCorner_Count; ++k) {
        PrVec2 q = outerCorner(s, k);
        PrVec2 e = innerCorner(s, k);
        float a = -(e.y - q.y);
        float b = e.x - q.x;
        float offset = -(a * q.x + b * q.y);
        // The middle of the outer edge of the side after the corner lies on the positive side.
        PrVec2 next = outerCorner(s, (k + 1) % 4);
        if (a * (q.x + next.x) / 2 + b * (q.y + next.y) / 2 + offset < 0) {
            a = -a;
            b = -b;
            offset = -offset;
        }
        lines[k][0] = a;
        lines[k][1] = b;
        lines[k][2] = offset;
    }
    // Two sides paint alike if they paint the same bands, in the same colors and brush.
    auto alike = [&](uint32_t a, uint32_t b) {
        if (s.bandCounts[a] == 0 || s.bandCounts[a] != s.bandCounts[b] ||
                !brushEquals(border.sides[a].brush, border.sides[b].brush))
            return false;
        for (uint32_t i = 0; i < s.bandCounts[a]; ++i) {
            const DrawBorderBand& x = s.bands[a][i];
            const DrawBorderBand& y = s.bands[b][i];
            if (x.from != y.from || x.to != y.to || !prMemEquals(&x.color, &y.color, sizeof(PrColor)))
                return false;
        }
        return true;
    };
    // Each run starts at a side that paints and that does not paint as the side before it does.
    uint32_t runOf[PrRectSide_Count];
    uint32_t count = 0;
    uint32_t first = PrRectSide_Count;
    for (uint32_t side = 0; side < PrRectSide_Count && first == PrRectSide_Count; ++side) {
        if (s.bandCounts[side] != 0 && !alike((side + 3) % 4, side))
            first = side;
    }
    for (uint32_t i = 0; i < PrRectSide_Count; ++i) {
        uint32_t side = (first == PrRectSide_Count ? 0 : first) + i;
        side %= PrRectSide_Count;
        runOf[side] = ~0u;
        if (s.bandCounts[side] == 0)
            continue;
        if (count == 0 || !alike((side + 3) % 4, side))
            out[count++] = DrawBorderRun{.side = side};
        runOf[side] = count - 1;
    }
    // A run is opaque if each of its bands is an opaque color without a brush.
    auto opaque = [&](uint32_t side) {
        if (border.sides[side].brush != nullptr)
            return false;
        for (uint32_t i = 0; i < s.bandCounts[side]; ++i) {
            if (!(s.bands[side][i].color.a >= 1))
                return false;
        }
        return true;
    };
    // Whether the bands of side `a` cover each of side `b`'s, bands that abut counting as one.
    auto covers = [&](uint32_t a, uint32_t b) {
        for (uint32_t i = 0; i < s.bandCounts[b]; ++i) {
            const DrawBorderBand& x = s.bands[b][i];
            bool within = false;
            for (uint32_t j = 0; j < s.bandCounts[a] && !within; ++j) {
                float from = s.bands[a][j].from;
                float to = s.bands[a][j].to;
                while (j + 1 < s.bandCounts[a] && s.bands[a][j + 1].from == to)
                    to = s.bands[a][++j].to;
                within = from <= x.from && x.to <= to;
            }
            if (!within)
                return false;
        }
        return true;
    };
    // The runs that are not opaque draw first, so that wherever one side of a corner is opaque, it draws over the
    // other.
    uint32_t order[PrRectSide_Count];
    uint32_t placed = 0;
    for (uint32_t pass = 0; pass < 2; ++pass) {
        for (uint32_t r = 0; r < count; ++r) {
            if (opaque(out[r].side) == (pass == 1))
                order[r] = placed++;
        }
    }
    DrawBorderRun clockwise[PrRectSide_Count];
    prMemCopy(clockwise, out, sizeof(DrawBorderRun) * count);
    for (uint32_t r = 0; r < count; ++r)
        out[order[r]] = clockwise[r];
    for (uint32_t side = 0; side < PrRectSide_Count; ++side) {
        if (runOf[side] != ~0u)
            runOf[side] = order[runOf[side]];
    }
    for (uint32_t r = 0; r < count; ++r) {
        PrDrawPlanWedge& wedge = out[r].wedge;
        wedge.split = split;
        for (uint32_t k = 0; k < PrRectCorner_Count; ++k) {
            uint32_t before = (k + 3) % 4;
            uint32_t after = k;
            bool hasBefore = runOf[before] == r;
            bool hasAfter = runOf[after] == r;
            float keep[3] = {0, 0, -1};
            if (hasBefore && hasAfter) {
                keep[2] = 1;
            } else if (hasAfter || hasBefore) {
                // The corner divides the run from the other side, unless that side paints nothing. Of the two runs that
                // it divides, the one drawn first reaches across the line under the other, where the other paints over
                // it as one draw of both would: opaque, over all that the run paints there, and over it.
                uint32_t other = hasAfter ? before : after;
                bool divides = s.bandCounts[other] != 0;
                float sign = hasAfter ? 1.0f : -1.0f;
                for (uint32_t j = 0; j < 3; ++j)
                    keep[j] = divides ? lines[k][j] * sign : (j == 2 ? 1.0f : 0.0f);
                if (divides && over && r < runOf[other] && opaque(other) && covers(other, out[r].side))
                    wedge.reaching |= 1u << k;
            } else if (s.bandCounts[before] == 0 && s.bandCounts[after] == 0) {
                // Neither side at the corner paints, so the ring reaches its quarter only along the inner edge of a
                // side across the split, whose run takes the quarter.
                uint32_t acrossX = ((k % 2 == 0 ? before : k) + 2) % 4;     // opposite the corner's left or right side
                uint32_t acrossY = ((k % 2 == 0 ? k : before) + 2) % 4;     // opposite its top or bottom side
                if ((meetX && runOf[acrossX] == r) || (!(meetX && widths[acrossX] > 0) && meetY && runOf[acrossY] == r))
                    keep[2] = 1;
            }
            prMemCopy(wedge.lines[k], keep, sizeof(keep));
        }
    }
    return count;
}

void drawBorderLower(const DrawBorderShape& shape, float tolerance, DrawBorderEmitFn emit, void* PR_NULLABLE context) {
    if (prRectIsEmpty(shape.fitted.rect))
        return;
    Lowering l{
        .shape = &shape,
        .tolerance = tolerance > 0 ? tolerance : 0.01f,
        .emit = emit,
        .context = context,
        .curve = prPathCreate(),
    };
    if (const PrDrawBorderSide* shared = shape.uniform) {
        addContour(l, drawBorderContour(shape, 0), &l.piece);
        if (shared->style == PrDrawBorderStyle_Double) {
            addContour(l, drawBorderContour(shape, 1.0f / 3), &l.piece);
            addContour(l, drawBorderContour(shape, 2.0f / 3), &l.piece);
        }
        addContour(l, drawBorderContour(shape, 1), &l.piece);
        emitPiece(l, 0, colorOf(*shared), PrPathFillRule_EvenOdd);
    } else {
        for (uint32_t side = 0; side < 4; ++side)
            lowerSide(l, side);
    }
    prPathPolylineReset(&l.piece);
    prPathPolylineReset(&l.strokes);
    prPathPolylineReset(&l.ring);
    prPathDestroy(l.curve);
    l.outer.reset();
    l.inner.reset();
    l.along.reset();
    l.wedge.reset();
    l.polygon.reset();
    l.scratch.reset();
}

} // namespace pr_impl
