// Drawing: the vocabulary's values and predicates.

#include "pr/draw.h"

#include "pr/draw_filter.h"

#include "draw/src/draw_bounds.h"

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

bool prDrawCompositeAdds(PrDrawComposite composite) {
    return composite == PrDrawComposite_Lighter || composite == PrDrawComposite_PlusLighter;
}

bool prDrawCompositeReadsDestination(PrDrawComposite composite, PrDrawBlendMode blend, bool clips) {
    if (blend != PrDrawBlendMode_Normal)
        return true;
    return composite != PrDrawComposite_SourceOver && composite != PrDrawComposite_Lighter &&
        !(composite == PrDrawComposite_PlusLighter && clips);
}

PrDrawSource prDrawSourcePicture(const PrDrawPicture* picture, PrRect rect) {
    PrDrawSource source{};
    source.kind = PrDrawSourceKind_Picture;
    source.rect = rect;
    source.picture = picture;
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

bool prDrawSourceIsValid(PrDrawSource source) {
    if (prRectIsEmpty(source.rect))
        return false;
    switch (source.kind) {
        case PrDrawSourceKind_Picture: return source.picture != nullptr;
        case PrDrawSourceKind_Texture: return source.texture != nullptr;
        default: return false;
    }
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

PrDrawGeometry prDrawGeometryRect(PrRect rect) {
    PrDrawGeometry geometry{};
    geometry.kind = PrDrawGeometryKind_Rect;
    geometry.rect = rect;
    return geometry;
}

PrDrawGeometry prDrawGeometryCornerRect(PrCornerRect shape) {
    PrDrawGeometry geometry{};
    geometry.kind = PrDrawGeometryKind_CornerRect;
    geometry.cornerRect = shape;
    return geometry;
}

PrDrawGeometry prDrawGeometryEllipse(PrVec2 center, PrVec2 radii) {
    PrDrawGeometry geometry{};
    geometry.kind = PrDrawGeometryKind_Ellipse;
    geometry.ellipse.center = center;
    geometry.ellipse.radii = radii;
    return geometry;
}

PrDrawGeometry prDrawGeometryLine(PrVec2 start, PrVec2 end) {
    PrDrawGeometry geometry{};
    geometry.kind = PrDrawGeometryKind_Line;
    geometry.line.start = start;
    geometry.line.end = end;
    return geometry;
}

PrDrawGeometry prDrawGeometryPolyline(const PrPathPolyline* polyline, PrPathFillRule rule) {
    PrDrawGeometry geometry{};
    geometry.kind = PrDrawGeometryKind_Polyline;
    geometry.rule = rule;
    geometry.polyline = polyline;
    return geometry;
}

PrDrawGeometry prDrawGeometryPath(const PrPath* path, PrPathFillRule rule) {
    PrDrawGeometry geometry{};
    geometry.kind = PrDrawGeometryKind_Path;
    geometry.rule = rule;
    geometry.path = path;
    return geometry;
}

float prDrawBlurReach(float sigma) {
    return sigma > 0 ? 4 * sigma : 0;
}

PrDrawLayer prDrawLayerDefault(void) {
    PrDrawLayer layer{};
    layer.opacity = 1;
    layer.space = PrColorSpace_Srgb;
    return layer;
}

bool prDrawLayerIsLayer(const PrDrawLayer* layer) {
    return layer->projection != nullptr || layer->key != 0 || layer->isolated || prDrawLayerIsBackdropRoot(layer);
}

bool prDrawLayerIsBackdropRoot(const PrDrawLayer* layer) {
    return layer->filter != nullptr || layer->backdrop != nullptr || layer->clip != nullptr || layer->mask != nullptr ||
        !(layer->opacity >= 1) || layer->composite != PrDrawComposite_SourceOver ||
        layer->blendMode != PrDrawBlendMode_Normal || layer->space != PrColorSpace_Srgb || layer->knockout ||
        layer->backdropRoot;
}

bool prDrawLayerResultArea(const PrDrawLayer* layer, PrRect* area) {
    const PrDrawLayer& l = *layer;
    *area = PrRect{0, 0, 0, 0};
    if (prDrawCompositeIsUnbounded(l.composite))
        return false;
    PrRect result = l.bounds;
    bool known = l.filter != nullptr ? prDrawFilterResultArea(l.filter, l.bounds, &result) : !prRectIsEmpty(l.bounds);
    if (l.backdrop != nullptr) {
        // The backdrop's result lies within its region, the layer's bounds without one.
        PrRect region = prDrawFilterRegion(l.backdrop);
        if (prRectIsEmpty(region))
            region = l.bounds;
        known = known && !prRectIsEmpty(region);
        result = prRectUnion(result, region);
    }
    if (!known)
        return false;
    *area = result;
    return true;
}
