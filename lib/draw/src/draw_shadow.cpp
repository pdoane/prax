// The definition of a shadow's coverage in a plan (prDrawPlanShadowCoverage), a point at a time.

#include "draw/src/draw_shadow.h"

#include "pr/draw_lower.h"
#include "pr/float.h"

namespace pr_impl {
namespace {

// A rectangle with shaped corners: each corner's radii at most the half sizes, its exponent and whether it is concave.
struct Shape {
    PrRect rect;
    float rx[4];
    float ry[4];
    float n[4];
    bool concave[4];
};

Shape shapeOf(const PrDrawPlanCornerRect& c) {
    Shape s{};
    s.rect = c.rect;
    float hx = prRectWidth(c.rect) * 0.5f;
    float hy = prRectHeight(c.rect) * 0.5f;
    for (uint32_t k = 0; k < PrRectCorner_Count; ++k) {
        s.n[k] = 2;
        if (!(c.radii[k].x > 0 && c.radii[k].y > 0))
            continue;
        s.rx[k] = prF32Min(c.radii[k].x, 2 * hx);
        s.ry[k] = prF32Min(c.radii[k].y, 2 * hy);
        s.n[k] = prF32Exp2(prF32Abs(c.shapes[k]));
        s.concave[k] = c.shapes[k] < 0;
    }
    return s;
}

// (1 - v^n)^(1/n): where a corner's curve lies across its radius, at height v of its radius.
float curveAt(float v, float n) {
    if (!(v > 0))
        return 1;
    if (!(v < 1))
        return 0;
    return n == 2 ? prF32Sqrt(1 - v * v) : prF32Pow(1 - prF32Pow(v, n), 1 / n);
}

// How far a side's edge lies in from the rectangle's at height `t`, by the corner above it and the one below.
float insetAt(const Shape& s, uint32_t upper, uint32_t lower, float t) {
    float inset = 0;
    if (s.rx[upper] > 0 && t < s.rect.top + s.ry[upper]) {
        float v = s.concave[upper] ? (t - s.rect.top) / s.ry[upper] : (s.rect.top + s.ry[upper] - t) / s.ry[upper];
        float u = curveAt(v, s.n[upper]);
        inset = s.concave[upper] ? s.rx[upper] * u : s.rx[upper] * (1 - u);
    }
    if (s.rx[lower] > 0 && t > s.rect.bottom - s.ry[lower]) {
        float start = s.rect.bottom - s.ry[lower];
        float v = s.concave[lower] ? (s.rect.bottom - t) / s.ry[lower] : (t - start) / s.ry[lower];
        float u = curveAt(v, s.n[lower]);
        inset = prF32Max(inset, s.concave[lower] ? s.rx[lower] * u : s.rx[lower] * (1 - u));
    }
    return inset;
}

// The Gaussian's mass below `x`, with sigma one.
double normal(double x) {
    return 0.5 * (1 + prF64Erf(x * 0.70710678118654752));
}

double massBetween(float from, float to, float at, float sigma) {
    return normal(double(to - at) / double(sigma)) - normal(double(from - at) / double(sigma));
}

// The shape blurred by a Gaussian of `sigma` at `p`.
float blurred(const Shape& s, float sigma, PrVec2 p) {
    // The straight middle along y, between the bands of the corners.
    float m1 = s.rect.top + prF32Max(s.ry[PrRectCorner_TopLeft], s.ry[PrRectCorner_TopRight]);
    float m2 = s.rect.bottom - prF32Max(s.ry[PrRectCorner_BottomLeft], s.ry[PrRectCorner_BottomRight]);
    double sides = massBetween(s.rect.left, s.rect.right, p.x, sigma);
    double sum = m2 > m1 ? sides * massBetween(m1, m2, p.y, sigma) : 0;
    const float reach = 4 * sigma;
    auto band = [&](float from, float to) {
        float a = prF32Max(from, p.y - reach);
        float b = prF32Min(to, p.y + reach);
        if (!(b > a))
            return;
        float part = (b - a) / 8;
        for (uint32_t i = 0; i < 8; ++i) {
            float lo = a + part * float(i);
            float t = lo + part / 2;
            float left = s.rect.left + insetAt(s, PrRectCorner_TopLeft, PrRectCorner_BottomLeft, t);
            float right = s.rect.right - insetAt(s, PrRectCorner_TopRight, PrRectCorner_BottomRight, t);
            sum += massBetween(lo, lo + part, p.y, sigma) * massBetween(left, right, p.x, sigma);
        }
    };
    band(s.rect.top, m1);
    band(m2, s.rect.bottom);
    return prF32Clamp(float(sum), 0, 1);
}

// The signed distance of `p` from the shape's edge, negative inside, and the direction in which it grows, as the
// executors' analytic coverage measures it.
float distanceOf(const Shape& s, PrVec2 p, PrVec2* direction) {
    float cx = (s.rect.left + s.rect.right) * 0.5f;
    float cy = (s.rect.top + s.rect.bottom) * 0.5f;
    float hx = prRectWidth(s.rect) * 0.5f;
    float hy = prRectHeight(s.rect) * 0.5f;
    float qx = p.x - cx;
    float qy = p.y - cy;
    float sx = qx < 0 ? -1.0f : 1.0f;
    float sy = qy < 0 ? -1.0f : 1.0f;
    float ax = prF32Abs(qx);
    float ay = prF32Abs(qy);
    float dx = ax - hx;
    float dy = ay - hy;
    float rect = 0;
    PrVec2 rectDirection{};
    if (dx > 0 && dy > 0) {
        rect = prF32Sqrt(dx * dx + dy * dy);
        rectDirection = PrVec2{dx / rect * sx, dy / rect * sy};
    } else {
        rect = prF32Max(dx, dy);
        rectDirection = dx > dy ? PrVec2{sx, 0} : PrVec2{0, sy};
    }
    // Each corner's curve within the box of its radii: a point within the boxes of more than one lies as far outside as
    // the farthest.
    float distance = rect;
    *direction = rectDirection;
    for (uint32_t k = 0; k < PrRectCorner_Count; ++k) {
        float rx = s.rx[k];
        float ry = s.ry[k];
        if (!(rx > 0 && ry > 0))
            continue;
        float cornerX = k == PrRectCorner_TopRight || k == PrRectCorner_BottomRight ? 1.0f : -1.0f;
        float cornerY = k == PrRectCorner_BottomLeft || k == PrRectCorner_BottomRight ? 1.0f : -1.0f;
        float ux = (qx * cornerX - (hx - rx)) / rx;
        float uy = (qy * cornerY - (hy - ry)) / ry;
        if (!(ux > 0 && uy > 0))
            continue;
        bool concave = s.concave[k];
        float ex = concave ? prF32Abs(1 - ux) : ux;
        float ey = concave ? prF32Abs(1 - uy) : uy;
        float m = prF32Max(ex, ey);
        float n = s.n[k];
        float g = 0;
        float n1 = 0.70710678f;
        float n2 = 0.70710678f;
        if (m > 0) {
            if (n == 1) {
                g = ex + ey;
                n1 = n2 = 1;
            } else if (n > 1e30f) {
                g = m;
                n1 = ex >= ey ? 1.0f : 0.0f;
                n2 = ex >= ey ? 0.0f : 1.0f;
            } else {
                g = m * prF32Pow(prF32Pow(ex / m, n) + prF32Pow(ey / m, n), 1 / n);
                n1 = prF32Pow(ex / g, n - 1);
                n2 = prF32Pow(ey / g, n - 1);
            }
        }
        float gx = n1 / rx;
        float gy = n2 / ry;
        if (concave) {
            gx = 1 - ux < 0 ? -gx : gx;
            gy = 1 - uy < 0 ? -gy : gy;
        }
        float magnitude = prF32Max(prF32Sqrt(gx * gx + gy * gy), 1e-6f);
        float corner = (concave ? 1 - g : g - 1) / magnitude;
        if (corner > distance) {
            distance = corner;
            *direction = PrVec2{gx / magnitude * cornerX, gy / magnitude * cornerY};
        }
    }
    return distance;
}

// The area of the pixel inside the shape's edge's tangent at the nearest point.
float coverageOf(const Shape& s, PrVec2 p, PrVec2 dx, PrVec2 dy) {
    PrVec2 d{};
    float distance = distanceOf(s, p, &d);
    return prDrawHalfPlaneArea(-distance, PrVec2{d.x * dx.x + d.y * dx.y, d.x * dy.x + d.y * dy.y});
}

} // namespace

float drawShadowCoverage(const PrDrawPlanShadowRecord* record, PrVec2 point, PrVec2 dx, PrVec2 dy) {
    Shape shape = shapeOf(record->shape);
    float value = record->sigma > 0 ? blurred(shape, record->sigma, point) : coverageOf(shape, point, dx, dy);
    float cut = coverageOf(shapeOf(record->caster), point, dx, dy);
    return record->inner != 0 ? (1 - value) * cut : value * (1 - cut);
}

} // namespace pr_impl
