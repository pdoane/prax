// Drawing: the vocabulary's values and predicates.

#include "pr/draw.h"

#include "pr/float.h"
#include "pr/vec.h"

#include "draw/src/draw_list.h"

namespace pr_impl {

namespace {

PrDrawBrush gradient(PrDrawBrushKind kind, const PrDrawColorStop* stops, uint32_t stopCount) {
    PrDrawBrush brush = prDrawBrushDefault(kind);
    brush.stops = stops;
    brush.stopCount = stopCount;
    return brush;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

bool prDrawCompositeIsUnbounded(PrDrawComposite composite) {
    switch (composite) {
        case PrDrawComposite_Clear:
        case PrDrawComposite_Copy:
        case PrDrawComposite_SourceIn:
        case PrDrawComposite_SourceOut:
        case PrDrawComposite_DestinationIn:
        case PrDrawComposite_DestinationAtop:
            return true;
        default:
            return false;
    }
}

bool prDrawCompositeReadsDestination(PrDrawComposite composite, PrDrawBlendMode blend, bool clamped) {
    if (blend != PrDrawBlendMode_Normal)
        return true;
    return composite != PrDrawComposite_SourceOver && composite != PrDrawComposite_Lighter &&
        !(clamped && composite == PrDrawComposite_PlusLighter);
}

PrDrawSource prDrawSourceList(PrDrawList* list, PrRect rect) {
    PrDrawSource source{};
    drawListFreeze(list);
    source.kind = PrDrawSourceKind_List;
    source.rect = rect;
    source.list = list;
    return source;
}

PrDrawSource prDrawSourceTexture(const PrTexture* texture, PrRect rect, PrTextureOrientationFlags orientation) {
    PrDrawSource source{};
    source.kind = PrDrawSourceKind_Texture;
    source.orientation = orientation;
    source.rect = rect;
    source.texture = texture;
    return source;
}

bool prDrawSourceSampled(PrDrawSource source, PrDrawSampled* out) {
    PR_ASSERT(source.kind == PrDrawSourceKind_Texture);
    prTextureView(source.texture, &out->view);
    // A source names one layer of its texture, the first.
    PR_ASSERT(out->view.layer == 0);
    out->rect = prTextureViewRect(&out->view, source.rect, source.orientation);
    return out->view.texture.id != 0;
}

bool prDrawSourceIsValid(PrDrawSource source) {
    if (prRectIsEmpty(source.rect))
        return false;
    switch (source.kind) {
        case PrDrawSourceKind_List: return source.list != nullptr;
        case PrDrawSourceKind_Texture: return source.texture != nullptr;
    }
    return false;
}

PrUVec2 prDrawSourceTexels(PrDrawSource source) {
    float width = prF32Round(source.rect.right - source.rect.left);
    float height = prF32Round(source.rect.bottom - source.rect.top);
    return PrUVec2{width > 0 ? uint32_t(width) : 0, height > 0 ? uint32_t(height) : 0};
}

PrDrawBrush prDrawBrushDefault(PrDrawBrushKind kind) {
    PrDrawBrush brush{};
    brush.kind = kind;
    brush.space = PrDrawBrushSpace_User;
    brush.extend = PrDrawExtend_Pad;
    brush.interpolationSpace = PrColorSpace_Srgb;
    brush.hueMethod = PrColorHueMethod_Shorter;
    brush.transform = prAffine2Identity();
    brush.opacity = 1;
    if (kind == PrDrawBrushKind_Image) {
        brush.image.tiles.x = PrDrawExtend_Pad;
        brush.image.tiles.y = PrDrawExtend_Pad;
        brush.image.sampling = PrDrawSampling_Linear;
    }
    return brush;
}

PrDrawBrush prDrawBrushImage(PrDrawSource source, PrRect destination, PrDrawSampling sampling) {
    PrDrawBrush brush = prDrawBrushDefault(PrDrawBrushKind_Image);
    brush.image.source = source;
    brush.image.tiles.tile = destination;
    brush.image.sampling = sampling;
    return brush;
}

void prDrawBrushImageUpright(PrDrawBrush* brush, PrTextureOrientationFlags orientation, PrRect region) {
    if (brush->kind != PrDrawBrushKind_Image || orientation == 0)
        return;
    bool transposed = (orientation & PrTextureOrientationFlag_Transpose) != 0;
    bool flipX = (orientation & PrTextureOrientationFlag_FlipX) != 0;
    bool flipY = (orientation & PrTextureOrientationFlag_FlipY) != 0;
    float regionWidth = region.right - region.left;
    float regionHeight = region.bottom - region.top;
    PrVec2 displayed = transposed ? PrVec2{regionHeight, regionWidth} : PrVec2{regionWidth, regionHeight};
    // The source's rect is in the displayed orientation. Taken relative to the region, then unmirrored, then
    // transposed, it is the rect of the stored texels.
    PrRect rect = brush->image.source.rect;
    rect = PrRect{rect.left - region.left, rect.top - region.top, rect.right - region.left, rect.bottom - region.top};
    if (flipX)
        rect = PrRect{displayed.x - rect.right, rect.top, displayed.x - rect.left, rect.bottom};
    if (flipY)
        rect = PrRect{rect.left, displayed.y - rect.bottom, rect.right, displayed.y - rect.top};
    if (transposed)
        rect = PrRect{rect.top, rect.left, rect.bottom, rect.right};
    brush->image.source.rect =
        PrRect{rect.left + region.left, rect.top + region.top, rect.right + region.left, rect.bottom + region.top};
    brush->image.source.orientation = 0;
    // The stored texels span a tile at the same origin as the displayed tile. It has the displayed tile's size, with
    // the width and height exchanged if the orientation transposes. The transform maps a point of the stored tile onto
    // the displayed tile as the orientation moves it: transposed, then mirrored within the tile.
    PrDrawTiles& tiles = brush->image.tiles;
    PrRect tile = tiles.tile;
    float width = tile.right - tile.left;
    float height = tile.bottom - tile.top;
    PrRect stored = transposed ? PrRect{tile.left, tile.top, tile.left + height, tile.top + width} : tile;
    PrAffine2 local{1, 0, 0, 1, -tile.left, -tile.top};
    PrAffine2 swap = transposed ? PrAffine2{0, 1, 1, 0, 0, 0} : PrAffine2{1, 0, 0, 1, 0, 0};
    PrAffine2 mirror{flipX ? -1.0f : 1.0f, 0, 0, flipY ? -1.0f : 1.0f, flipX ? width : 0, flipY ? height : 0};
    PrAffine2 place{1, 0, 0, 1, tile.left, tile.top};
    PrAffine2 toTile = prAffine2Concat(prAffine2Concat(prAffine2Concat(local, swap), mirror), place);
    brush->transform = prAffine2Concat(toTile, brush->transform);
    tiles.tile = stored;
    if (transposed) {
        PrDrawExtend x = tiles.x;
        tiles.x = tiles.y;
        tiles.y = x;
        tiles.spacing = PrVec2{tiles.spacing.y, tiles.spacing.x};
    }
}

PrDrawBrush prDrawBrushLinear(PrVec2 start, PrVec2 end, const PrDrawColorStop* stops, uint32_t stopCount) {
    PrDrawBrush brush = gradient(PrDrawBrushKind_Linear, stops, stopCount);
    brush.linear.start = start;
    brush.linear.end = end;
    return brush;
}

PrDrawBrush prDrawBrushRadial(PrVec2 start, float startRadius, PrVec2 end, float endRadius,
        const PrDrawColorStop* stops, uint32_t stopCount) {
    PrDrawBrush brush = gradient(PrDrawBrushKind_Radial, stops, stopCount);
    brush.radial.start = start;
    brush.radial.startRadius = startRadius;
    brush.radial.end = end;
    brush.radial.endRadius = endRadius;
    return brush;
}

PrDrawBrush prDrawBrushConic(PrVec2 center, float angle, const PrDrawColorStop* stops, uint32_t stopCount) {
    PrDrawBrush brush = gradient(PrDrawBrushKind_Conic, stops, stopCount);
    brush.conic.center = center;
    brush.conic.angle = angle;
    return brush;
}

PrDrawBrush prDrawBrushDiamond(PrVec2 center, PrVec2 radii, const PrDrawColorStop* stops, uint32_t stopCount) {
    PrDrawBrush brush = gradient(PrDrawBrushKind_Diamond, stops, stopCount);
    brush.diamond.center = center;
    brush.diamond.radii = radii;
    return brush;
}

PrDrawStroke prDrawStrokeDefault(void) {
    PrDrawStroke stroke{};
    stroke.shape = prPathStrokeDefault();
    return stroke;
}

PrDrawMask prDrawMaskDefault(const PrDrawBrush* brush) {
    PrDrawMask mask{};
    mask.brush = *brush;
    return mask;
}

PrDrawMask prDrawMaskFromList(PrDrawList* list, PrRect area, PrDrawMaskMode mode, PrColorSpace space) {
    PrDrawBrush brush = prDrawBrushImage(prDrawSourceList(list, area), area, PrDrawSampling_Linear);
    brush.image.tiles.x = PrDrawExtend_None;
    brush.image.tiles.y = PrDrawExtend_None;
    PrDrawMask mask = prDrawMaskDefault(&brush);
    mask.mode = mode;
    mask.space = space;
    return mask;
}

PrDrawImageFill prDrawImageFillWithin(const PrDrawImageFill* image, PrAffine2 toPixels, PrIRect visible) {
    PrDrawImageFill out = *image;
    PrDrawSampling kind = PrDrawSampling(image->sampling & PrDrawSamplingFlag_Kind);
    const PrRect& tile = image->tiles.tile;
    PrAffine2 inverse{};
    if (image->source.kind != PrDrawSourceKind_List || prRectIsEmpty(tile) || !prAffine2Invert(toPixels, &inverse))
        return out;
    // A renderer renders a list at the largest scale from brush space to its pixels, in texels of that size.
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
    reads = PrRect{reads.left - reach, reads.top - reach, reads.right + reach, reads.bottom + reach};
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

PrDrawMask prDrawMaskWithin(const PrDrawMask* mask, PrAffine2 toPixels, PrIRect visible) {
    PrDrawMask out = *mask;
    const PrDrawBrush& brush = mask->brush;
    if (brush.kind != PrDrawBrushKind_Image || brush.space != PrDrawBrushSpace_User)
        return out;
    // The brush's transform maps brush space, where the tile lies, to the group's space, and `toPixels` maps that to
    // the layer's pixels.
    out.brush.image = prDrawImageFillWithin(&brush.image, prAffine2Concat(brush.transform, toPixels), visible);
    return out;
}

PrDrawGroup prDrawGroupDefault(void) {
    PrDrawGroup group{};
    group.opacity = 1;
    return group;
}

bool prDrawGroupHasEffect(const PrDrawGroup* group) {
    return !(group->opacity >= 1) || group->composite != PrDrawComposite_SourceOver ||
        group->blendMode != PrDrawBlendMode_Normal || group->filter != nullptr ||
        group->backdrop != nullptr || group->mask != nullptr || group->isolated || group->backdropRoot ||
        group->knockout || group->projection != nullptr || group->space != PrColorSpace_Srgb || group->layer != nullptr;
}

bool prDrawGroupIsBackdropRoot(const PrDrawGroup* group) {
    PrDrawGroup through = *group;
    through.projection = nullptr;
    through.isolated = false;
    return prDrawGroupHasEffect(&through);
}
