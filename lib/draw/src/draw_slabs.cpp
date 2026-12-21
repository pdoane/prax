// Slabs: the parts of a large shape's draw that its coverage reaches, which an executor whose cost grows with the
// pixels whose coverage it evaluates draws in place of the draw's whole box.
//
// A large shape, or a ring between two, divides into slabs of whole rows of the pass's pixels. Along each slab, its
// coverage draws only over the pixels that its edges cross, Solid where it covers them whole, and nothing where it
// covers none, such as a ring's middle. The shapes are convex, so a row crosses each along one span, which bounds what
// each slab's rows cross: a row's left end is a convex function of y, and its right end a concave one, so across a slab
// each end is farthest at the slab's edge rows or at the shape's farthest point, if that lies within the slab.

#include "draw/src/draw_slabs.h"

#include "pr/draw_plan.h"
#include "pr/float.h"
#include "pr/mem.h"
#include "pr/min_max.h"
#include "pr/sort.h"

#include "draw/src/draw_lower.h"

namespace pr_impl {

namespace {

// The fewest pixels of a shape's box that divide into slabs, which cost a draw for each part of each slab and the work
// of dividing it in each frame that plans it, or of a ring's middle, which slabs leave out. A shape's or a ring's
// coverage costs a pixel little, so only a large one divides; a shadow's Gaussian costs a pixel much more.
struct SlabMin {
    uint64_t pixels;
    uint64_t hole;
};
constexpr SlabMin kSlabMinShape{.pixels = 65536, .hole = 65536};
constexpr SlabMin kSlabMinShadow{.pixels = 16384, .hole = 2048};

// The fewest pixels that a shape covers whole for its slabs to draw Solid.
constexpr uint64_t kSlabMinSolidPixels = 16384;

// The rows of a slab, and the most slabs of a shape, beyond which they grow taller.
constexpr int32_t kSlabRows = 16;
constexpr int32_t kSlabMaxCount = 96;

// The most rows that divide a shape: its slabs' edges, and the rows of its sides and corners' ends.
constexpr uint32_t kSlabMaxRows = kSlabMaxCount + 1 + 8;

// The narrowest run of a slab that draws Solid, beside which a draw costs more than the coverage it spares.
constexpr int32_t kSlabMinSolid = 4;

// The most runs of a slab: between the edges of a ring's outer shape and of its inner.
constexpr uint32_t kSlabMaxRuns = 7;

static_assert(kDrawMaxSlabs == uint32_t(kSlabMaxCount) * kSlabMaxRuns, "a slab of each run of each band");

// How a corner of a SlabShape curves between the ends of its radii.
enum : uint8_t {
    Curve_Square,
    Curve_Line,
    Curve_Ellipse,
};
typedef uint8_t Curve;

// A convex shape: a rectangle whose corners are square, cut along a line, or quarter ellipses. Indexed by PrRectCorner.
struct SlabShape {
    PrRect rect;
    PrVec2 radii[4];
    Curve curves[4];
};

// Writes convex shapes that bound a shaped rectangle: `within`, which it covers, and `around`, which covers it. A
// convex corner of exponent n (pr/draw_plan.h) lies within the ellipse for n <= 2 and within the square beyond, and
// holds the straight cut for n >= 1 and the ellipse for n >= 2. With a concave corner, the rectangle holds the shape
// and its interior (interiorOf) lies inside it.
void slabShapes(const PrDrawPlanCornerRect& s, SlabShape* within, SlabShape* around) {
    *within = SlabShape{.rect = s.rect};
    *around = SlabShape{.rect = s.rect};
    bool concave = false;
    // Fitted radii (drawPlanCornerRect) leave the corners apart, though one may reach past the middle of a side.
    for (uint32_t k = 0; k < 4; ++k) {
        PrVec2 r = s.radii[k];
        if (!(r.x > 0 && r.y > 0))
            continue;
        float shape = s.shapes[k];
        concave = concave || !(shape >= 0);
        within->radii[k] = r;
        around->radii[k] = r;
        within->curves[k] = shape >= 1 ? Curve_Ellipse : Curve_Line;
        around->curves[k] = shape <= 1 ? Curve_Ellipse : Curve_Square;
    }
    if (concave) {
        *within = SlabShape{.rect = drawPlanCornerRectInterior(s)};
        *around = SlabShape{.rect = s.rect};
    }
}

// The span of the surface's row at `y` that a shape crosses, along x, with left > right where it crosses none.
struct Chord {
    float left;
    float right;
};

// Returns the span of the row at `y` of the surface's pixels inside the shape, whose space `fromSurface` maps the
// surface's pixels to. Each end lies on the shape's edge: on a side of its rectangle, which the row's line enters and
// leaves, or on a corner's curve. Of those points, the ends are the first and the last inside the shape. It measures
// along the row from `x`, near the shape, in doubles, so that the curves' roots keep their precision far from the
// surface's origin.
Chord slabChord(const SlabShape& s, const PrDAffine2& fromSurface, float x, float y) {
    constexpr Chord kNone{1, 0};
    // Upright, the row is a row of the shape's space: its ends are the sides, each pulled in by the corners that the
    // row crosses, along an ellipse or a straight cut.
    if (fromSurface.b == 0 && fromSurface.c == 0 && fromSurface.a != 0) {
        const double sy = fromSurface.d * double(y) + fromSurface.f;
        if (sy < double(s.rect.top) || sy > double(s.rect.bottom))
            return kNone;
        double lo = double(s.rect.left);
        double hi = double(s.rect.right);
        for (uint32_t k = 0; k < 4; ++k) {
            const double rx = double(s.radii[k].x);
            const double ry = double(s.radii[k].y);
            if (s.curves[k] == Curve_Square || !(rx > 0 && ry > 0))
                continue;
            const bool top = k == PrRectCorner_TopLeft || k == PrRectCorner_TopRight;
            const bool left = k == PrRectCorner_TopLeft || k == PrRectCorner_BottomLeft;
            const double cy = top ? double(s.rect.top) + ry : double(s.rect.bottom) - ry;
            const double v = (top ? cy - sy : sy - cy) / ry;
            if (!(v > 0))
                continue;
            const double u = s.curves[k] == Curve_Ellipse ? prF64Sqrt(prF64Max(1 - v * v, 0)) : prF64Max(1 - v, 0);
            if (left)
                lo = prF64Max(lo, double(s.rect.left) + rx * (1 - u));
            else
                hi = prF64Min(hi, double(s.rect.right) - rx * (1 - u));
        }
        if (!(lo <= hi))
            return kNone;
        // The surface's x of the shape's: x = (sx - e) / a, which a flip reverses.
        double a = (lo - fromSurface.e) / fromSurface.a;
        double b = (hi - fromSurface.e) / fromSurface.a;
        return Chord{float(prF64Min(a, b)), float(prF64Max(a, b))};
    }
    // The row's points are o + t d, at x + t.
    const double ox = fromSurface.a * double(x) + fromSurface.c * double(y) + fromSurface.e;
    const double oy = fromSurface.b * double(x) + fromSurface.d * double(y) + fromSurface.f;
    const double dx = fromSurface.a;
    const double dy = fromSurface.b;
    const double left = double(s.rect.left);
    const double top = double(s.rect.top);
    const double right = double(s.rect.right);
    const double bottom = double(s.rect.bottom);
    double lo = -1e30;
    double hi = 1e30;
    auto within = [&](double from, double step, double low, double high) {
        if (prF64Abs(step) < 1e-12) {
            if (from < low || from > high)
                hi = -1e30;
            return;
        }
        double a = (low - from) / step;
        double b = (high - from) / step;
        lo = prF64Max(lo, prF64Min(a, b));
        hi = prF64Min(hi, prF64Max(a, b));
    };
    within(ox, dx, left, right);
    within(oy, dy, top, bottom);
    if (!(lo <= hi))
        return kNone;
    double candidates[2 + 4 * 2] = {lo, hi};
    uint32_t count = 2;
    const double signs[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
    double centers[4][2];
    for (uint32_t k = 0; k < 4; ++k) {
        double rx = double(s.radii[k].x);
        double ry = double(s.radii[k].y);
        centers[k][0] = signs[k][0] < 0 ? left + rx : right - rx;
        centers[k][1] = signs[k][1] < 0 ? top + ry : bottom - ry;
        if (s.curves[k] == Curve_Square)
            continue;
        // The corner's frame: u and v grow away from its center, out of the shape, in radii.
        double u0 = signs[k][0] * (ox - centers[k][0]) / rx;
        double u1 = signs[k][0] * dx / rx;
        double v0 = signs[k][1] * (oy - centers[k][1]) / ry;
        double v1 = signs[k][1] * dy / ry;
        if (s.curves[k] == Curve_Line) {
            double a = u1 + v1;
            if (prF64Abs(a) > 1e-12)
                candidates[count++] = (1 - u0 - v0) / a;
            continue;
        }
        double a = u1 * u1 + v1 * v1;
        double b = u0 * u1 + v0 * v1;
        double c = u0 * u0 + v0 * v0 - 1;
        double disc = b * b - a * c;
        if (!(a > 0) || disc < 0)
            continue;
        double root = prF64Sqrt(disc);
        candidates[count++] = (-b - root) / a;
        candidates[count++] = (-b + root) / a;
    }
    constexpr double kTolerance = 1e-6;
    double slack = kTolerance * prF64Max(right - left, bottom - top);
    auto inside = [&](double t) {
        double px = ox + t * dx;
        double py = oy + t * dy;
        if (px < left - slack || px > right + slack || py < top - slack || py > bottom + slack)
            return false;
        for (uint32_t k = 0; k < 4; ++k) {
            if (s.curves[k] == Curve_Square)
                continue;
            double u = signs[k][0] * (px - centers[k][0]) / double(s.radii[k].x);
            double v = signs[k][1] * (py - centers[k][1]) / double(s.radii[k].y);
            if (u <= 0 || v <= 0)
                continue;
            double norm = s.curves[k] == Curve_Line ? u + v : u * u + v * v;
            if (norm > 1 + 4 * kTolerance)
                return false;
        }
        return true;
    };
    bool any = false;
    double first = 0;
    double last = 0;
    for (uint32_t i = 0; i < count; ++i) {
        double t = candidates[i];
        if (!(t >= lo && t <= hi) || !inside(t))
            continue;
        first = any ? prF64Min(first, t) : t;
        last = any ? prF64Max(last, t) : t;
        any = true;
    }
    return any ? Chord{float(double(x) + first), float(double(x) + last)} : kNone;
}

// The point of a shape farthest along the surface's x axis, `side` -1 for the left and 1 for the right, in the
// surface's pixels: a corner's end or its square corner, or where an elliptic corner's tangent runs along y.
PrDVec2 farthestPoint(const SlabShape& s, const PrDAffine2& toSurface, double side) {
    const double signs[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
    PrDVec2 best{0, 0};
    bool any = false;
    auto consider = [&](double x, double y) {
        PrDVec2 p{toSurface.a * x + toSurface.c * y + toSurface.e, toSurface.b * x + toSurface.d * y + toSurface.f};
        if (!any || side * p.x > side * best.x) {
            best = p;
            any = true;
        }
    };
    for (uint32_t k = 0; k < 4; ++k) {
        double rx = double(s.radii[k].x);
        double ry = double(s.radii[k].y);
        double sx = signs[k][0];
        double sy = signs[k][1];
        double cornerX = sx < 0 ? double(s.rect.left) : double(s.rect.right);
        double cornerY = sy < 0 ? double(s.rect.top) : double(s.rect.bottom);
        if (s.curves[k] == Curve_Square || !(rx > 0 && ry > 0)) {
            consider(cornerX, cornerY);
            continue;
        }
        double cx = cornerX - sx * rx;
        double cy = cornerY - sy * ry;
        // The corner's points c + (sx rx cos t, sy ry sin t), for t in [0, pi/2], whose x in the surface is extreme
        // where its derivative is zero, or at the ends of the arc, where the corner meets the sides.
        consider(cx + sx * rx, cy);
        consider(cx, cy + sy * ry);
        if (s.curves[k] != Curve_Ellipse)
            continue;
        double p = side * toSurface.a * sx * rx;
        double q = side * toSurface.c * sy * ry;
        double norm = prF64Sqrt(p * p + q * q);
        if (!(norm > 0))
            continue;
        double cosT = p / norm;
        double sinT = q / norm;
        if (cosT >= 0 && sinT >= 0)
            consider(cx + sx * rx * cosT, cy + sy * ry * sinT);
    }
    return best;
}

// The columns of a slab's rows, from `left` to before `right`, that a shape crosses, or covers whole.
struct Columns {
    int32_t left;
    int32_t right;

    bool holds(int32_t x) const { return x >= left && x < right; }
};

// A shape's columns in each slab of rows from `rows[j]` to `rows[j + 1]`: those that it may cover part of, through its
// edges' coverage, which reaches a pixel past them, and those that it covers whole.
struct SlabColumns {
    Columns touched[kSlabMaxRows];
    Columns whole[kSlabMaxRows];
};

void slabColumns(const SlabShape& within, const SlabShape& around, PrAffine2 toSurface, const PrDAffine2& fromSurface,
        const int32_t* rows, uint32_t slabs, SlabColumns& out) {
    auto empty = [](const Chord& c) { return !(c.right >= c.left); };
    PrRect bounds = prAffine2MapRect(toSurface, around.rect);
    float middle = (bounds.left + bounds.right) / 2;
    PrDAffine2 to = prDAffine2FromAffine2(toSurface);
    PrDVec2 leftmost = farthestPoint(around, to, -1);
    PrDVec2 rightmost = farthestPoint(around, to, 1);
    // The rows a pixel each side of each boundary, which bound what a slab's edge rows cross.
    Chord edges[kSlabMaxRows][2];
    for (uint32_t i = 0; i <= slabs; ++i) {
        edges[i][0] = slabChord(around, fromSurface, middle, float(rows[i] - 1));
        edges[i][1] = slabChord(around, fromSurface, middle, float(rows[i] + 1));
    }
    for (uint32_t j = 0; j < slabs; ++j) {
        float top = float(rows[j] - 1);
        float bottom = float(rows[j + 1] + 1);
        float left = kPrF32Max;
        float right = -kPrF32Max;
        const Chord ends[4] = {edges[j][0], edges[j][1], edges[j + 1][0], edges[j + 1][1]};
        for (const Chord& c : ends) {
            if (!empty(c)) {
                left = prF32Min(left, c.left);
                right = prF32Max(right, c.right);
            }
        }
        if (leftmost.y >= double(top) && leftmost.y <= double(bottom))
            left = prF32Min(left, float(leftmost.x));
        if (rightmost.y >= double(top) && rightmost.y <= double(bottom))
            right = prF32Max(right, float(rightmost.x));
        Columns touched{0, 0};
        if (left <= right)
            touched = Columns{int32_t(prF32Floor(left)) - 1, int32_t(prF32Ceil(right)) + 1};
        out.touched[j] = touched;
        Chord first = slabChord(within, fromSurface, middle, float(rows[j]));
        Chord last = slabChord(within, fromSurface, middle, float(rows[j + 1]));
        Columns whole{0, 0};
        if (!empty(first) && !empty(last)) {
            constexpr float kEdge = 1.0f / 256;
            float l = prF32Max(first.left, last.left) + kEdge;
            float r = prF32Min(first.right, last.right) - kEdge;
            if (l < r)
                whole = Columns{int32_t(prF32Ceil(l)), int32_t(prF32Floor(r))};
        }
        out.whole[j] = whole;
    }
}

// What a run of a slab draws.
enum : uint8_t {
    RunKind_None,
    RunKind_Coverage,
    RunKind_Solid,
};
typedef uint8_t RunKind;

struct SlabRun {
    int32_t left;
    int32_t right;
    RunKind kind;
};

struct Slab {
    int32_t top;
    int32_t bottom;
    SlabRun runs[kSlabMaxRuns];
    uint32_t count;

    bool sameRuns(const Slab& other) const {
        if (count != other.count)
            return false;
        for (uint32_t i = 0; i < count; ++i) {
            if (runs[i].left != other.runs[i].left || runs[i].right != other.runs[i].right ||
                    runs[i].kind != other.runs[i].kind)
                return false;
        }
        return true;
    }
};

// What divides into slabs: a shape, or a ring between `outer` and `inner`, whose quad is `bounds` in the space that
// `toSurface` maps to the pass's pixels; and how its runs draw. The pixels that `outer` covers whole draw as `whole`,
// but those that `inner`'s edge crosses where `innerEdge` says that they draw with coverage, as a ring's and a drop
// shadow's caster's do. An inner that a draw needs, a drop shadow's caster, divides however small.
struct Divided {
    PrAffine2 toSurface;
    PrRect bounds;
    PrDrawPlanCornerRect outer;
    const PrDrawPlanCornerRect* PR_NULLABLE inner;
    DrawSlabKind whole = DrawSlabKind_Solid;
    bool innerEdge = true;
    bool needsInner = false;
    SlabMin min = kSlabMinShape;
};

// Writes the part of an inner shadow's shape that its blurred shape covers wholly, within what 8 bits hold, and returns
// true, or returns false if there is none to leave out: the shape less the Gaussian's reach of 4 sigma, whose disk
// about any point within it lies within the shape. A shape of convex corners that are ellipses or bulge past them holds
// a rectangle whose corners are each a circle of its largest radius, which is cut by the reach as a whole.
bool shadowHole(const PrDrawPlanShadowRecord& r, PrDrawPlanCornerRect* out) {
    float radius = 0;
    for (uint32_t k = 0; k < PrRectCorner_Count; ++k) {
        PrVec2 radii = r.shape.radii[k];
        if (!(radii.x > 0 && radii.y > 0))
            continue;
        if (!(r.shape.shapes[k] >= 1))
            return false;
        radius = prF32Max(radius, prF32Max(radii.x, radii.y));
    }
    if (radius > prF32Min(prRectWidth(r.shape.rect), prRectHeight(r.shape.rect)) / 2)
        return false;
    float reach = 4 * r.sigma;
    PrRect rect{
        r.shape.rect.left + reach, r.shape.rect.top + reach, r.shape.rect.right - reach, r.shape.rect.bottom - reach,
    };
    if (!(rect.right > rect.left && rect.bottom > rect.top))
        return false;
    *out = PrDrawPlanCornerRect{.rect = rect};
    float within = prF32Max(radius - reach, 0);
    for (uint32_t k = 0; k < PrRectCorner_Count && within > 0; ++k) {
        out->radii[k] = PrVec2{within, within};
        out->shapes[k] = 1;
    }
    return true;
}

uint32_t divide(const Divided& d, PrIRect clip, DrawSlab* out) {
    PrRect device = prAffine2MapRect(d.toSurface, d.bounds);
    PrDAffine2 fromSurface{};
    if (!prRectIsFinite(device) || !prDAffine2Invert(prDAffine2FromAffine2(d.toSurface), &fromSurface))
        return 0;
    PrIRect box = prIRectRoundOut(device);
    // An inner shape too small to leave out still bounds what draws Solid: its pixels draw with the coverage.
    const PrDrawPlanCornerRect* inner = d.inner;
    PrRect hole = inner != nullptr ? prAffine2MapRect(d.toSurface, inner->rect) : PrRect{};
    if (!prRectIsFinite(hole))
        inner = nullptr;
    bool holed = inner != nullptr && (d.needsInner || prRectWidth(hole) * prRectHeight(hole) >= float(d.min.hole));
    if (!holed && d.needsInner)
        return 0;
    if (uint64_t(prIRectArea(box)) < d.min.pixels && (!holed || d.needsInner))
        return 0;
    int32_t rows[kSlabMaxRows];
    uint32_t rowCount = 0;
    // Each slab's rows cross the shape alike only where they are of few rows, so that a row's ends move little across
    // it: slabs of about kSlabRows rows, each shape's at most kSlabMaxCount.
    auto stepOf = [](int32_t height) {
        int32_t count = max(min((height + kSlabRows - 1) / kSlabRows, kSlabMaxCount), 1);
        return max((height + count - 1) / count, 1);
    };
    if (prAffine2IsAxisAligned(d.toSurface)) {
        // Upright, a shape's edges run along rows where its sides and its corners' ends lie: between them, along its
        // straight sides, every row crosses it alike, so one slab holds those rows, and only the rows of its corners
        // divide further. Its edges' rows, each pixel row that an edge crosses apart, leave the straight sides' rows to
        // draw Solid or nothing.
        int32_t edges[kSlabMaxRows];
        uint32_t edgeCount = 0;
        edges[edgeCount++] = box.top;
        edges[edgeCount++] = box.bottom;
        // The rows of corners, from where a corner begins to where it ends, which divide into slabs.
        PrIRect curved[4];
        uint32_t curvedCount = 0;
        auto addEdges = [&](const PrDrawPlanCornerRect& s) {
            float top = prF32Max(s.radii[PrRectCorner_TopLeft].y, s.radii[PrRectCorner_TopRight].y);
            float bottom = prF32Max(s.radii[PrRectCorner_BottomLeft].y, s.radii[PrRectCorner_BottomRight].y);
            const float ys[4] = {s.rect.top, s.rect.top + top, s.rect.bottom - bottom, s.rect.bottom};
            float mapped[4];
            for (uint32_t k = 0; k < 4; ++k) {
                mapped[k] = prAffine2MapPoint(d.toSurface, PrVec2{s.rect.left, ys[k]}).y;
                if (!prF32IsFinite(mapped[k]))
                    return;
            }
            for (float y : mapped) {
                const float sides[2] = {prF32Floor(y), prF32Ceil(y)};
                for (float edge : sides) {
                    if (edge > float(box.top) && edge < float(box.bottom))
                        edges[edgeCount++] = int32_t(edge);
                }
            }
            // A flip maps the top below the bottom.
            for (uint32_t k = 0; k < 4; k += 2) {
                float a = prF32Min(mapped[k], mapped[k + 1]);
                float b = prF32Max(mapped[k], mapped[k + 1]);
                if (b > a)
                    curved[curvedCount++] = PrIRect{0, int32_t(prF32Floor(a)), 1, int32_t(prF32Ceil(b))};
            }
        };
        addEdges(d.outer);
        if (inner != nullptr)
            addEdges(*inner);
        sortItems(Span<int32_t>{edges, edgeCount}, [](int32_t a, int32_t b) { return a < b; });
        uint32_t distinct = 1;
        for (uint32_t i = 1; i < edgeCount; ++i) {
            if (edges[i] != edges[distinct - 1])
                edges[distinct++] = edges[i];
        }
        edgeCount = distinct;
        int32_t curvedRows = 0;
        for (uint32_t k = 0; k < curvedCount; ++k)
            curvedRows += curved[k].bottom - curved[k].top;
        const int32_t step = stepOf(curvedRows);
        for (uint32_t i = 0; i < edgeCount; ++i) {
            rows[rowCount++] = edges[i];
            if (i + 1 == edgeCount)
                break;
            // Rows of a corner between this edge and the next divide into slabs.
            const int32_t from = edges[i];
            const int32_t to = edges[i + 1];
            bool bends = false;
            for (uint32_t k = 0; k < curvedCount && !bends; ++k)
                bends = from < curved[k].bottom && to > curved[k].top;
            // Room is kept for the edges after it, within kSlabMaxCount slabs.
            for (int32_t y = from + step; bends && y < to; y += step) {
                if (rowCount + (edgeCount - i) > uint32_t(kSlabMaxCount))
                    break;
                rows[rowCount++] = y;
            }
        }
    } else {
        const int32_t step = stepOf(int32_t(prIRectHeight(box)));
        for (int32_t y = box.top; y < box.bottom; y += step)
            rows[rowCount++] = y;
        rows[rowCount++] = box.bottom;
    }
    uint32_t slabs = rowCount - 1;
    SlabShape within{};
    SlabShape around{};
    SlabColumns outerColumns;
    SlabColumns innerColumns;
    slabShapes(d.outer, &within, &around);
    slabColumns(within, around, d.toSurface, fromSurface, rows, slabs, outerColumns);
    if (inner != nullptr) {
        slabShapes(*inner, &within, &around);
        slabColumns(within, around, d.toSurface, fromSurface, rows, slabs, innerColumns);
    }
    Slab made[kSlabMaxRows];
    uint32_t madeCount = 0;
    auto build = [&](bool withSolid) {
        madeCount = 0;
        for (uint32_t j = 0; j < slabs; ++j) {
            Columns touched = outerColumns.touched[j];
            touched.left = max(touched.left, box.left);
            touched.right = min(touched.right, box.right);
            Slab slab{.top = rows[j], .bottom = rows[j + 1]};
            if (touched.left < touched.right) {
                const Columns none{0, 0};
                Columns whole = outerColumns.whole[j];
                Columns hole = inner != nullptr ? innerColumns.whole[j] : none;
                Columns edge = inner != nullptr ? innerColumns.touched[j] : none;
                int32_t breaks[8] = {
                    touched.left, touched.right, whole.left, whole.right, hole.left, hole.right, edge.left, edge.right,
                };
                for (int32_t& b : breaks)
                    b = clamp(b, touched.left, touched.right);
                sortItems(Span<int32_t>{breaks, 8}, [](int32_t a, int32_t b) { return a < b; });
                auto kindAt = [&](int32_t x) -> RunKind {
                    if (hole.left < hole.right && hole.holds(x))
                        return holed ? RunKind_None : RunKind_Coverage;
                    bool covered = whole.left < whole.right && whole.holds(x);
                    bool clear = !d.innerEdge || !(edge.left < edge.right && edge.holds(x));
                    return withSolid && covered && clear ? RunKind_Solid : RunKind_Coverage;
                };
                // A run of Solid too narrow to pay for its draw joins the coverage beside it.
                auto add = [&](int32_t left, int32_t right, RunKind kind) {
                    if (left >= right)
                        return;
                    if (kind == RunKind_Solid && right - left < kSlabMinSolid)
                        kind = RunKind_Coverage;
                    SlabRun* last = slab.count != 0 ? &slab.runs[slab.count - 1] : nullptr;
                    if (last != nullptr && last->kind == kind && last->right == left)
                        last->right = right;
                    else
                        slab.runs[slab.count++] = SlabRun{left, right, kind};
                };
                for (uint32_t i = 0; i + 1 < 8; ++i)
                    add(breaks[i], breaks[i + 1], kindAt(breaks[i]));
            }
            if (madeCount != 0 && made[madeCount - 1].sameRuns(slab))
                made[madeCount - 1].bottom = slab.bottom;
            else
                made[madeCount++] = slab;
        }
    };
    // Solid pixels, and a shadow's that its caster's edge does not cross, draw in a class of their own, apart from the
    // coverage of the edges, which costs a draw and keeps the shapes before and after from drawing together, so a shape
    // that covers too few pixels whole draws none Solid.
    build(true);
    uint64_t solidPixels = 0;
    for (uint32_t j = 0; j < madeCount; ++j) {
        const Slab& slab = made[j];
        for (uint32_t i = 0; i < slab.count; ++i) {
            if (slab.runs[i].kind == RunKind_Solid)
                solidPixels += uint64_t(slab.runs[i].right - slab.runs[i].left) * uint64_t(slab.bottom - slab.top);
        }
    }
    if (solidPixels < kSlabMinSolidPixels)
        build(false);
    uint32_t written = 0;
    for (uint32_t j = 0; j < madeCount; ++j) {
        const Slab& slab = made[j];
        for (uint32_t i = 0; i < slab.count; ++i) {
            const SlabRun& run = slab.runs[i];
            PrIRect piece = prIRectIntersect(PrIRect{run.left, slab.top, run.right, slab.bottom}, clip);
            if (run.kind == RunKind_None || prIRectIsEmpty(piece))
                continue;
            DrawSlabKind kind = run.kind == RunKind_Solid ? d.whole : DrawSlabKind_Coverage;
            out[written++] = DrawSlab{.box = piece, .kind = kind};
        }
    }
    // A draw that the clip cuts to nothing still draws nothing, which no slab says.
    if (written == 0)
        out[written++] = DrawSlab{.box = PrIRect{clip.left, clip.top, clip.left, clip.top}};
    return written;
}

} // namespace

uint32_t drawSlabsOf(PrDrawCoverage coverage, const void* record, PrIRect box, DrawSlab* out) {
    switch (coverage) {
        case PrDrawCoverage_CornerRect: {
            PrDrawPlanShapeRecord r;
            prMemCopy(&r, record, sizeof(r));
            Divided d{.toSurface = r.quad.toSurface, .bounds = r.quad.rect, .outer = r.shape};
            return divide(d, box, out);
        }
        case PrDrawCoverage_Ring: {
            PrDrawPlanRingRecord r;
            prMemCopy(&r, record, sizeof(r));
            Divided d{.toSurface = r.quad.toSurface, .bounds = r.quad.rect, .outer = r.outer, .inner = &r.inner};
            return divide(d, box, out);
        }
        case PrDrawCoverage_Shadow: {
            PrDrawPlanShadowRecord r;
            prMemCopy(&r, record, sizeof(r));
            if (r.inner == 0) {
                Divided d{
                    .toSurface = r.quad.toSurface,
                    .bounds = r.quad.rect,
                    .outer = PrDrawPlanCornerRect{.rect = r.quad.rect},
                    .inner = &r.caster,
                    .whole = DrawSlabKind_Uncut,
                    .needsInner = true,
                    .min = kSlabMinShadow,
                };
                return divide(d, box, out);
            }
            PrDrawPlanCornerRect hole{};
            Divided d{
                .toSurface = r.quad.toSurface,
                .bounds = r.quad.rect,
                .outer = r.caster,
                .inner = shadowHole(r, &hole) ? &hole : nullptr,
                .whole = DrawSlabKind_Uncut,
                .innerEdge = false,
                .min = kSlabMinShadow,
            };
            return divide(d, box, out);
        }
        default:
            return 0;
    }
}

} // namespace pr_impl
