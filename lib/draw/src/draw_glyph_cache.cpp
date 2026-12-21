// The pictures of glyphs that paint themselves.

#include "draw/src/draw_glyph_cache.h"

#include "pr/alloc.h"
#include "pr/count_of.h"
#include "pr/draw.h"
#include "pr/float.h"
#include "pr/hash.h"
#include "pr/hash_index.h"
#include "pr/mem.h"
#include "pr/path.h"
#include "pr/raw_array.h"
#include "pr/vec.h"

namespace pr_impl {

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// Color layers

// The most stops that a conic gradient's repetitions may use over the full turn.
constexpr uint32_t kConicMaxStops = 1024;

// A stop of a gradient as the painter fits it, before it becomes a brush's.
struct Stop {
    float offset;
    PrColor color;
};

// The recording of a color glyph's painter, and a clip to a glyph whose push is deferred. A fill directly inside that
// clip, and not nested deeper, fills the glyph's outline instead of pushing the clip, which is the common case.
// Anything pushed inside the clip pushes the clip first.
struct GlyphPainter {
    const PrFont* font;
    PrDrawRecorder* recorder;
    PrPath* outline;
    RawArray<uint16_t> clips;               // the glyph of each open clip
    RawArray<bool> pushed;                  // true for each open clip that was pushed
    RawArray<PrAffine2> transforms;         // each open transform, composed with the transforms outside it, to ems
    RawArray<Stop> stops;                   // the paint's stops, fitted to [0, 1]
    RawArray<Stop> conic;                   // a conic gradient's stops over the whole turn
    RawArray<PrDrawColorStop> brushStops;
};

// Returns the parameter in [0, 1] that the extend mode maps `t` to.
float extendOf(PrFontExtend extend, float t) {
    if (extend == PrFontExtend_Repeat)
        return t - prF32Floor(t);
    if (extend == PrFontExtend_Reflect) {
        float m = t - 2 * prF32Floor(t / 2);
        return m > 1 ? 2 - m : m;
    }
    return prF32Clamp(t, 0, 1);
}

// Returns the color at `t` of stops fitted to [0, 1], mixed premultiplied.
PrColor stopColorAt(const RawArray<Stop>& stops, float t) {
    uint32_t i = 0;
    while (i + 1 < stops.count && stops.data[i + 1].offset <= t)
        ++i;
    if (i + 1 >= stops.count || t <= stops.data[i].offset)
        return stops.data[i].color;
    PrColor a = stops.data[i].color;
    PrColor b = stops.data[i + 1].color;
    float f = (t - stops.data[i].offset) / (stops.data[i + 1].offset - stops.data[i].offset);
    float alpha = a.a + (b.a - a.a) * f;
    PrColor out{0, 0, 0, alpha};
    if (alpha > 0) {
        auto mix = [&](float x, float y) {
            return (x * a.a + (y * b.a - x * a.a) * f) / alpha;
        };
        out.r = mix(a.r, b.r);
        out.g = mix(a.g, b.g);
        out.b = mix(a.b, b.b);
    }
    return out;
}

// Returns the glyph's outline in ems, unhinted, in the painter's scratch path.
const PrPath* outlineOf(GlyphPainter& p, uint16_t glyph) {
    prPathClear(p.outline);
    prFontGlyphOutline(p.font, glyph, 0, prAffine2Identity(), p.outline);
    return p.outline;
}

void pushPendingClip(GlyphPainter& p) {
    if (p.pushed.count == 0 || p.pushed.last())
        return;
    PrDrawClip clip{.geometry = prDrawGeometryPath(outlineOf(p, p.clips.last()), PrPathFillRule_NonZero)};
    prDrawPushClip(p.recorder, clip);
    p.pushed.last() = true;
}

void glyphPushTransform(void* PR_NULLABLE context, PrAffine2 transform) {
    GlyphPainter& p = *static_cast<GlyphPainter*>(context);
    pushPendingClip(p);
    PrDrawTransform t{.affine = prDAffine2FromAffine2(transform)};
    prDrawPushTransform(p.recorder, t);
    p.transforms.push(p.transforms.count != 0 ? prAffine2Concat(transform, p.transforms.last()) : transform);
}

void glyphPopTransform(void* PR_NULLABLE context) {
    GlyphPainter& p = *static_cast<GlyphPainter*>(context);
    prDrawPop(p.recorder);
    p.transforms.pop();
}

void glyphPushClip(void* PR_NULLABLE context, uint16_t glyph) {
    GlyphPainter& p = *static_cast<GlyphPainter*>(context);
    pushPendingClip(p);
    p.clips.push(glyph);
    p.pushed.push(false);
}

void glyphPopClip(void* PR_NULLABLE context) {
    GlyphPainter& p = *static_cast<GlyphPainter*>(context);
    p.clips.pop();
    bool pushed = p.pushed.last();
    p.pushed.pop();
    if (pushed)
        prDrawPop(p.recorder);
}

void glyphPushLayer(void* PR_NULLABLE context, PrFontComposite composite) {
    GlyphPainter& p = *static_cast<GlyphPainter*>(context);
    pushPendingClip(p);
    PrDrawLayer layer = prDrawLayerDefault();
    layer.isolated = true;
    switch (composite) {
        case PrFontComposite_Clear:
            layer.composite = PrDrawComposite_Clear;
            break;
        case PrFontComposite_Source:
            layer.composite = PrDrawComposite_Copy;
            break;
        case PrFontComposite_Destination:
            layer.opacity = 0;
            break;
        case PrFontComposite_DestinationOver:
            layer.composite = PrDrawComposite_DestinationOver;
            break;
        case PrFontComposite_SourceIn:
            layer.composite = PrDrawComposite_SourceIn;
            break;
        case PrFontComposite_DestinationIn:
            layer.composite = PrDrawComposite_DestinationIn;
            break;
        case PrFontComposite_SourceOut:
            layer.composite = PrDrawComposite_SourceOut;
            break;
        case PrFontComposite_DestinationOut:
            layer.composite = PrDrawComposite_DestinationOut;
            break;
        case PrFontComposite_SourceAtop:
            layer.composite = PrDrawComposite_SourceAtop;
            break;
        case PrFontComposite_DestinationAtop:
            layer.composite = PrDrawComposite_DestinationAtop;
            break;
        case PrFontComposite_Xor:
            layer.composite = PrDrawComposite_Xor;
            break;
        case PrFontComposite_Plus:
            layer.composite = PrDrawComposite_PlusLighter;
            break;
        default:
            if (composite >= PrFontComposite_Screen) {
                // The blend modes, in the order COLR lists them.
                constexpr PrDrawBlendMode kBlend[] = {
                    PrDrawBlendMode_Screen,     PrDrawBlendMode_Overlay,   PrDrawBlendMode_Darken,
                    PrDrawBlendMode_Lighten,    PrDrawBlendMode_ColorDodge, PrDrawBlendMode_ColorBurn,
                    PrDrawBlendMode_HardLight,  PrDrawBlendMode_SoftLight, PrDrawBlendMode_Difference,
                    PrDrawBlendMode_Exclusion,  PrDrawBlendMode_Multiply,  PrDrawBlendMode_Hue,
                    PrDrawBlendMode_Saturation, PrDrawBlendMode_Color,     PrDrawBlendMode_Luminosity,
                };
                uint32_t index = uint32_t(composite - PrFontComposite_Screen);
                if (index < countOf(kBlend))
                    layer.blendMode = kBlend[index];
            }
            break;
    }
    prDrawPushLayer(p.recorder, &layer);
}

void glyphPopLayer(void* PR_NULLABLE context) {
    prDrawPop(static_cast<GlyphPainter*>(context)->recorder);
}

static_assert(uint32_t(PrDrawExtend_Pad) == PrFontExtend_Pad && uint32_t(PrDrawExtend_Repeat) == PrFontExtend_Repeat &&
    uint32_t(PrDrawExtend_Reflect) == PrFontExtend_Reflect);

// Returns `stops` as a brush's, in the painter's scratch.
const PrDrawColorStop* brushStopsOf(GlyphPainter& p, const RawArray<Stop>& stops) {
    p.brushStops.clear();
    for (const Stop& stop : stops)
        p.brushStops.push(PrDrawColorStop{.offset = stop.offset, .color = prColor16FromColor(stop.color)});
    return p.brushStops.data;
}

// Converts the paint to a brush, with its stops fitted to [0, 1] and its geometry adjusted to match. Returns false for
// a paint with no stops.
bool brushOf(GlyphPainter& p, const PrFontPaint& paint, PrDrawBrush* brush) {
    if (paint.stopCount == 0)
        return false;
    float first = paint.stops[0].offset;
    float last = paint.stops[paint.stopCount - 1].offset;
    float span = last - first;
    if (!(span > 0)) {
        first = 0;
        last = 1;
        span = 1;
    }
    p.stops.clear();
    for (uint32_t i = 0; i < paint.stopCount; ++i) {
        const PrFontColorStop& stop = paint.stops[i];
        p.stops.push(Stop{.offset = (stop.offset - first) / span, .color = stop.color});
    }
    switch (paint.kind) {
        case PrFontPaintKind_Linear: {
            // The gradient runs from start to end, projected onto the normal of the line from start to the rotation
            // point.
            PrVec2 p0 = paint.linear.start;
            PrVec2 p1 = paint.linear.end;
            PrVec2 q2{paint.linear.rotationPoint.x - p0.x, paint.linear.rotationPoint.y - p0.y};
            PrVec2 q1{p1.x - p0.x, p1.y - p0.y};
            float length = q2.x * q2.x + q2.y * q2.y;
            if (length > 1e-12f) {
                float k = (q2.x * q1.x + q2.y * q1.y) / length;
                p1 = p1 - k * q2;
            }
            *brush = prDrawBrushLinear(prVec2Lerp(p0, p1, first), prVec2Lerp(p0, p1, last),
                brushStopsOf(p, p.stops), p.stops.count);
            break;
        }
        case PrFontPaintKind_Radial: {
            float growth = paint.radial.endRadius - paint.radial.startRadius;
            *brush = prDrawBrushRadial(prVec2Lerp(paint.radial.start, paint.radial.end, first),
                prF32Max(paint.radial.startRadius + growth * first, 0), prVec2Lerp(paint.radial.start, paint.radial.end, last),
                prF32Max(paint.radial.startRadius + growth * last, 0), brushStopsOf(p, p.stops), p.stops.count);
            break;
        }
        case PrFontPaintKind_Conic: {
            // COLR's parameter is (angle - start) / (end - start), extended past the stops. The angle is
            // counterclockwise with y up, from +x, in [0, 2pi). The parameter is piecewise linear in the angle. Stops
            // at its breaks over the whole turn therefore reproduce it exactly with a conic brush, mirrored to turn the
            // same way.
            float start = -paint.conic.startAngle;
            float end = -paint.conic.endAngle;
            float s0 = start + (end - start) * first;
            float span1 = (end - start) * last - (end - start) * first;
            if (!(span1 != 0))
                return false;
            float t0 = -s0 / span1;
            float t1 = (2 * kPrF32Pi - s0) / span1;
            float low = prF32Min(t0, t1);
            float high = prF32Max(t0, t1);
            p.conic.clear();
            p.conic.push(Stop{.offset = low, .color = stopColorAt(p.stops, extendOf(paint.extend, low))});
            int32_t from = paint.extend == PrFontExtend_Pad ? 0 : int32_t(prF32Floor(low));
            int32_t to = paint.extend == PrFontExtend_Pad ? 0 : int32_t(prF32Floor(high));
            for (int32_t k = from; k <= to && p.conic.count < kConicMaxStops; ++k) {
                bool reflected = paint.extend == PrFontExtend_Reflect && (k & 1) != 0;
                for (uint32_t i = 0; i < p.stops.count; ++i) {
                    const Stop& stop = p.stops.data[reflected ? p.stops.count - 1 - i : i];
                    float t = reflected ? float(k) + 1 - stop.offset : float(k) + stop.offset;
                    if (t > low && t < high)
                        p.conic.push(Stop{.offset = t, .color = stop.color});
                }
            }
            p.conic.push(Stop{.offset = high, .color = stopColorAt(p.stops, extendOf(paint.extend, high))});
            for (Stop& stop : p.conic)
                stop.offset = (s0 + stop.offset * span1) / (2 * kPrF32Pi);
            if (span1 < 0) {
                for (uint32_t i = 0, j = p.conic.count - 1; i < j; ++i, --j) {
                    Stop swap = p.conic.data[i];
                    p.conic.data[i] = p.conic.data[j];
                    p.conic.data[j] = swap;
                }
            }
            PrVec2 c = paint.conic.center;
            *brush = prDrawBrushConic(c, 0, brushStopsOf(p, p.conic), p.conic.count);
            brush->transform = prAffine2Concat(prAffine2Concat(prAffine2Translate(-c), prAffine2Scale(PrVec2{1, -1})),
                prAffine2Translate(c));
            break;
        }
        default:
            return false;
    }
    brush->extend = PrDrawExtend(paint.extend);
    return true;
}

void glyphFill(void* PR_NULLABLE context, const PrFontPaint* paint) {
    GlyphPainter& p = *static_cast<GlyphPainter*>(context);
    PrDrawPaint fill{.color = prColor16FromColor(paint->color)};
    PrDrawBrush brush{};
    if (paint->kind != PrFontPaintKind_Solid) {
        if (!brushOf(p, *paint, &brush))
            return;
        fill.color = prColor16FromColor(PrColor{1, 1, 1, 1});
        fill.brush = &brush;
    }
    PrDrawGeometry geometry{};
    if (p.pushed.count != 0 && !p.pushed.last()) {
        geometry = prDrawGeometryPath(outlineOf(p, p.clips.last()), PrPathFillRule_NonZero);
    } else {
        // Covers everything that the clips let through. A glyph's ems never extend past this rectangle, which the
        // transforms pushed since the clip map from ems.
        PrRect ems{-16, -16, 16, 16};
        PrAffine2 fromEms = prAffine2Identity();
        if (p.transforms.count != 0 && !prAffine2Invert(p.transforms.last(), &fromEms))
            return;
        geometry = prDrawGeometryRect(prAffine2MapRect(fromEms, ems));
    }
    prDrawShape(p.recorder, geometry, fill);
}

// ---------------------------------------------------------------------------------------------------------------------
// The cache

// The inputs that a glyph's picture is recorded from, compared by their bytes. Color layers and SVG documents are kept
// by their colors, and the text color for those that take it; an image by its strike.
PR_NO_PADDING_BEGIN
struct GlyphKey {
    uint64_t font;
    uint16_t glyph;
    uint16_t _pad0;
    uint32_t palette;
    uint64_t colors;                        // a hash of the palette's color overrides
    PrColor foreground;                     // zero for a glyph that does not take the text color
    float strike;                           // an image's strike; zero for color layers and SVG documents
    uint32_t _pad1;
};
PR_NO_PADDING_END

struct GlyphEntry {
    GlyphKey key;
    const PrDrawPicture* PR_NULLABLE picture;  // null for a glyph that does not paint itself
    uint64_t used;                             // the plan that last asked for it

    // The glyph's color layers take the text color, so that its picture is kept under its key with the text color, and
    // this entry holds none.
    bool foregrounded;
};

// The plans after which a picture that no plan asked for is dropped.
constexpr uint64_t kIdlePlans = 16;

uint32_t hashOf(const GlyphKey& key) {
    return uint32_t(prHashBytes(&key, sizeof(key), 0));
}

// The state of a renderer's pictures of glyphs (DrawGlyphCache).
struct Cache {
    const PrDrawGlyphDecoderSet* PR_NULLABLE decoders;
    PrDrawRecorder* recorder;
    RawArray<GlyphEntry> entries;
    HashIndex index;                        // `entries`, by the hash of their keys
    uint64_t plan;
};

// Returns the entry of `key`, marked as used by this plan, or null.
GlyphEntry* PR_NULLABLE find(Cache* cache, const GlyphKey& key, uint32_t hash) {
    uint32_t found = cache->index.find(
        hash, [&](uint32_t i) { return prMemEquals(&cache->entries.data[i].key, &key, sizeof(key)); });
    if (found == kHashMissing)
        return nullptr;
    GlyphEntry& entry = cache->entries.data[found];
    entry.used = cache->plan;
    return &entry;
}

void add(Cache* cache, const GlyphKey& key, uint32_t hash, const PrDrawPicture* PR_NULLABLE picture, bool foregrounded) {
    cache->index.insert(hash, cache->entries.count);
    cache->entries.push(GlyphEntry{key, picture, cache->plan, foregrounded});
}

} // namespace

struct DrawGlyphCache : Cache {};

bool drawGlyphLayers(const PrFont* font, uint16_t glyph, const PrFontPalette* PR_NULLABLE palette, PrColor foreground,
        PrDrawRecorder* recorder) {
    GlyphPainter p{};
    p.font = font;
    p.recorder = recorder;
    p.outline = prPathCreate();
    PrFontPainter painter{
        &p, glyphPushTransform, glyphPopTransform, glyphPushClip, glyphPopClip,
        glyphPushLayer, glyphPopLayer, glyphFill,
    };
    bool painted = prFontGlyphPaint(font, glyph, palette, foreground, &painter);
    prPathDestroy(p.outline);
    p.clips.reset();
    p.pushed.reset();
    p.transforms.reset();
    p.stops.reset();
    p.conic.reset();
    p.brushStops.reset();
    return painted;
}

DrawGlyphCache* drawGlyphCacheCreate(const PrDrawGlyphDecoderSet* PR_NULLABLE decoders) {
    DrawGlyphCache* cache = allocZeroed<DrawGlyphCache>();
    cache->decoders = decoders;
    cache->recorder = prDrawRecorderCreate();
    return cache;
}

void drawGlyphCacheDestroy(DrawGlyphCache* PR_NULLABLE cache) {
    if (cache == nullptr)
        return;
    for (const GlyphEntry& e : cache->entries)
        prDrawPictureRelease(e.picture);
    cache->entries.reset();
    cache->index.reset();
    prDrawRecorderDestroy(cache->recorder);
    prMemoryFree(cache);
}

void drawGlyphCacheBegin(DrawGlyphCache* cache) {
    ++cache->plan;
    uint32_t kept = 0;
    for (const GlyphEntry& e : cache->entries) {
        if (e.used + kIdlePlans < cache->plan)
            prDrawPictureRelease(e.picture);
        else
            cache->entries.data[kept++] = e;
    }
    if (kept == cache->entries.count)
        return;
    cache->entries.count = kept;
    cache->index.clear();
    for (uint32_t i = 0; i < kept; ++i)
        cache->index.insert(hashOf(cache->entries.data[i].key), i);
}

DrawGlyphPalette drawGlyphPaletteOf(const PrFontPalette* PR_NULLABLE palette) {
    DrawGlyphPalette out{.palette = palette};
    if (palette != nullptr) {
        out.index = palette->index;
        if (palette->colorCount != 0)
            out.colors = prHashBytes(palette->colors, sizeof(PrFontPaletteColor) * palette->colorCount, 1);
    }
    return out;
}

const PrDrawPicture* PR_NULLABLE drawGlyphCachePicture(DrawGlyphCache* cache, const PrFont* font, uint16_t glyph,
        float pixelsPerEm, const DrawGlyphPalette& palette, PrColor foreground) {
    GlyphKey key{.font = prFontId(font), .glyph = glyph};
    PrFontGlyphSvg svg{};
    PrFontGlyphImage image{};
    bool layered = prFontGlyphHasColor(font, glyph);
    bool decodes = cache->decoders != nullptr;
    bool documented = !layered && decodes && prFontGlyphSvg(font, glyph, &svg);
    if (layered || documented) {
        key.palette = palette.index;
        key.colors = palette.colors;
        // An SVG document may take the text color anywhere, so its picture is kept by it.
        if (documented)
            key.foreground = foreground;
    } else if (decodes && prFontGlyphImage(font, glyph, pixelsPerEm, &image)) {
        key.strike = image.pixelsPerEm;
    } else {
        return nullptr;
    }
    uint32_t hash = hashOf(key);
    GlyphEntry* entry = find(cache, key, hash);
    if (entry != nullptr && !entry->foregrounded)
        return entry->picture;
    // Color layers that take the text color are kept by it, under an entry of their own beside the one that says so.
    if (layered && (entry != nullptr || prFontGlyphUsesForeground(font, glyph))) {
        if (entry == nullptr)
            add(cache, key, hash, nullptr, true);
        key.foreground = foreground;
        hash = hashOf(key);
        entry = find(cache, key, hash);
        if (entry != nullptr)
            return entry->picture;
    }
    PrDrawRecorder* recorder = cache->recorder;
    prDrawRecorderBegin(recorder);
    bool recorded = false;
    if (layered) {
        recorded = drawGlyphLayers(font, glyph, palette.palette, foreground, recorder);
    } else {
        recorded = prDrawGlyphDecoderSetDecode(cache->decoders, font, glyph, pixelsPerEm, palette.palette, foreground, recorder);
    }
    const PrDrawPicture* picture = nullptr;
    if (recorded && prDrawRecorderDepth(recorder) == 0) {
        picture = prDrawRecorderFinish(recorder);
        PrDrawPictureFacts facts = prDrawPictureFacts(picture);
        if (prRectIsEmpty(facts.bounds) && !facts.unbounded) {
            prDrawPictureRelease(picture);
            picture = nullptr;
        }
    }
    add(cache, key, hash, picture, false);
    return picture;
}

} // namespace pr_impl
