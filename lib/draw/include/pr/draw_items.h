// Reading pictures: the items of a picture, as the planner, the executors and the translators read them, in place.
//
// A picture's items are records of variable size in one block of memory, each aligned to 8 bytes, in paint order. A
// leaf's record holds its payload inline. A scope's record holds its facts and its value, and its children follow it,
// so its size spans its whole subtree and a reader skips a scope in constant time. Values that hold pointers point into
// the picture, which keeps them for its life. Nothing is copied to read a picture:
//
//     for (PrDrawItem item : prDrawPictureItems(picture)) {
//         switch (prDrawItemKind(item)) {
//             case PrDrawItemKind_Shape: {
//                 PrDrawGeometry geometry = prDrawItemGeometry(item);
//                 const PrDrawBrush* brush = prDrawItemBrush(item);      // null for a color
//                 const PrDrawStroke* stroke = prDrawItemStroke(item);   // null for a fill
//                 ...
//             }
//             case PrDrawItemKind_Transform:
//                 push(prDrawItemTransform(item));
//                 for (PrDrawItem child : prDrawItemChildren(item))
//                     ...
//         }
//     }
//
// C reads a range with prDrawItemNext, from `first` until `last`. A painting leaf (Shape, Glyphs, Shadow, Decoration,
// Image) has a paint: its color, brush and stroke. Every leaf, Clip and Layer has edges, and every leaf and Layer an
// operator and a blend mode. A scope's facts are in the space that the scope is recorded in: they cover what it draws
// once its transform, clip or layer applies. A leaf's facts are computed from it.

#pragma once

#include "pr/base.h"
#include "pr/draw.h"
#include "pr/draw_picture.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The kinds of item: leaves, then scopes.
enum {
    PrDrawItemKind_Shape,          // prDrawItemGeometry, painted
    PrDrawItemKind_Glyphs,         // prDrawItemGlyphs, painted
    PrDrawItemKind_Border,         // prDrawItemBorder, each side in its own color or brush
    PrDrawItemKind_Shadow,         // prDrawItemShadow, painted
    PrDrawItemKind_Decoration,     // prDrawItemDecoration, painted
    PrDrawItemKind_Image,          // prDrawItemImage, times the paint's color
    PrDrawItemKind_Pixels,         // prDrawItemPixels
    PrDrawItemKind_Embed,          // prDrawItemEmbed
    PrDrawItemKind_Slot,           // prDrawItemSlot
    PrDrawItemKind_Region,         // prDrawItemRegion, prDrawItemGeometry; draws nothing

    PrDrawItemKind_Transform,      // prDrawItemTransform
    PrDrawItemKind_Clip,           // prDrawItemClip
    PrDrawItemKind_Layer,          // prDrawItemLayer
    PrDrawItemKind_Mark,           // prDrawItemMark
    PrDrawItemKind_Scroll,         // prDrawItemScroll
};
typedef uint8_t PrDrawItemKind;

// The bits of a record that its fields share.
enum {
    PrDrawRecordFlag_Geometry = 0x07,      // `geometry`: the PrDrawGeometryKind
    PrDrawRecordFlag_EvenOdd = 0x08,       // `geometry`: a polyline or a path fills by the even-odd rule
    PrDrawRecordFlag_Target = 0x10,        // `geometry`: a Clip in target pixels (PrDrawClip::target)
    PrDrawRecordFlag_BlendMode = 0x1f,     // `blend`: the PrDrawBlendMode
    PrDrawRecordFlag_Edges = 0x60,         // `blend`: the PrDrawEdges, shifted left by 5
};
typedef uint8_t PrDrawRecordFlags;

// The start of every item's record. Read it through the functions below.
typedef struct PrDrawRecord {
    PrDrawItemKind kind;
    PrDrawRecordFlags geometry;
    PrDrawComposite composite;
    PrDrawRecordFlags blend;
    uint32_t size;                  // bytes from the record to the next sibling's, its children included
} PrDrawRecord;

// The paint of a painting leaf, after its record.
typedef struct PrDrawRecordPaint {
    PrColor16 color;                // straight alpha; with a brush, white at the brush's opacity
    int32_t brush;                  // bytes from the item's record to its brush, which items may share, or zero
    int32_t stroke;                 // bytes from the item's record to its stroke, which items may share, or zero
} PrDrawRecordPaint;

// What a scope's record holds after the record and before its value.
typedef struct PrDrawRecordScope {
    PrDrawPictureFacts facts;
    uint32_t children;              // bytes from the record to its first child
    uint32_t _pad;
} PrDrawRecordScope;

// What a Glyphs item's run holds, found once as it is recorded.
enum {
    // Some glyph of the run may paint itself in its own colors, with color layers, an image or an SVG document. Without
    // it, every glyph draws its outline in the paint.
    PrDrawGlyphsFlag_Painted = 1 << 0,
};
typedef uint32_t PrDrawGlyphsFlags;

// The payload of a Glyphs item: its run, with its glyphs where they were drawn, and the run's bounds in its space: each
// glyph's outline and its cell, from the font's ascent to its descent across its advance, unstroked.
typedef struct PrDrawItemGlyphsDraw {
    PrFontGlyphRun run;
    PrRect bounds;
    PrDrawGlyphsFlags flags;
    uint32_t _pad;
} PrDrawItemGlyphsDraw;

// The payload of a Pixels item.
typedef struct PrDrawItemPixelsDraw {
    PrDrawSource source;
    PrIVec2 origin;                 // where the top left of the source's rect lands, in target pixels
} PrDrawItemPixelsDraw;

// The payload of an Embed item.
typedef struct PrDrawItemEmbedDraw {
    const PrDrawPicture* picture;
    PrDVec2 offset;
} PrDrawItemEmbedDraw;

// The payload of a Slot item.
typedef struct PrDrawItemSlotDraw {
    uint64_t key;
    PrRect bounds;
} PrDrawItemSlotDraw;

// The value of a Scroll scope.
typedef struct PrDrawItemScrollValue {
    uint64_t key;
    PrRect range;
} PrDrawItemScrollValue;

// Returns the bytes `offset` bytes from the start of `record`.
static inline const void* prDrawRecordAt(const PrDrawRecord* record, int64_t offset) {
    return (const uint8_t*)record + offset;
}

// An item of a picture, and a range of sibling items.
typedef struct PrDrawItems PrDrawItems;
typedef struct PrDrawItem {
    const PrDrawRecord* record;
} PrDrawItem;

// Sibling items, from `first` up to `last`.
struct PrDrawItems {
    const PrDrawRecord* first;
    const PrDrawRecord* last;

#if defined(__cplusplus)
    struct Iterator {
        const PrDrawRecord* at;
        PrDrawItem operator*() const { return PrDrawItem{at}; }
        Iterator& operator++() {
            at = static_cast<const PrDrawRecord*>(prDrawRecordAt(at, at->size));
            return *this;
        }
        bool operator!=(const Iterator& other) const { return at != other.at; }
    };
    Iterator begin() const { return Iterator{first}; }
    Iterator end() const { return Iterator{last}; }
#endif
};

// Returns the items at the top of the picture.
PrDrawItems prDrawPictureItems(const PrDrawPicture* picture);

// Returns the item after `item`, past its children.
static inline PrDrawItem prDrawItemNext(PrDrawItem item) {
    PrDrawItem next = {(const PrDrawRecord*)prDrawRecordAt(item.record, item.record->size)};
    return next;
}

// Returns the item's kind, and true if it is a scope, which has children.
static inline PrDrawItemKind prDrawItemKind(PrDrawItem item) {
    return item.record->kind;
}
static inline bool prDrawItemIsScope(PrDrawItem item) {
    return item.record->kind >= PrDrawItemKind_Transform;
}

// Returns how the item composites and covers its edges.
static inline PrDrawComposite prDrawItemComposite(PrDrawItem item) {
    return item.record->composite;
}
static inline PrDrawBlendMode prDrawItemBlendMode(PrDrawItem item) {
    return (PrDrawBlendMode)(item.record->blend & PrDrawRecordFlag_BlendMode);
}
static inline PrDrawEdges prDrawItemEdges(PrDrawItem item) {
    return (PrDrawEdges)((item.record->blend & PrDrawRecordFlag_Edges) >> 5);
}

// Returns the item's facts: a scope's, or a leaf's, computed from it.
PrDrawPictureFacts prDrawItemFacts(PrDrawItem item);

// ---------------------------------------------------------------------------------------------------------------------
// Leaves

// Returns the bytes that follow the record, and those that follow a painting leaf's paint.
static inline const void* prDrawItemPayload(PrDrawItem item) {
    return item.record + 1;
}
static inline const void* prDrawItemPainted(PrDrawItem item) {
    return (const PrDrawRecordPaint*)prDrawItemPayload(item) + 1;
}

// Returns a painting leaf's color, its brush or null, its stroke or null, and the whole of its paint.
static inline PrColor16 prDrawItemColor(PrDrawItem item) {
    return ((const PrDrawRecordPaint*)prDrawItemPayload(item))->color;
}
static inline const PrDrawBrush* PR_NULLABLE prDrawItemBrush(PrDrawItem item) {
    int32_t at = ((const PrDrawRecordPaint*)prDrawItemPayload(item))->brush;
    return at != 0 ? (const PrDrawBrush*)prDrawRecordAt(item.record, at) : NULL;
}
static inline const PrDrawStroke* PR_NULLABLE prDrawItemStroke(PrDrawItem item) {
    int32_t at = ((const PrDrawRecordPaint*)prDrawItemPayload(item))->stroke;
    return at != 0 ? (const PrDrawStroke*)prDrawRecordAt(item.record, at) : NULL;
}
PrDrawPaint prDrawItemPaint(PrDrawItem item);

// Returns a leaf's payload. A Shape's or a Region's geometry points into the picture.
PrDrawGeometry prDrawItemGeometry(PrDrawItem item);
static inline const PrDrawItemGlyphsDraw* prDrawItemGlyphs(PrDrawItem item) {
    return (const PrDrawItemGlyphsDraw*)prDrawItemPainted(item);
}
static inline const PrDrawBorder* prDrawItemBorder(PrDrawItem item) {
    return (const PrDrawBorder*)prDrawItemPayload(item);
}
static inline const PrDrawShadow* prDrawItemShadow(PrDrawItem item) {
    return (const PrDrawShadow*)prDrawItemPainted(item);
}
static inline const PrDrawDecoration* prDrawItemDecoration(PrDrawItem item) {
    return (const PrDrawDecoration*)prDrawItemPainted(item);
}
static inline const PrDrawImageDraw* prDrawItemImage(PrDrawItem item) {
    return (const PrDrawImageDraw*)prDrawItemPainted(item);
}
static inline const PrDrawItemPixelsDraw* prDrawItemPixels(PrDrawItem item) {
    return (const PrDrawItemPixelsDraw*)prDrawItemPayload(item);
}
static inline const PrDrawItemEmbedDraw* prDrawItemEmbed(PrDrawItem item) {
    return (const PrDrawItemEmbedDraw*)prDrawItemPayload(item);
}
static inline const PrDrawItemSlotDraw* prDrawItemSlot(PrDrawItem item) {
    return (const PrDrawItemSlotDraw*)prDrawItemPayload(item);
}
static inline uint64_t prDrawItemRegion(PrDrawItem item) {
    return *(const uint64_t*)prDrawItemPayload(item);
}

// ---------------------------------------------------------------------------------------------------------------------
// Scopes

// Returns a scope's children.
static inline PrDrawItems prDrawItemChildren(PrDrawItem item) {
    const PrDrawRecordScope* scope = (const PrDrawRecordScope*)prDrawItemPayload(item);
    PrDrawItems children = {
        (const PrDrawRecord*)prDrawRecordAt(item.record, scope->children),
        (const PrDrawRecord*)prDrawRecordAt(item.record, item.record->size),
    };
    return children;
}

// Returns the bytes of a scope's value, which follow its facts.
static inline const void* prDrawItemValue(PrDrawItem item) {
    return (const PrDrawRecordScope*)prDrawItemPayload(item) + 1;
}

// Returns a scope's value. A layer's bounds are set if its contents' bounds are known.
static inline const PrDrawTransform* prDrawItemTransform(PrDrawItem item) {
    return (const PrDrawTransform*)prDrawItemValue(item);
}
PrDrawClip prDrawItemClip(PrDrawItem item);
static inline const PrDrawLayer* prDrawItemLayer(PrDrawItem item) {
    return (const PrDrawLayer*)prDrawItemValue(item);
}
static inline uint64_t prDrawItemMark(PrDrawItem item) {
    return *(const uint64_t*)prDrawItemValue(item);
}
static inline const PrDrawItemScrollValue* prDrawItemScroll(PrDrawItem item) {
    return (const PrDrawItemScrollValue*)prDrawItemValue(item);
}

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
