// Bounds of what draws.

#include "draw/src/draw_bounds.h"

#include "pr/draw_filter.h"
#include "pr/draw_glyph.h"
#include "pr/draw_lower.h"
#include "pr/float.h"
#include "pr/vec.h"

namespace pr_impl {

namespace {

// Returns the box of `r` mapped through `t`. A transform that only scales and moves maps a box to a box.
PrRect mappedBox(PrAffine2 t, PrRect r) {
    if (t.b != 0 || t.c != 0)
        return prAffine2MapRect(t, r);
    float x0 = r.left * t.a + t.e;
    float x1 = r.right * t.a + t.e;
    float y0 = r.top * t.d + t.f;
    float y1 = r.bottom * t.d + t.f;
    return PrRect{prF32Min(x0, x1), prF32Min(y0, y1), prF32Max(x0, x1), prF32Max(y0, y1)};
}

PrRect pointsBounds(const PrVec2* points, uint32_t count) {
    if (count == 0)
        return PrRect{0, 0, 0, 0};
    PrRect r{points[0].x, points[0].y, points[0].x, points[0].y};
    for (uint32_t i = 1; i < count; ++i) {
        r.left = prF32Min(r.left, points[i].x);
        r.top = prF32Min(r.top, points[i].y);
        r.right = prF32Max(r.right, points[i].x);
        r.bottom = prF32Max(r.bottom, points[i].y);
    }
    return r;
}

} // namespace

float drawStrokeReach(const PrDrawStroke* stroke) {
    // An aligned stroke is computed at twice the width, then cut.
    float reach = prPathStrokeReach(&stroke->shape);
    return stroke->align != PrDrawStrokeAlign_Center ? reach * 2 : reach;
}

PrRect drawGeometryBounds(const PrDrawGeometry* geometry) {
    const PrDrawGeometry& g = *geometry;
    switch (g.kind) {
        case PrDrawGeometryKind_Rect:
            return g.rect;
        case PrDrawGeometryKind_CornerRect:
            return g.cornerRect.rect;
        case PrDrawGeometryKind_Ellipse: {
            PrVec2 c = g.ellipse.center;
            PrVec2 r = g.ellipse.radii;
            return PrRect{c.x - r.x, c.y - r.y, c.x + r.x, c.y + r.y};
        }
        case PrDrawGeometryKind_Line: {
            const PrVec2 ends[2] = {g.line.start, g.line.end};
            return pointsBounds(ends, 2);
        }
        case PrDrawGeometryKind_Polyline:
            return pointsBounds(g.polyline->points, g.polyline->pointCount);
        case PrDrawGeometryKind_Path:
            return prPathTightBounds(g.path);
        default:
            return PrRect{0, 0, 0, 0};
    }
}

PrRect drawShapeBounds(const PrDrawGeometry* geometry, const PrDrawStroke* PR_NULLABLE stroke) {
    PrRect bounds = drawGeometryBounds(geometry);
    return stroke != nullptr ? prRectOutset(bounds, drawStrokeReach(stroke)) : bounds;
}

PrRect drawGlyphRunBounds(const PrFontGlyphRun* run) {
    if (run->glyphCount == 0)
        return PrRect{0, 0, 0, 0};
    PrFontMetrics metrics = prFontMetrics(run->font);
    // Glyphs without transforms of their own share the first glyph's transform, moved to each glyph's position.
    bool shared = run->transforms == nullptr;
    PrAffine2 base = prDrawGlyphTransform(run, 0);
    PrRect bounds{0, 0, 0, 0};
    for (uint32_t i = 0; i < run->glyphCount; ++i) {
        const PrFontGlyph& g = run->glyphs[i];
        float advance = prFontGlyphAdvance(run->font, g.id, 0);
        PrRect cell{0, -metrics.ascent, advance, metrics.descent};
        PrRect glyph = prRectUnion(cell, prFontGlyphBounds(run->font, g.id));
        PrAffine2 t = base;
        if (shared) {
            t.e = g.position.x;
            t.f = g.position.y;
        } else {
            t = prDrawGlyphTransform(run, i);
        }
        PrRect box = mappedBox(t, glyph);
        bounds = i == 0 ? box : prRectUnion(bounds, box);
    }
    return bounds;
}

PrRect drawGlyphsBounds(PrDrawItem item) {
    const PrDrawStroke* stroke = prDrawItemStroke(item);
    PrRect bounds = prDrawItemGlyphs(item)->bounds;
    return stroke != nullptr ? prRectOutset(bounds, drawStrokeReach(stroke)) : bounds;
}

PrDrawGlyphsFlags drawGlyphRunFlags(const PrFontGlyphRun* run) {
    const PrFont* font = run->font;
    if (!prFontHasColorGlyphs(font))
        return 0;
    for (uint32_t i = 0; i < run->glyphCount; ++i) {
        uint16_t id = run->glyphs[i].id;
        PrFontGlyphImage image;
        PrFontGlyphSvg svg;
        if (prFontGlyphHasColor(font, id) || prFontGlyphSvg(font, id, &svg) || prFontGlyphImage(font, id, 0, &image))
            return PrDrawGlyphsFlag_Painted;
    }
    return 0;
}

PrRect drawBorderBounds(const PrDrawBorder* border) {
    return border->shape.rect;
}

PrRect drawShadowBounds(const PrDrawShadow* shadow, float* reach) {
    const PrDrawShadow& s = *shadow;
    const PrRect& rect = s.shape.rect;
    *reach = 0;
    if (s.kind == PrDrawShadowKind_Inner)
        return rect;
    // A drop shadow paints within its shape, the caster offset and grown by the spread, and as far past it as its blur
    // reaches.
    float spread = prF32Max(s.spread, 0) + prDrawBlurReach(s.sigma);
    if (s.nonScaling) {
        *reach = spread + prF32Max(prF32Abs(s.offset.x), prF32Abs(s.offset.y));
        return rect;
    }
    return prRectOutset(prRectOffset(rect, s.offset), spread);
}

PrRect drawDecorationBounds(const PrDrawDecoration* decoration) {
    // How far the area reaches from the center line: half the thickness, the outer half of a double decoration's lines
    // a thickness away, or a wavy one's amplitude past that.
    const PrDrawDecoration& d = *decoration;
    float half = prF32Max(d.thickness, 0) / 2;
    if (d.style == PrDrawDecorationStyle_Double)
        half += prF32Max(d.thickness, 0);
    else if (d.style == PrDrawDecorationStyle_Wavy)
        half += prF32Abs(d.amplitude);
    return PrRect{d.origin.x, d.origin.y - half, d.origin.x + d.length, d.origin.y + half};
}

} // namespace pr_impl
