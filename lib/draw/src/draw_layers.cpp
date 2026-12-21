// Sizing the surfaces of layers, and what of a fill or a mask renders for the pixels that show.

#include "draw/src/draw_layers.h"

#include "pr/float.h"

namespace pr_impl {

float drawLayerResolution(float reach) {
    return reach > float(kDrawFilterMaxReach) ? float(kDrawFilterMaxReach) / reach : 1;
}

PrUVec2 drawLayerExtent(PrVec2 extent, PrVec2 scale, uint32_t limit) {
    float w = extent.x * scale.x;
    float h = extent.y * scale.y;
    if (!(w > 0) || !(h > 0) || !prF32IsFinite(w) || !prF32IsFinite(h) || limit == 0)
        return PrUVec2{0, 0};
    float fit = prF32Min(1, prF32Min(float(limit) / w, float(limit) / h));
    return PrUVec2{
        uint32_t(prF32Clamp(prF32Ceil(w * fit), 1, float(limit))),
        uint32_t(prF32Clamp(prF32Ceil(h * fit), 1, float(limit))),
    };
}

PrDrawImageFill drawImageFillWithin(const PrDrawImageFill* image, PrAffine2 toPixels, PrIRect visible) {
    PrDrawImageFill out = *image;
    PrDrawSampling kind = PrDrawSampling(image->sampling & PrDrawSamplingFlag_Kind);
    const PrRect& tile = image->tiles.tile;
    PrAffine2 inverse{};
    if (image->source.kind != PrDrawSourceKind_Picture || prRectIsEmpty(tile) || !prAffine2Invert(toPixels, &inverse))
        return out;
    // A picture renders at the largest scale from brush space to the pixels, in texels of that size.
    float scale = prAffine2MaxScale(toPixels);
    if (!(scale > 0) || !prF32IsFinite(scale))
        return out;
    // What the pixels read: their centers, and around them as far as the filter's taps reach, in texels. The kept part
    // reaches a pixel past the pixels, out to whole texels from its copy's corner.
    float reach = (kind == PrDrawSampling_Cubic ? 1.5f : 0.5f) / scale;
    PrRect centers{
        float(visible.left) + 0.5f, float(visible.top) + 0.5f, float(visible.right) - 0.5f,
        float(visible.bottom) - 0.5f,
    };
    PrRect reads = prAffine2MapRect(inverse, centers);
    reads = prRectOutset(reads, reach);
    PrRect within = prAffine2MapRect(inverse, prRectFromIRect(prIRectOutset(visible, kind == PrDrawSampling_Cubic ? 2 : 1)));
    // Keeps, along one axis, the part from `lo` to `hi` of the copy of the tile that holds what is read, from `readLo`
    // to `readHi`, and writes the copy's start to `copy`. Returns false if the axis stays whole. A kept part of no
    // length paints nothing. A read that strays into the next copy by rounding alone, by a millionth of a period,
    // counts as within the copy.
    auto keep = [&](float readLo, float readHi, float lo, float hi, float start, float size, float spacing,
            PrDrawExtend mode, float* keptLo, float* keptHi, float* copy) {
        bool repeats = mode == PrDrawExtend_Repeat || mode == PrDrawExtend_Reflect;
        float slack = (size + spacing) * 1e-6f;
        *copy = start;
        if (repeats) {
            float at = prF32Floor((readLo + slack - start) / (size + spacing));
            if (!prF32IsFinite(at) || (mode == PrDrawExtend_Reflect && prF32Floor(at / 2) * 2 != at))
                return false;
            *copy = start + at * (size + spacing);
        }
        if (mode != PrDrawExtend_None && (readLo + slack < *copy || readHi - slack > *copy + size))
            return false;
        lo = *copy + prF32Floor((lo - *copy) * scale) / scale;
        hi = *copy + prF32Ceil((hi - *copy) * scale) / scale;
        *keptLo = prF32Max(lo, *copy);
        *keptHi = prF32Min(hi, *copy + size);
        return *keptLo > *copy || *keptHi < *copy + size;
    };
    const PrDrawTiles& tiles = image->tiles;
    const PrRect& rect = image->source.rect;
    float x0 = 0;
    float x1 = 0;
    float y0 = 0;
    float y1 = 0;
    float copyX = 0;
    float copyY = 0;
    bool keepsX = keep(reads.left, reads.right, within.left, within.right, tile.left, prRectWidth(tile),
        tiles.spacing.x, tiles.x, &x0, &x1, &copyX);
    bool keepsY = keep(reads.top, reads.bottom, within.top, within.bottom, tile.top, prRectHeight(tile),
        tiles.spacing.y, tiles.y, &y0, &y1, &copyY);
    if ((keepsX && !(x1 > x0)) || (keepsY && !(y1 > y0))) {
        // Nothing of the fill can show, and a fill over no tile paints nothing.
        out.tiles.tile = PrRect{};
        out.source.rect = PrRect{};
        return out;
    }
    // The tile shows the source's rect, so the kept part of a copy shows the same part of the rect.
    float sx = prRectWidth(rect) / prRectWidth(tile);
    float sy = prRectHeight(rect) / prRectHeight(tile);
    if (keepsX) {
        out.tiles.tile.left = x0;
        out.tiles.tile.right = x1;
        out.source.rect.left = rect.left + (x0 - copyX) * sx;
        out.source.rect.right = rect.left + (x1 - copyX) * sx;
        out.tiles.x = PrDrawExtend_None;
    }
    if (keepsY) {
        out.tiles.tile.top = y0;
        out.tiles.tile.bottom = y1;
        out.source.rect.top = rect.top + (y0 - copyY) * sy;
        out.source.rect.bottom = rect.top + (y1 - copyY) * sy;
        out.tiles.y = PrDrawExtend_None;
    }
    return out;
}

PrDrawMask drawMaskWithin(const PrDrawMask* mask, PrAffine2 toPixels, PrIRect visible) {
    PrDrawMask out = *mask;
    const PrDrawBrush& brush = mask->brush;
    if (brush.kind != PrDrawBrushKind_Image || brush.space != PrDrawBrushSpace_User)
        return out;
    // The brush's transform maps brush space, where the tile lies, to the layer's space, and `toPixels` maps that to
    // the layer's pixels.
    out.brush.image = drawImageFillWithin(&brush.image, prAffine2Concat(brush.transform, toPixels), visible);
    return out;
}

} // namespace pr_impl
