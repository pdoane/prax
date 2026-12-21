// Reading pictures: the items of a picture, read in place.

#include "pr/draw_items.h"

#include "pr/mem.h"

#include "draw/src/draw_bounds.h"
#include "draw/src/draw_picture.h"

namespace pr_impl {

namespace {

static_assert(sizeof(PrDrawRecord) == 8 && sizeof(PrDrawRecordPaint) % 8 == 0 && sizeof(PrDrawRecordScope) % 8 == 0,
    "a record's parts keep what follows them aligned to 8 bytes");

// Returns the geometry stored inline at `at`, of the kind and rule that the record holds.
PrDrawGeometry readGeometry(const PrDrawRecord* record, const void* at) {
    PrDrawGeometry geometry{};
    geometry.kind = PrDrawGeometryKind(record->geometry & PrDrawRecordFlag_Geometry);
    geometry.rule =
        (record->geometry & PrDrawRecordFlag_EvenOdd) != 0 ? PrPathFillRule_EvenOdd : PrPathFillRule_NonZero;
    if (geometry.kind == PrDrawGeometryKind_Polyline)
        geometry.polyline = static_cast<const PrPathPolyline*>(at);
    else if (geometry.kind == PrDrawGeometryKind_Path)
        geometry.path = *static_cast<const PrPath* const*>(at);
    else
        prMemCopy(&geometry.rect, at, drawGeometryBytes(geometry.kind));
    return geometry;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrDrawItems prDrawPictureItems(const PrDrawPicture* picture) {
    const uint8_t* start = reinterpret_cast<const uint8_t*>(picture);
    return PrDrawItems{
        reinterpret_cast<const PrDrawRecord*>(start + kDrawPictureItems),
        reinterpret_cast<const PrDrawRecord*>(start + picture->end),
    };
}

PrDrawPictureFacts prDrawItemFacts(PrDrawItem item) {
    if (prDrawItemIsScope(item))
        return static_cast<const PrDrawRecordScope*>(prDrawItemPayload(item))->facts;
    PrDrawPictureFacts facts{};
    uint32_t flags = 0;
    switch (prDrawItemKind(item)) {
        case PrDrawItemKind_Shape: {
            PrDrawGeometry geometry = prDrawItemGeometry(item);
            facts.bounds = drawShapeBounds(&geometry, prDrawItemStroke(item));
            break;
        }
        case PrDrawItemKind_Glyphs:
            facts.bounds = drawGlyphsBounds(item);
            break;
        case PrDrawItemKind_Border:
            facts.bounds = drawBorderBounds(prDrawItemBorder(item));
            break;
        case PrDrawItemKind_Shadow:
            facts.bounds = drawShadowBounds(prDrawItemShadow(item), &facts.reach);
            break;
        case PrDrawItemKind_Decoration:
            facts.bounds = drawDecorationBounds(prDrawItemDecoration(item));
            break;
        case PrDrawItemKind_Image:
            facts.bounds = prDrawItemImage(item)->destination;
            break;
        case PrDrawItemKind_Pixels:
            // Pixels land in target pixels, wherever the picture plays.
            facts.unbounded = true;
            facts.flags = PrDrawPictureFlag_WritesPixels;
            return facts;
        case PrDrawItemKind_Embed: {
            const PrDrawItemEmbedDraw* embed = prDrawItemEmbed(item);
            facts = prDrawPictureFacts(embed->picture);
            const PrVec2 offset{float(embed->offset.x), float(embed->offset.y)};
            if (!prRectIsEmpty(facts.bounds))
                facts.bounds = prRectOffset(facts.bounds, offset);
            if (!prRectIsEmpty(facts.regions))
                facts.regions = prRectOffset(facts.regions, offset);
            return facts;
        }
        case PrDrawItemKind_Slot:
            facts.bounds = prDrawItemSlot(item)->bounds;
            facts.regions = facts.bounds;
            facts.flags = PrDrawPictureFlag_Slots;
            return facts;
        case PrDrawItemKind_Region: {
            PrDrawGeometry geometry = prDrawItemGeometry(item);
            facts.regions = drawGeometryBounds(&geometry);
            facts.flags = PrDrawPictureFlag_Regions;
            return facts;
        }
        default:
            break;
    }
    if (prDrawItemKind(item) == PrDrawItemKind_Border) {
        for (const PrDrawBorderSide& side : prDrawItemBorder(item)->sides) {
            if (side.brush != nullptr && side.brush->space == PrDrawBrushSpace_Target)
                flags |= PrDrawPictureFlag_Pinned;
        }
    } else {
        const PrDrawBrush* brush = prDrawItemBrush(item);
        if (brush != nullptr && brush->space == PrDrawBrushSpace_Target)
            flags |= PrDrawPictureFlag_Pinned;
    }
    PrDrawComposite composite = prDrawItemComposite(item);
    PrDrawBlendMode blendMode = prDrawItemBlendMode(item);
    if (composite != PrDrawComposite_SourceOver || blendMode != PrDrawBlendMode_Normal) {
        if (prDrawCompositeReadsDestination(composite, blendMode, false))
            flags |= PrDrawPictureFlag_ReadsDestination;
        if (prDrawCompositeAdds(composite))
            flags |= PrDrawPictureFlag_Adds;
    }
    facts.flags = PrDrawPictureFlags(flags);
    return facts;
}

PrDrawPaint prDrawItemPaint(PrDrawItem item) {
    return PrDrawPaint{
        .color = prDrawItemColor(item),
        .brush = prDrawItemBrush(item),
        .stroke = prDrawItemStroke(item),
        .composite = prDrawItemComposite(item),
        .blendMode = prDrawItemBlendMode(item),
        .edges = prDrawItemEdges(item),
    };
}

PrDrawGeometry prDrawItemGeometry(PrDrawItem item) {
    if (prDrawItemKind(item) == PrDrawItemKind_Region)
        return readGeometry(item.record, static_cast<const uint64_t*>(prDrawItemPayload(item)) + 1);
    PR_ASSERT(prDrawItemKind(item) == PrDrawItemKind_Shape);
    return readGeometry(item.record, prDrawItemPainted(item));
}

PrDrawClip prDrawItemClip(PrDrawItem item) {
    PR_ASSERT(prDrawItemKind(item) == PrDrawItemKind_Clip);
    return PrDrawClip{
        .geometry = readGeometry(item.record, prDrawItemValue(item)),
        .edges = prDrawItemEdges(item),
        .target = (item.record->geometry & PrDrawRecordFlag_Target) != 0,
    };
}
