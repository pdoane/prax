// Streams on the CPU: each instance's covers, paint and color at each pixel, as the Generic program computes them
// (draw_gpu_programs.slang), composited by its run's mode.

#include "draw/backends/cpu/src/draw_cpu_stream.h"

#include "pr/color.h"
#include "pr/color_space.h"
#include "pr/float.h"
#include "pr/mem.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {
namespace {

// ---------------------------------------------------------------------------------------------------------------------
// Covers of shapes, at a point of their local space whose change across the pixels' x and y is `measure`: (a, b) and
// (c, d) of the frame's map

struct Measure {
    float ax;
    float ay;
    float bx;
    float by;
};

// The area of a pixel on the inner side of a line at the signed distance `d` from its center, positive inside, whose
// distance changes across the pixels' x and y by (gx, gy) (prDrawHalfPlaneArea).
float halfPlaneArea(float d, float gx, float gy) {
    const float u = prF32Max(prF32Abs(gx), prF32Abs(gy));
    const float v = prF32Min(prF32Abs(gx), prF32Abs(gy));
    const float m = prF32Abs(d);
    const float reach = (u + v) / 2;
    if (!(m < reach))
        return d > 0 ? 1.0f : 0.0f;
    if (m <= (u - v) / 2)
        return 0.5f + d / u;
    const float t = reach - m;
    const float corner = t * t / (2 * u * v);
    return d > 0 ? 1 - corner : corner;
}

// The area of a pixel within a band of half-width `half` about a line at the signed distance `d` from its center, whose
// distance changes across the pixels' x and y by (gx, gy): the areas within each of its edges, less the whole pixel
// that they together cover.
float bandArea(float half, float d, float gx, float gy) {
    return prF32Max(halfPlaneArea(half - d, gx, gy) + halfPlaneArea(half + d, gx, gy) - 1, 0);
}

// The area of the pixel on the inner side of the tangent line at the signed distance `e` from an edge, positive
// outside, which grows along (nx, ny).
float edgeArea(float e, float nx, float ny, const Measure& m) {
    return halfPlaneArea(-e, nx * m.ax + ny * m.ay, nx * m.bx + ny * m.by);
}

float length2(float x, float y) {
    return prF32Sqrt(x * x + y * y);
}

// The signed distance of (px, py) from the edge of a rectangle of center and half size `box` whose corner nearest it
// has the radii (rx, ry), negative inside, and the direction in which it grows.
float boxDistance(const float* box, float rx, float ry, float px, float py, float* nx, float* ny) {
    const float qx = px - box[0];
    const float qy = py - box[1];
    const float sx = qx < 0 ? -1.0f : 1.0f;
    const float sy = qy < 0 ? -1.0f : 1.0f;
    const float ax = prF32Abs(qx);
    const float ay = prF32Abs(qy);
    const float ux = (ax - (box[2] - rx)) / prF32Max(rx, 1e-6f);
    const float uy = (ay - (box[3] - ry)) / prF32Max(ry, 1e-6f);
    if (rx > 0 && ux > 0 && uy > 0) {
        const float g = length2(ux, uy);
        const float gx = ux / (g * rx);
        const float gy = uy / (g * ry);
        const float magnitude = prF32Max(length2(gx, gy), 1e-6f);
        *nx = gx / magnitude * sx;
        *ny = gy / magnitude * sy;
        return (g - 1) / magnitude;
    }
    const float dx = ax - box[2];
    const float dy = ay - box[3];
    if (dx > 0 && dy > 0) {
        const float l = length2(dx, dy);
        *nx = dx / l * sx;
        *ny = dy / l * sy;
        return l;
    }
    if (dx > dy) {
        *nx = sx;
        *ny = 0;
        return dx;
    }
    *nx = 0;
    *ny = sy;
    return dy;
}

float boxCoverage(const float* box, float rx, float ry, float px, float py, const Measure& m) {
    float nx = 0;
    float ny = 0;
    const float e = boxDistance(box, rx, ry, px, py, &nx, &ny);
    return edgeArea(e, nx, ny, m);
}

// The signed distance of (px, py) from the edge of a rounded rectangle, negative inside, and the direction in which it
// grows: the rectangle's, or that of the ellipse of the corner whose radii's box holds it.
float roundedDistance(const PrDrawStreamRounded& s, float px, float py, float* nx, float* ny) {
    const float* box = s.box.lanes;
    const float qx = px - box[0];
    const float qy = py - box[1];
    const float sx = qx < 0 ? -1.0f : 1.0f;
    const float sy = qy < 0 ? -1.0f : 1.0f;
    const float dx = prF32Abs(qx) - box[2];
    const float dy = prF32Abs(qy) - box[3];
    float e = 0;
    if (dx > 0 && dy > 0) {
        e = length2(dx, dy);
        *nx = dx / e * sx;
        *ny = dy / e * sy;
    } else if (dx > dy) {
        e = dx;
        *nx = sx;
        *ny = 0;
    } else {
        e = dy;
        *nx = 0;
        *ny = sy;
    }
    float rx = 0;
    float ry = 0;
    float cx = 0;
    float cy = 0;
    for (uint32_t k = 0; k < 4; ++k) {
        const float kx = k == 1 || k == 2 ? 1.0f : -1.0f;
        const float ky = k >= 2 ? 1.0f : -1.0f;
        const float fx = qx * kx - (box[2] - s.radii[k].x);
        const float fy = qy * ky - (box[3] - s.radii[k].y);
        if (s.radii[k].x > 0 && fx > 0 && fy > 0) {
            rx = s.radii[k].x;
            ry = s.radii[k].y;
            cx = kx;
            cy = ky;
        }
    }
    if (!(rx > 0))
        return e;
    const float ux = (qx * cx - (box[2] - rx)) / rx;
    const float uy = (qy * cy - (box[3] - ry)) / ry;
    const float g = length2(ux, uy);
    const float gx = ux / (g * rx);
    const float gy = uy / (g * ry);
    const float magnitude = prF32Max(length2(gx, gy), 1e-6f);
    const float c = (g - 1) / magnitude;
    if (!(c > e))
        return e;
    *nx = gx / magnitude * cx;
    *ny = gy / magnitude * cy;
    return c;
}

// The radius in pixels below which a corner's pixels are measured by quarters, whose tangents part from the curve a
// quarter as much.
constexpr float kTightCorner = 2;

// The radius of the curved corner whose box holds the point (qx, qy) from a rounded rectangle's center, the smaller of
// its two, or zero where none does.
float curvedRadius(const PrDrawStreamRounded& s, float qx, float qy) {
    const float* box = s.box.lanes;
    float radius = 0;
    for (uint32_t k = 0; k < 4; ++k) {
        const float kx = k == 1 || k == 2 ? 1.0f : -1.0f;
        const float ky = k >= 2 ? 1.0f : -1.0f;
        const float fx = qx * kx - (box[2] - s.radii[k].x);
        const float fy = qy * ky - (box[3] - s.radii[k].y);
        if (s.radii[k].x > 0 && fx > 0 && fy > 0)
            radius = prF32Min(s.radii[k].x, s.radii[k].y);
    }
    return radius;
}

// A rounded rectangle's area at (px, py), over a pixel whose change across its x and y is `m`: within a curved corner's
// box, the area on the inner side of the tangent of the nearest edge; elsewhere, along the sides and at square corners,
// the product of the pixel's parts within the rectangle's band along each axis, which is exact for an upright
// rectangle, and along a side for one of any angle.
float roundedArea(const PrDrawStreamRounded& s, float px, float py, const Measure& m) {
    const float* box = s.box.lanes;
    const float qx = px - box[0];
    const float qy = py - box[1];
    if (curvedRadius(s, qx, qy) > 0) {
        float nx = 0;
        float ny = 0;
        const float e = roundedDistance(s, px, py, &nx, &ny);
        return edgeArea(e, nx, ny, m);
    }
    return bandArea(box[2], qx, m.ax, m.bx) * bandArea(box[3], qy, m.ay, m.by);
}

// A rounded rectangle's coverage: the pixel's area within it (roundedArea), by quarters of the pixel within a corner of
// a radius below kTightCorner pixels, or whether its center is within it, if `aliased`.
float roundedCover(const PrDrawStreamRounded& s, float px, float py, const Measure& m, bool aliased) {
    if (aliased) {
        float nx = 0;
        float ny = 0;
        return roundedDistance(s, px, py, &nx, &ny) < 0 ? 1.0f : 0.0f;
    }
    const float radius = curvedRadius(s, px - s.box.lanes[0], py - s.box.lanes[1]);
    const float pixel = prF32Max(length2(m.ax, m.ay), length2(m.bx, m.by));
    if (!(radius > 0 && radius < kTightCorner * pixel))
        return roundedArea(s, px, py, m);
    const Measure quarter{.ax = m.ax * 0.5f, .ay = m.ay * 0.5f, .bx = m.bx * 0.5f, .by = m.by * 0.5f};
    float sum = 0;
    for (uint32_t k = 0; k < 4; ++k) {
        const float fx = (k & 1) != 0 ? 0.25f : -0.25f;
        const float fy = (k & 2) != 0 ? 0.25f : -0.25f;
        sum += roundedArea(s, px + m.ax * fx + m.bx * fy, py + m.ay * fx + m.by * fy, quarter);
    }
    return sum * 0.25f;
}

// The error function, within 5e-4 (Abramowitz and Stegun, 7.1.27).
float erf1(float x) {
    const float a = prF32Abs(x);
    float t = 1 + a * (0.278393f + a * (0.230389f + a * (0.000972f + a * 0.078108f)));
    t *= t;
    const float r = 1 - 1 / (t * t);
    return x < 0 ? -r : (x > 0 ? r : 0.0f);
}

float saturate(float v) {
    return prF32Clamp(v, 0, 1);
}

// The mass of the rows of a blurred box's band of corners from `lo` to `hi` of local y at (qx, qy), the point's
// distances from the box's center: four rows, each of the band's width at its middle.
float boxBand(const PrDrawStreamBoxShadow& s, float qx, float qy, float lo, float hi) {
    const float* blur = s.blur.lanes;
    const float a = prF32Max(lo, qy - blur[1]);
    const float b = prF32Min(hi, qy + blur[1]);
    if (!(b > a))
        return 0;
    const float k = blur[0];
    const float part = (b - a) * 0.25f;
    float sum = 0;
    for (uint32_t i = 0; i < 4; ++i) {
        const float y = a + part * float(i);
        const float below = erf1((y - qy) * k);
        const float above = erf1((y + part - qy) * k);
        const float t = saturate((prF32Abs(y + part * 0.5f) - blur[2]) / s.radii.y);
        const float width = s.shape.lanes[2] - s.radii.x * (1 - prF32Sqrt(1 - t * t));
        const float across = erf1((width - qx) * k) + erf1((width + qx) * k);
        sum += (above - below) * across;
    }
    return 0.25f * sum;
}

// The box blurred by a Gaussian at (px, py).
float boxBlurred(const PrDrawStreamBoxShadow& s, float px, float py) {
    const float qx = prF32Abs(px - s.shape.lanes[0]);
    const float qy = prF32Abs(py - s.shape.lanes[1]);
    const float k = s.blur.lanes[0];
    const float middle = s.blur.lanes[2];
    const float half = s.shape.lanes[2];
    float sum = 0.25f * (erf1((half - qx) * k) + erf1((half + qx) * k)) * (erf1((middle - qy) * k) + erf1((middle + qy) * k));
    if (s.radii.y > 0)
        sum += boxBand(s, qx, qy, middle, s.shape.lanes[3]) + boxBand(s, qx, qy, -s.shape.lanes[3], -middle);
    return saturate(sum);
}

// How far a side's edge lies in from the rectangle's at height `y`, by its corner above and below.
float roundedInset(const PrDrawStreamRounded& s, uint32_t upper, uint32_t lower, float y) {
    const float top = s.box.lanes[1] - s.box.lanes[3];
    const float bottom = s.box.lanes[1] + s.box.lanes[3];
    float inset = 0;
    const PrVec2 ru = s.radii[upper];
    if (ru.x > 0 && y < top + ru.y) {
        const float v = 1 - (y - top) / ru.y;
        inset = ru.x * (1 - prF32Sqrt(saturate(1 - v * v)));
    }
    const PrVec2 rl = s.radii[lower];
    if (rl.x > 0 && y > bottom - rl.y) {
        const float v = 1 - (bottom - y) / rl.y;
        inset = prF32Max(inset, rl.x * (1 - prF32Sqrt(saturate(1 - v * v))));
    }
    return inset;
}

// The shape blurred by a Gaussian at (px, py).
float roundedBlurred(const PrDrawStreamRoundedShadow& s, float px, float py) {
    const float* blur = s.blur.lanes;
    const float* box = s.shape.box.lanes;
    const float k = blur[0];
    const float left = box[0] - box[2];
    const float top = box[1] - box[3];
    const float right = box[0] + box[2];
    const float bottom = box[1] + box[3];
    float sum = 0;
    if (blur[3] > blur[2]) {
        sum = 0.25f * (erf1((right - px) * k) + erf1((px - left) * k)) * (erf1((blur[3] - py) * k) + erf1((py - blur[2]) * k));
    }
    const float bands[2][2] = {{top, blur[2]}, {blur[3], bottom}};
    for (uint32_t b = 0; b < 2; ++b) {
        const float lo = prF32Max(bands[b][0], py - blur[1]);
        const float hi = prF32Min(bands[b][1], py + blur[1]);
        if (!(hi > lo))
            continue;
        const float part = (hi - lo) * 0.25f;
        float band = 0;
        for (uint32_t i = 0; i < 4; ++i) {
            const float y = lo + part * float(i);
            const float below = erf1((y - py) * k);
            const float above = erf1((y + part - py) * k);
            const float t = y + part * 0.5f;
            const float l = left + roundedInset(s.shape, 0, 3, t);
            const float r = right - roundedInset(s.shape, 1, 2, t);
            band += (above - below) * (erf1((r - px) * k) + erf1((px - l) * k));
        }
        sum += 0.25f * band;
    }
    return saturate(sum);
}

// A box shadow's coverage (prDrawPlanShadowCoverage): its shape, sharp or blurred, outside its caster, or for an inset
// shadow within its caster and outside the shape.
float shadowCover(const uint8_t* record, uint32_t kind, float px, float py, const Measure& m) {
    const bool inset = (kind & kPrDrawStreamCoverInvert) != 0;
    float value = 0;
    float cut = inset ? 1.0f : 0.0f;
    if ((kind & kPrDrawStreamCoverBox) != 0) {
        PrDrawStreamBoxShadow s;
        prMemCopy(&s, record, sizeof(s));
        value = s.blur.lanes[0] > 0 ? boxBlurred(s, px, py) : boxCoverage(s.shape.lanes, s.radii.x, s.radii.y, px, py, m);
        if ((kind & kPrDrawStreamCoverUncut) == 0)
            cut = boxCoverage(s.caster.lanes, s.casterRadii.x, s.casterRadii.y, px, py, m);
    } else {
        PrDrawStreamRoundedShadow s;
        prMemCopy(&s, record, sizeof(s));
        value = s.blur.lanes[0] > 0 ? roundedBlurred(s, px, py) : roundedCover(s.shape, px, py, m, false);
        if ((kind & kPrDrawStreamCoverUncut) == 0)
            cut = roundedCover(s.caster, px, py, m, false);
    }
    return inset ? (1 - value) * cut : value * (1 - cut);
}

// A clip's wedge's coverage: the part of the pixel on the positive side of the line of the quarter that holds its
// center, or all of it if the quarter reaches and keeps any of it.
float wedgeCover(const PrDrawStreamWedge& w, float px, float py, const Measure& m) {
    const uint32_t quarter = py < w.split.y ? (px < w.split.x ? 0u : 1u) : (px < w.split.x ? 3u : 2u);
    const float* line = w.lines[quarter];
    const float kept = halfPlaneArea(line[0] * px + line[1] * py + line[2], line[0] * m.ax + line[1] * m.ay,
        line[0] * m.bx + line[1] * m.by);
    return ((w.reaching >> quarter) & 1u) != 0 && kept > 0 ? 1.0f : kept;
}

// ---------------------------------------------------------------------------------------------------------------------
// Spans

// What draws an instance's spans: the pass, its instance, where its pixels lie in the stream's, and its paint's view or
// ramp, which paint each pixel a color of its own.
struct Drawn {
    const DrawCpuStream& s;
    const PrDrawStreamInstanceQuad& q;
    const DrawCpuView* PR_NULLABLE view;
    PrIVec2 shift;                  // what moves a pixel of the surface into its paint's view's
    const PrDrawStreamRampRecord* PR_NULLABLE ramp;
    const DrawCpuImage* PR_NULLABLE image;
    const PrDrawStreamSampleRecord* PR_NULLABLE sample; // an image's record, whose map spans take if not affine
    float limit;                                        // an image's brightest color, or zero
    bool clipsTexels;                                   // an image drawn into 8 bits, which clip each texel to [0, 1]
                                                        // as it is read

    bool painted() const { return view != nullptr || ramp != nullptr || image != nullptr; }
};

// The extend that a sampler's address mode (PrDrawStreamAddress) repeats an image by.
PrDrawExtend extendOf(uint32_t address) {
    if (address == PrDrawStreamAddress_Repeat)
        return PrDrawExtend_Repeat;
    return address == PrDrawStreamAddress_Mirror ? PrDrawExtend_Reflect : PrDrawExtend_Pad;
}

// Prepares the sampling of an Image paint's record, as the Generic program samples its texture: the record maps the
// stream's pixels to the homogeneous points of the stream's image's texels from (0, 0) to (1, 1), or of a view's
// surface's pixels, which its sampler extends. A map that is not affine is left in `r`, moved to the surface's pixels,
// for each span to map its pixels through (placeSpan). Returns false if it paints nothing.
bool prepareImage(const DrawCpuStream& s, PrDrawStreamSampleRecord& r, DrawCpuImage& out, float* limit) {
    const bool affine = r.dx[2] == 0 && r.dy[2] == 0;
    if (affine && !(r.uv[2] != 0))
        return false;
    const uint32_t address = r.sampler % kPrDrawStreamAnisotropicSamplers;
    DrawCpuImageSource source{
        .tileX = extendOf(address / PrDrawStreamAddress_Count),
        .tileY = extendOf(address % PrDrawStreamAddress_Count),
    };
    // Copies that are each filtered on their own extend as their record says, through a sampler that clamps.
    if (r.copies != 0) {
        auto extend = [](uint32_t copies, uint32_t repeat, uint32_t reflect) {
            if ((copies & reflect) != 0)
                return PrDrawExtend_Reflect;
            return (copies & repeat) != 0 ? PrDrawExtend_Repeat : PrDrawExtend_Pad;
        };
        source.tileX = extend(r.copies, kPrDrawStreamCopiesRepeatX, kPrDrawStreamCopiesReflectX);
        source.tileY = extend(r.copies, kPrDrawStreamCopiesRepeatY, kPrDrawStreamCopiesReflectY);
        source.tileFlags = PrDrawTileFlag_Clamped;
    }
    *limit = 0;
    if ((r.texture & kPrDrawStreamImageView) != 0) {
        // A view's surface's pixels, read as its sampler filters them.
        const uint32_t slot = r.texture & ~kPrDrawStreamImageView;
        if (slot == 0 || slot > s.viewCount || s.viewTextures == nullptr || s.viewTextures[slot - 1] == nullptr ||
                s.views == nullptr || s.views[slot - 1] == nullptr || s.views[slot - 1]->pixels == nullptr)
            return false;
        source.texture = s.viewTextures[slot - 1];
        const DrawCpuLevel& level = source.texture->levels[0];
        source.texels = PrRect{0, 0, float(level.width), float(level.height)};
        source.tile = prRectFromIRect(s.views[slot - 1]->pixels->box);
        source.sampling = PrDrawSampling_Linear;
        if (r.sampler >= kPrDrawStreamNearestSamplers)
            source.sampling = PrDrawSampling_Nearest;
        else if (r.sampler >= kPrDrawStreamAnisotropicSamplers)
            source.sampling = PrDrawSampling_Mipmap;
    } else {
        if (s.images == nullptr || r.texture >= s.data.imageCount || s.images[r.texture] == nullptr)
            return false;
        const PrDrawStreamImage& image = *prDrawStreamImage(s.stream, s.data.images[r.texture]);
        source.texture = s.images[r.texture];
        source.texels = image.texels;
        source.tile = PrRect{0, 0, 1, 1};
        source.sampling = image.sampling;
        *limit = image.limit;
    }
    if (!affine)
        return drawCpuImagePrepare(out, source, nullptr);
    const float z = r.uv[2];
    const PrAffine2 toBrush{r.dx[0] / z, r.dx[1] / z, r.dy[0] / z, r.dy[1] / z, r.uv[0] / z, r.uv[1] / z};
    return drawCpuImagePrepare(out, source, &toBrush);
}

// Writes the point of an Image paint's texture at the center of each of `count` pixels of row `y` from `x`, through its
// record's map `r` (prepareImage), NaN where the pixel maps behind the eye, and with `footprints`, each pixel's
// footprint there.
void placeSpan(const PrDrawStreamSampleRecord& r, int32_t x, int32_t y, uint32_t count, PrVec2* points,
        DrawCpuFootprint* PR_NULLABLE footprints) {
    auto map = [&](float px, float py, PrVec2* out) {
        const float w = r.uv[2] + r.dx[2] * px + r.dy[2] * py;
        if (!(w > 0))
            return false;
        *out = PrVec2{(r.uv[0] + r.dx[0] * px + r.dy[0] * py) / w, (r.uv[1] + r.dx[1] * px + r.dy[1] * py) / w};
        return true;
    };
    const float cy = float(y) + 0.5f;
    for (uint32_t i = 0; i < count; ++i) {
        const float cx = float(x + int32_t(i)) + 0.5f;
        PrVec2 mapped{};
        PrVec2 right{};
        PrVec2 below{};
        bool reached = map(cx, cy, &mapped);
        if (reached && footprints != nullptr)
            reached = map(cx + 1, cy, &right) && map(cx, cy + 1, &below);
        points[i] = reached ? mapped : PrVec2{kPrF32Nan, kPrF32Nan};
        if (footprints != nullptr)
            footprints[i] = reached ? DrawCpuFootprint{right - mapped, below - mapped} : DrawCpuFootprint{};
    }
}

// Writes the gradient's parameter at the point (bx, by) of brush space, before it extends, from its record's parameters
// `g` and its form (PrDrawStreamRampRecord::form), to `t`, as the Generic program's gradientParameter does. Returns
// false where it paints nothing: outside a radial gradient's cone.
bool gradientParameter(uint32_t form, float bx, float by, const float* g, float* t) {
    *t = 0;
    switch (form / PrDrawStreamGradientExtend_Count) {
        case PrDrawStreamGradient_Linear: {
            const float dx = bx - g[0];
            const float dy = by - g[1];
            const float ax = dx + (prF32Abs(dx) - dx) * g[4];
            const float ay = dy + (prF32Abs(dy) - dy) * g[4];
            *t = ax * g[2] + ay * g[3];
            return true;
        }
        case PrDrawStreamGradient_Radial:
        case PrDrawStreamGradient_Focal: {
            // The larger t whose circle, of center start + t cd and radius r0 + t dr, holds the point with a radius not
            // below zero: a root of a t^2 - 2 bb t + c.
            const float r0 = g[2];
            const float cx = g[3] - g[0];
            const float cy = g[4] - g[1];
            const float dr = g[5] - r0;
            const float px = bx - g[0];
            const float py = by - g[1];
            const float bb = px * cx + py * cy + r0 * dr;
            const float c = px * px + py * py - r0 * r0;
            if (form / PrDrawStreamGradientExtend_Count == PrDrawStreamGradient_Focal) {
                *t = c / (2 * bb);
                return bb != 0 && r0 + *t * dr >= 0;
            }
            const float a = cx * cx + cy * cy - dr * dr;
            const float discriminant = bb * bb - a * c;
            const float root = prF32Sqrt(prF32Max(discriminant, 0));
            const float t1 = (bb + root) / a;
            const float t2 = (bb - root) / a;
            const float larger = prF32Max(t1, t2);
            const float smaller = prF32Min(t1, t2);
            *t = r0 + larger * dr >= 0 ? larger : smaller;
            return discriminant >= 0 && r0 + *t * dr >= 0;
        }
        default: {
            const float turn = (prF32Atan2(by - g[1], bx - g[0]) - g[2]) / (2 * 3.14159265358979f);
            *t = turn - prF32Floor(turn);
            return true;
        }
    }
}

// The parameter extended into [-1, 2] by Pad, or into [0, 1] by Repeat and Reflect, as the Generic program's
// extendedParameter does.
float extendedParameter(uint32_t form, float t) {
    switch (form % PrDrawStreamGradientExtend_Count) {
        case PrDrawStreamGradientExtend_Repeat:
            if (!prF32IsFinite(t) && !prF32IsNan(t))
                return t > 0 ? 1.0f : 0.0f;
            return t - prF32Floor(t);
        case PrDrawStreamGradientExtend_Reflect: {
            if (!prF32IsFinite(t) && !prF32IsNan(t))
                return t > 0 ? 1.0f : 0.0f;
            const float m = t - 2 * prF32Floor(t / 2);
            return m > 1 ? 2 - m : m;
        }
        default: return prF32Clamp(t, -1, 2);
    }
}

// Writes the colors of the instance's paint at `count` pixels of row `y` from `x`, in the surface's pixels, to a span's
// planes: its view's texels, or its ramp's color at the gradient's parameter at each pixel's center.
template <typename L>
void paintColors(const Drawn& d, int32_t x, int32_t y, uint32_t count, DrawCpuColors<L>& out) {
    if (d.view != nullptr) {
        drawCpuViewColors(*d.view, x + d.shift.x, y + d.shift.y, count, out);
        return;
    }
    if (d.image != nullptr) {
        if (d.image->affine) {
            drawCpuImageSpan<L>(*d.image, x, y, nullptr, nullptr, count, out);
        } else {
            PrVec2 points[kDrawCpuSpan];
            DrawCpuFootprint footprints[kDrawCpuSpan];
            const bool levels = d.image->source.sampling == PrDrawSampling_Mipmap;
            placeSpan(*d.sample, x, y, count, points, levels ? footprints : nullptr);
            drawCpuImageSpan<L>(*d.image, x, y, points, levels ? footprints : nullptr, count, out);
        }
        if constexpr (isSame<L, DrawCpuHighp>) {
            if (d.clipsTexels) {
                for (uint32_t i = 0; i < count; i += kDrawCpuChunk) {
                    for (uint32_t k = 0; k < 4; ++k)
                        L::store(out.planes[k] + i, L::least(L::most(L::load(out.planes[k] + i), L::zero()), L::one()));
                }
            }
            if (d.limit > 0) {
                for (uint32_t i = 0; i < count; ++i) {
                    const float a = out.planes[3][i];
                    if (!(a > 0))
                        continue;
                    const PrColor straight = prColorLimit(
                        PrColor{out.planes[0][i] / a, out.planes[1][i] / a, out.planes[2][i] / a, a}, d.limit);
                    out.planes[0][i] = straight.r * a;
                    out.planes[1][i] = straight.g * a;
                    out.planes[2][i] = straight.b * a;
                }
            }
        }
        return;
    }
    const PrDrawStreamRampRecord& g = *d.ramp;
    const float(*m)[3] = g.toBrush.m;
    const float py = float(y) + 0.5f;
    for (uint32_t i = 0; i < count; ++i) {
        const float px = float(x + int32_t(i)) + 0.5f;
        const float hx = m[0][0] * px + m[0][1] * py + m[0][2];
        const float hy = m[1][0] * px + m[1][1] * py + m[1][2];
        const float hz = m[2][0] * px + m[2][1] * py + m[2][2];
        float t = 0;
        PrColor c{};
        if (gradientParameter(g.form, hx / hz, hy / hz, g.gradient, &t))
            c = prDrawStreamRampColor(d.s.stream, d.s.data.ramps[g.ramp], extendedParameter(g.form, t));
        const float rgba[4] = {c.r, c.g, c.b, c.a};
        for (uint32_t k = 0; k < 4; ++k)
            out.planes[k][i] = L::fromUnit(rgba[k]);
    }
}

// Multiplies the `count` coverages of row `y` from `x`, in the surface's pixels, by cover `c`'s. Returns false if they
// are all zero.
bool multiplyCover(const DrawCpuStream& s, const PrDrawStreamCoverRef& c, int32_t x, int32_t y, uint32_t count,
        float* coverage) {
    const uint32_t kind = c.kind & kPrDrawStreamCoverKind;
    const bool aliased = (c.kind & kPrDrawStreamCoverAliased) != 0;
    // The point of the pixel's center.
    const float py = float(y) + 0.5f;
    const float px0 = float(x) + 0.5f;
    if (kind == PrDrawStreamCover_Cell && c.source == kDrawCpuWhite)
        return true;
    if (kind == PrDrawStreamCover_Cell) {
        // The texel of the pass's coverage texture that the cover names, within its cell.
        if (c.source == 0 || s.cells == nullptr)
            return false;
        const int32_t ty = y + c.texel.y;
        const int32_t tx0 = x + c.texel.x;
        if (ty < 0 || tx0 < 0)
            return false;
        const uint32_t side = kPrDrawStreamTileSide;
        const uint32_t row =
            uint32_t(ty) / side * kPrDrawStreamCellsAcross + (c.source - 1) * kPrDrawStreamTextureCells;
        const uint32_t within = uint32_t(ty) % side * side;
        bool any = false;
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t tx = uint32_t(tx0) + i;
            const uint32_t cell = row + tx / side;
            float t = cell < s.cellCount ? s.cells[cell * kDrawCpuCellFloats + within + tx % side] : 0.0f;
            if (aliased)
                t = t >= 0.5f ? 1.0f : 0.0f;
            coverage[i] *= t;
            any = any || coverage[i] > 0;
        }
        return any;
    }
    if (kind == PrDrawStreamCover_Page) {
        if (c.source == 0 || s.pages == nullptr || c.source > s.pageCount)
            return false;
        const PrPixelView& page = s.pages[c.source - 1].texels;
        const int32_t ty = y + c.texel.y;
        const int32_t tx = x + c.texel.x;
        if (page.data == nullptr || ty < 0 || ty >= int32_t(page.extent.y) || tx < 0 ||
                tx + int32_t(count) > int32_t(page.extent.x))
            return false;
        const uint8_t* row = page.data + size_t(ty) * page.stride + size_t(tx);
        bool any = false;
        for (uint32_t i = 0; i < count; ++i) {
            float t = float(row[i]) * (1.0f / 255);
            if (aliased)
                t = t >= 0.5f ? 1.0f : 0.0f;
            coverage[i] *= t;
            any = any || coverage[i] > 0;
        }
        return any;
    }
    if (kind == PrDrawStreamCover_View) {
        // The view's alpha at the pixel, which a surface of one channel holds in its one.
        if (c.source == 0 || c.source > s.viewCount || s.views == nullptr || s.views[c.source - 1] == nullptr)
            return false;
        DrawCpuColors<DrawCpuHighp> colors;
        drawCpuViewColors(*s.views[c.source - 1], x, y, count, colors);
        bool any = false;
        for (uint32_t i = 0; i < count; ++i) {
            coverage[i] *= saturate(colors.planes[3][i]);
            any = any || coverage[i] > 0;
        }
        return any;
    }
    if (kind != PrDrawStreamCover_Rounded && kind != PrDrawStreamCover_Ring && kind != PrDrawStreamCover_Shadow &&
            kind != PrDrawStreamCover_Wedge)
        return false;
    const uint8_t* record = s.records + (c.source - s.data.recordBase);
    PrDrawStreamShapeFrame frame;
    prMemCopy(&frame, record, sizeof(frame));
    const PrAffine2& f = frame.fromSurface;
    const Measure m{.ax = f.a, .ay = f.b, .bx = f.c, .by = f.d};
    record += sizeof(PrDrawStreamShapeFrame);
    PrDrawStreamRounded outer{};
    PrDrawStreamRounded inner{};
    PrDrawStreamWedge wedge{};
    if (kind == PrDrawStreamCover_Rounded || kind == PrDrawStreamCover_Ring)
        prMemCopy(&outer, record, sizeof(outer));
    if (kind == PrDrawStreamCover_Ring)
        prMemCopy(&inner, record + sizeof(PrDrawStreamRounded), sizeof(inner));
    if (kind == PrDrawStreamCover_Wedge)
        prMemCopy(&wedge, record, sizeof(wedge));
    const bool invert = (c.kind & kPrDrawStreamCoverInvert) != 0;
    bool any = false;
    for (uint32_t i = 0; i < count; ++i) {
        if (!(coverage[i] > 0))
            continue;
        const float pixelX = px0 + float(i);
        const float lx = f.a * pixelX + f.c * py + f.e;
        const float ly = f.b * pixelX + f.d * py + f.f;
        float t = 0;
        if (kind == PrDrawStreamCover_Shadow) {
            t = shadowCover(record, c.kind, lx, ly, m);
        } else if (kind == PrDrawStreamCover_Wedge) {
            t = wedgeCover(wedge, lx, ly, m);
        } else {
            t = roundedCover(outer, lx, ly, m, aliased);
            if (kind == PrDrawStreamCover_Ring)
                t = saturate(t - roundedCover(inner, lx, ly, m, aliased));
            if (invert)
                t = 1 - t;
        }
        coverage[i] *= t;
        any = any || coverage[i] > 0;
    }
    return any;
}

// Composites the instance's span of `count` pixels of row `y` from `x`, by its paint and color, times `mask`, its
// paint's mask, if it has one, through `bytes`, its coverage, or whole with none.
template <typename L>
void compositeSpan(const Drawn& d, const DrawCpuPixels& target, int32_t x, int32_t y, uint32_t count,
        const uint8_t* PR_NULLABLE bytes, const float* PR_NULLABLE mask, const DrawCpuComposite& how, DrawCpuColors<L>& colors) {
    using V = typename L::V;
    const PrColor c = prColorFromColor16(d.q.color);
    const float rgba[4] = {c.r, c.g, c.b, c.a};
    DrawCpuSource<L> source{};
    if (!d.painted() && mask == nullptr) {
        for (uint32_t k = 0; k < 4; ++k)
            source.color[k] = L::fromUnit(rgba[k]);
    } else if (!d.painted()) {
        for (uint32_t k = 0; k < 4; ++k) {
            for (uint32_t j = 0; j < count; ++j)
                colors.planes[k][j] = L::fromUnit(rgba[k] * mask[j]);
        }
        source.colors = &colors;
    } else {
        paintColors(d, x, y, count, colors);
        if (mask != nullptr) {
            for (uint32_t k = 0; k < 4; ++k) {
                for (uint32_t j = 0; j < count; ++j)
                    colors.planes[k][j] = typename L::Scalar(float(colors.planes[k][j]) * mask[j]);
            }
        }
        for (uint32_t k = 0; k < 4; ++k) {
            if (rgba[k] == 1)
                continue;
            const V factor = L::splat(L::fromUnit(rgba[k]));
            for (uint32_t j = 0; j < count; j += kDrawCpuChunk)
                L::store(colors.planes[k] + j, L::mul(L::load(colors.planes[k] + j), factor));
        }
        source.colors = &colors;
    }
    drawCpuCompositeSpan(target, x, y, count, source, bytes, how);
}

// Writes the instance's color times its coverage over the span, replacing what lies there: Opaque and Write.
void replaceSpan(const Drawn& d, const DrawCpuPixels& target, int32_t x, int32_t y, uint32_t count,
        const float* PR_NULLABLE coverage, DrawCpuColors<DrawCpuHighp>& colors) {
    const PrColor c = prColorFromColor16(d.q.color);
    const float rgba[4] = {c.r, c.g, c.b, c.a};
    if (d.painted())
        paintColors(d, x, y, count, colors);
    float out[4 * kDrawCpuSpan];
    for (uint32_t i = 0; i < count; ++i) {
        const float cover = coverage != nullptr ? coverage[i] : 1.0f;
        for (uint32_t k = 0; k < 4; ++k) {
            const float paint = d.painted() ? colors.planes[k][i] : 1.0f;
            out[4 * i + k] = paint * rgba[k] * cover;
        }
    }
    drawCpuWriteFloats(target, x, y, count, out);
}

// Draws one instance over `box`, the part of its quad in the band, in the surface's pixels.
void drawInstance(const DrawCpuStream& s, PrDrawStreamMode mode, const PrDrawStreamInstanceQuad& q, const DrawCpuPixels& target,
        PrIRect box, DrawCpuStreamScratch& scratch) {
    Drawn d{
        .s = s,
        .q = q,
        .view = nullptr,
        .shift = PrIVec2{0, 0},
        .ramp = nullptr,
        .image = nullptr,
        .sample = nullptr,
        .clipsTexels = drawCpuIsLowp(target.format),
    };
    // A Read instance composites by its facts, and one of an operator that changes what it does not cover reads its
    // view and its paint's mask as transparent past their boxes.
    const bool read = mode == PrDrawStreamMode_Read;
    DrawCpuComposite how{
        .op = PrDrawComposite(mode == PrDrawStreamMode_Add ? PrDrawComposite_Lighter : PrDrawComposite_SourceOver),
        .blend = PrDrawBlendMode_Normal,
    };
    if (read) {
        how = DrawCpuComposite{
            .op = PrDrawComposite((q.facts >> kPrDrawStreamReadOpShift) & 0xf),
            .blend = PrDrawBlendMode((q.facts >> kPrDrawStreamReadModeShift) & 0x1f),
            .knockout = (q.facts & kPrDrawStreamReadKnockout) != 0,
            .linear = (q.facts & kPrDrawStreamReadLinear) != 0,
        };
    }
    const bool beyond = read && (how.knockout || prDrawCompositeIsUnbounded(how.op));
    PrDrawStreamRampRecord ramp;
    DrawCpuImage image{};
    PrDrawStreamSampleRecord sample;
    if (q.paint == PrDrawStreamPaintForm_Image) {
        prMemCopy(&sample, s.records + (q.paintAt - s.data.recordBase), sizeof(sample));
        if (!prepareImage(s, sample, image, &d.limit))
            return;
        d.image = &image;
        d.sample = &sample;
    } else if (q.paint == PrDrawStreamPaintForm_Ramp) {
        prMemCopy(&ramp, s.records + (q.paintAt - s.data.recordBase), sizeof(ramp));
        if (ramp.ramp >= s.data.rampCount)
            return;
        d.ramp = &ramp;
    } else if (q.paint == PrDrawStreamPaintForm_View) {
        PrDrawStreamViewRecord r;
        prMemCopy(&r, s.records + (q.paintAt - s.data.recordBase), sizeof(r));
        if (r.slot == 0 || r.slot > s.viewCount || s.views == nullptr || s.views[r.slot - 1] == nullptr)
            return;
        d.view = s.views[r.slot - 1];
        // The view's point of a pixel of the surface: the pixel, plus the shift.
        d.shift = r.shift;
        if ((r.flags & kPrDrawStreamViewBounded) != 0 && !beyond) {
            if (d.view->pixels == nullptr)
                return;
            box = prIRectIntersect(box, prIRectOffset(d.view->pixels->box, PrIVec2{-d.shift.x, -d.shift.y}));
        }
    } else if (q.paint != PrDrawStreamPaintForm_Color) {
        return;
    }
    if (prIRectIsEmpty(box))
        return;
    // Its covers of coverage, and for Read, those of its paint's mask, and the part of its pixels that its quad covers.
    uint32_t covers = 0;
    uint32_t masks = 0;
    for (const PrDrawStreamCoverRef& c : q.covers) {
        const uint32_t kind = c.kind & kPrDrawStreamCoverKind;
        const bool counts =
            kind != PrDrawStreamCover_None && !(kind == PrDrawStreamCover_Cell && c.source == kDrawCpuWhite);
        const bool paints = read && (c.kind & kPrDrawStreamCoverPaint) != 0;
        covers += counts && !paints ? 1 : 0;
        masks += counts && paints ? 1 : 0;
    }
    const float part = read ? q.cover : 1.0f;
    if (part < 1)
        ++covers;
    const PrColor color = prColorFromColor16(q.color);
    const bool replaces = mode == PrDrawStreamMode_Opaque || mode == PrDrawStreamMode_Write;
    if (replaces && covers == 0 && !d.painted() && color.a >= 1) {
        const float rgba[4] = {color.r, color.g, color.b, color.a};
        drawCpuFill(target, box, rgba);
        return;
    }
    const bool unit = color.r >= 0 && color.g >= 0 && color.b >= 0 && color.a >= 0 && color.r <= 1 && color.g <= 1 &&
        color.b <= 1 && color.a <= 1;
    // An image is read in 8 bits where its texels are, unlimited and not upscaled.
    const bool lowImage = d.image == nullptr ||
        (d.limit == 0 && !d.image->source.texture->planar && d.image->source.sampling != PrDrawSampling_Cubic);
    const bool lowp = unit && masks == 0 && drawCpuIsLowp(target.format) && drawCpuCompositeIsLowp(how) && d.ramp == nullptr &&
        (d.view == nullptr || drawCpuViewIsLowp(*d.view)) && lowImage;
    for (int32_t y = box.top; y < box.bottom; ++y) {
        for (int32_t x = box.left; x < box.right; x += int32_t(kDrawCpuSpan)) {
            const uint32_t n = uint32_t(box.right - x < int32_t(kDrawCpuSpan) ? box.right - x : int32_t(kDrawCpuSpan));
            float* coverage = nullptr;
            float* mask = nullptr;
            if (covers != 0) {
                coverage = scratch.coverage;
                for (uint32_t i = 0; i < n; ++i)
                    coverage[i] = part;
                bool any = true;
                for (const PrDrawStreamCoverRef& c : q.covers) {
                    const bool paints = read && (c.kind & kPrDrawStreamCoverPaint) != 0;
                    if ((c.kind & kPrDrawStreamCoverKind) != PrDrawStreamCover_None && !paints)
                        any = any && multiplyCover(s, c, x, y, n, coverage);
                }
                if (!any)
                    continue;
            }
            if (masks != 0) {
                mask = scratch.mask;
                for (uint32_t i = 0; i < n; ++i)
                    mask[i] = 1;
                for (const PrDrawStreamCoverRef& c : q.covers) {
                    if ((c.kind & kPrDrawStreamCoverPaint) != 0 && !multiplyCover(s, c, x, y, n, mask)) {
                        for (uint32_t i = 0; i < n; ++i)
                            mask[i] = 0;
                    }
                }
            }
            if (replaces) {
                replaceSpan(d, target, x, y, n, coverage, scratch.highp);
                continue;
            }
            uint8_t* bytes = nullptr;
            if (coverage != nullptr) {
                bytes = scratch.bytes;
                for (uint32_t i = 0; i < n; ++i)
                    bytes[i] = uint8_t(saturate(coverage[i]) * 255 + 0.5f);
            }
            if (lowp)
                compositeSpan<DrawCpuLowp>(d, target, x, y, n, bytes, nullptr, how, scratch.lowp);
            else
                compositeSpan<DrawCpuHighp>(d, target, x, y, n, bytes, mask, how, scratch.highp);
        }
    }
}

} // namespace

void drawCpuStreamCells(const PrDrawStreamPassData& pass, float* out) {
    for (uint32_t i = 0; i < pass.cellCount; ++i) {
        const PrDrawStreamTileCell& cell = pass.cells[i];
        const uint32_t height = cell.shape & kPrDrawStreamTileHeight;
        const uint32_t factor = cell.shape >> kPrDrawStreamTileKindShift;
        prMemZero(out, kDrawCpuCellFloats * sizeof(float));
        if (factor == PrDrawStreamCellFactor_Dense)
            prMemCopy(out, pass.tiles + cell.first, kDrawCpuCellFloats * sizeof(float));
        else
            prDrawStreamTileCoverage(pass.tiles + cell.first, height, factor == PrDrawStreamCellFactor_EvenOdd, out);
        out += kDrawCpuCellFloats;
    }
}

void drawCpuStreamBand(const DrawCpuStream& s, const DrawCpuPixels& target, PrIRect rows, DrawCpuStreamScratch& scratch) {
    rows = prIRectIntersect(rows, target.box);
    for (uint32_t k = 0; k < s.data.runCount; ++k) {
        const PrDrawStreamRun& run = s.data.runs[k];
        if (run.count == 0 || prIRectIsEmpty(prIRectIntersect(run.box, rows)))
            continue;
        const uint8_t* first = s.instances + s.firsts[k];
        const uint32_t bytes = prDrawStreamInstanceBytes(run.program);
        for (uint32_t i = 0; i < run.count; ++i) {
            PrDrawStreamInstanceQuad q;
            prDrawStreamInstanceRead(run.program, first + i * bytes, &q);
            const PrIRect quad{q.lo.x, q.lo.y, q.hi.x, q.hi.y};
            const PrIRect box = prIRectIntersect(quad, rows);
            if (!prIRectIsEmpty(box))
                drawInstance(s, run.mode, q, target, box, scratch);
        }
    }
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
