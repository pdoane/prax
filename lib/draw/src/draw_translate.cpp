// Translating plays: the walk that draws each item natively, lowered or rasterized, through a format's hooks.

#include "draw/src/draw_translate.h"

#include "pr/alloc.h"
#include "pr/draw_glyph.h"
#include "pr/draw_lower.h"
#include "pr/draw_picture.h"
#include "pr/draw_play.h"
#include "pr/float.h"
#include "pr/hash.h"
#include "pr/hash_index.h"
#include "pr/image_process.h"
#include "pr/mem.h"
#include "pr/raw_array.h"
#include "pr/text_buffer.h"

#include "draw/src/draw_border.h"
#include "draw/src/draw_bounds.h"
#include "draw/src/draw_lower.h"
#include "draw/src/draw_renderer.h"
#include "draw/src/draw_space.h"

namespace pr_impl {

namespace {

// How far, in the root's space, a curve that the walk flattens may lie from the curve.
constexpr float kTolerance = 0.05f;

// The draws after which a part that the walk rendered for a format that keeps it, and that no draw drew since, is
// forgotten: a part belongs to the pictures of a frame, which a frame that draws without it has moved on from.
constexpr uint32_t kPartAge = 2;

// The most pixels that an image which the walk renders or reads from a texture holds: past it, the image holds fewer at
// a lower density, so that what one draw costs a format is bounded whatever the play asks for.
constexpr double kImageMaxPixels = 4096.0 * 4096.0;

// The most scopes and embedded pictures that the walk enters one within another. A scope deeper than this is rasterized
// whole, so that the format's nesting, and the walk's own, is bounded whatever the play nests.
constexpr uint32_t kMaxDepth = 64;

// The most pieces of a nine-slice that the walk draws as images of their own: one of more rasterizes.
constexpr uint32_t kTranslateMaxPieces = 4096;

// A transform of the walk from the root, or the offset of an embedded picture, innermost first.
struct Step {
    const Step* PR_NULLABLE parent;
    const PrDrawTransform* PR_NULLABLE transform;
    PrDVec2 offset;                         // if `transform` is null
};

// Where the walk is: the space it draws in, the area of the root's space that the clips let through, the steps that
// made the space, and the picture that holds the items.
struct View {
    DrawSpace space;
    PrRect clip;
    const Step* PR_NULLABLE step;
    const PrDrawPicture* picture;
    uint32_t depth;                         // the scopes and embedded pictures that the walk is inside
};

bool supports(uint32_t mask, uint32_t bit) {
    return (mask & (1u << bit)) != 0;
}

bool brushIsNative(const PrDrawTranslateCaps& caps, const PrDrawBrush* PR_NULLABLE brush) {
    return brush == nullptr || (caps.brush != nullptr && caps.brush(brush));
}

// Returns true if a stroke has the form that every format strokes (PrDrawTranslateFormat::stroke), and the format
// paints it with `brush`, which it paints natively.
bool strokeIsNative(const PrDrawTranslateCaps& caps, const PrDrawStroke* stroke, const PrDrawBrush* PR_NULLABLE brush) {
    const PrPathStroke& s = stroke->shape;
    bool dashed = s.dashes != nullptr && s.dashCount != 0;
    bool joins = s.join == PrPathJoin_Miter || s.join == PrPathJoin_Round || s.join == PrPathJoin_Bevel;
    bool ends = s.startCap == s.endCap && s.startCap != PrPathCap_Triangle && (!dashed || s.dashCap == s.startCap);
    bool painted = brush == nullptr || (caps.flags & PrDrawTranslateFlag_BrushedStrokes) != 0;
    return stroke->align == PrDrawStrokeAlign_Center && (s.profile == nullptr || s.profileCount == 0) && joins &&
        ends && painted;
}

// Returns true if an image brush places texels of a texture, which a format draws as an image cut to the shape.
bool imageBrushLowers(const PrDrawBrush* brush) {
    return brush->kind == PrDrawBrushKind_Image && brush->image.source.kind == PrDrawSourceKind_Texture;
}

DrawTranslation decideLeaf(const PrDrawTranslateCaps& caps, PrDrawItem item) {
    PrDrawItemKind kind = prDrawItemKind(item);
    if (kind == PrDrawItemKind_Pixels || !supports(caps.composites, prDrawItemComposite(item)) ||
            !supports(caps.blendModes, prDrawItemBlendMode(item)))
        return DrawTranslation_Rasterized;
    switch (kind) {
        case PrDrawItemKind_Shape: {
            const PrDrawBrush* brush = prDrawItemBrush(item);
            const PrDrawStroke* stroke = prDrawItemStroke(item);
            if (!brushIsNative(caps, brush)) {
                bool lowers = stroke == nullptr && imageBrushLowers(brush);
                return lowers ? DrawTranslation_Lowered : DrawTranslation_Rasterized;
            }
            if (stroke == nullptr || strokeIsNative(caps, stroke, brush))
                return DrawTranslation_Native;
            return DrawTranslation_Lowered;
        }
        case PrDrawItemKind_Glyphs: {
            const PrDrawBrush* brush = prDrawItemBrush(item);
            const PrDrawStroke* stroke = prDrawItemStroke(item);
            bool native = brushIsNative(caps, brush) && (stroke == nullptr || strokeIsNative(caps, stroke, brush)) &&
                (prDrawItemGlyphs(item)->flags & PrDrawGlyphsFlag_Painted) == 0;
            return native ? DrawTranslation_Native : DrawTranslation_Rasterized;
        }
        case PrDrawItemKind_Shadow: {
            bool native = (caps.flags & PrDrawTranslateFlag_Shadows) != 0 && prDrawItemBrush(item) == nullptr;
            return native ? DrawTranslation_Native : DrawTranslation_Rasterized;
        }
        case PrDrawItemKind_Border:
            for (const PrDrawBorderSide& side : prDrawItemBorder(item)->sides) {
                if (side.width > 0 && !brushIsNative(caps, side.brush))
                    return DrawTranslation_Rasterized;
            }
            return DrawTranslation_Lowered;
        case PrDrawItemKind_Decoration:
            if (!brushIsNative(caps, prDrawItemBrush(item)))
                return DrawTranslation_Rasterized;
            return DrawTranslation_Lowered;
        case PrDrawItemKind_Image: {
            // A format draws an image's texels times an opacity, not times a color.
            PrColor color = prColorFromColor16(prDrawItemColor(item));
            const PrDrawImageDraw* image = prDrawItemImage(item);
            if (image->source.kind != PrDrawSourceKind_Texture || color.r != 1 || color.g != 1 || color.b != 1)
                return DrawTranslation_Rasterized;
            return image->slices != nullptr ? DrawTranslation_Lowered : DrawTranslation_Native;
        }
        default:
            return DrawTranslation_Rasterized;
    }
}

bool filterIsNative(const PrDrawTranslateCaps& caps, const PrDrawFilter* PR_NULLABLE filter, bool backdrop) {
    return filter == nullptr || (caps.filter != nullptr && caps.filter(filter, backdrop));
}

bool maskIsNative(const PrDrawTranslateCaps& caps, const PrDrawMask* PR_NULLABLE mask) {
    return mask == nullptr || ((caps.flags & PrDrawTranslateFlag_Masks) != 0 &&
        (mask->mode == PrDrawMaskMode_Alpha || mask->space == PrColorSpace_Srgb));
}

DrawTranslation decideLayer(const PrDrawTranslateCaps& caps, const PrDrawLayer& layer) {
    bool native = layer.projection == nullptr && filterIsNative(caps, layer.filter, false) &&
        filterIsNative(caps, layer.backdrop, true) && maskIsNative(caps, layer.mask) &&
        layer.space == PrColorSpace_Srgb && supports(caps.composites, layer.composite) &&
        supports(caps.blendModes, layer.blendMode) && (!layer.knockout || (caps.flags & PrDrawTranslateFlag_Knockout) != 0);
    return native ? DrawTranslation_Native : DrawTranslation_Rasterized;
}

PrDrawGeometry polylineGeometry(const PrPathPolyline* polyline, PrPathFillRule rule) {
    PrDrawGeometry g{.kind = PrDrawGeometryKind_Polyline, .rule = rule};
    g.polyline = polyline;
    return g;
}

// What decides the pixels of a part that the walk renders: the picture and the items, the space that they are drawn in,
// which places them in the image's pixels, and the image's extent. Padding-free, to compare and hash as bytes.
PR_NO_PADDING_BEGIN
struct PartSignature {
    uint64_t picture;
    uint64_t first;                 // the items' offsets in the picture's records
    uint64_t end;
    PrDAffine2 space;
    PrDAffine2 snap;
    PrUVec2 extent;
};
PR_NO_PADDING_END

// A part that the walk rendered for a format that keeps it, and the textures that its render read.
struct KeptPart {
    PartSignature signature;
    uint64_t id;                    // the part of its images' keys (PrDrawTranslateImageKey::part)
    uint32_t used;                  // the serial of the last draw that drew it
    RawArray<DrawReadTexture> textures;
};

uint32_t partHash(const PartSignature& signature) {
    return uint32_t(prHashBytes(&signature, sizeof(signature), 0));
}

// A translator's state.
struct Translator {
    PrDrawTranslateFormat format;
    PrDrawRenderer* PR_NULLABLE rasterizer;
    float rasterScale;
    PrDAffine2 root;                // the play's space to the root's, as the current draw places it
    PrRect area;                    // what shows of the root's space

    // The parts that the walk rendered for a format that keeps them (PrDrawTranslateFormat::held), by signature.
    RawArray<KeptPart> parts;
    HashIndex partIndex;
    uint64_t nextPart;
    uint32_t serial;                // the draws so far

    // Scratch, kept for its storage.
    RawArray<uint8_t> pixels;
    RawArray<uint8_t> levels[2];    // the mip levels of a texture's image, made one from the other
    RawArray<DrawReadTexture> read;
    PrTextBuffer text{};
    PrPath* path;
    PrPathPolyline outline;
    PrDrawBrush brush;              // a snapped image brush, for the leaf being drawn
    PrDrawRecorder* PR_NULLABLE recorder;
    const PrDrawPicture* PR_NULLABLE mask;   // the picture of the mask being drawn, which the walk recorded
};

bool anyReadsBeneath(const PrDrawTranslateCaps& caps, PrDrawItems items, bool blends);

// Returns true if facts with `flags` say that what they cover may read what lies beneath it.
bool mayReadBeneath(uint32_t flags) {
    const uint32_t reading = PrDrawPictureFlag_ReadsDestination | PrDrawPictureFlag_Adds;
    return (flags & reading) != 0 || (flags & PrDrawPictureFlag_ReadsBackdrop) != 0 ||
        (flags & PrDrawPictureFlag_WritesPixels) != 0;
}

// Returns true if the item reads what lies beneath it where the format does not draw it: a raster of it alone would not
// show what it reads. The item lies in the surface that it reads, or within native layers in that surface, which
// `blends` says that blending reads through: a backdrop reads through every layer up to a backdrop root, and blending
// only through layers that do not isolate what they hold. Written pixels replace the surface's.
bool readsBeneath(const PrDrawTranslateCaps& caps, PrDrawItem item, bool blends) {
    PrDrawItemKind kind = prDrawItemKind(item);
    if (kind == PrDrawItemKind_Pixels)
        return true;
    if (kind == PrDrawItemKind_Embed) {
        const PrDrawPicture* picture = prDrawItemEmbed(item)->picture;
        return mayReadBeneath(prDrawPictureFacts(picture).flags) && anyReadsBeneath(caps, prDrawPictureItems(picture), blends);
    }
    if (!prDrawItemIsScope(item)) {
        if (!blends || (prDrawItemComposite(item) == PrDrawComposite_SourceOver &&
                prDrawItemBlendMode(item) == PrDrawBlendMode_Normal))
            return false;
        return decideLeaf(caps, item) == DrawTranslation_Rasterized;
    }
    uint32_t flags = prDrawItemFacts(item).flags;
    if (!mayReadBeneath(flags))
        return false;
    if (kind != PrDrawItemKind_Layer)
        return anyReadsBeneath(caps, prDrawItemChildren(item), blends);
    // A rasterized layer reads what lies beneath it if its backdrop does, or if it blends. A native layer blends as the
    // format blends and reads its backdrop from what the format drew, and what it holds reads through it unless it is a
    // backdrop root.
    const PrDrawLayer& layer = *prDrawItemLayer(item);
    if (decideLayer(caps, layer) != DrawTranslation_Native)
        return blends || (flags & PrDrawPictureFlag_ReadsBackdrop) != 0;
    return !prDrawLayerIsBackdropRoot(&layer) &&
        anyReadsBeneath(caps, prDrawItemChildren(item), blends && !layer.isolated);
}

bool anyReadsBeneath(const PrDrawTranslateCaps& caps, PrDrawItems items, bool blends) {
    for (PrDrawItem item : items) {
        if (readsBeneath(caps, item, blends))
            return true;
    }
    return false;
}

// Returns the key of the first mark among the items, or zero.
uint64_t firstMark(PrDrawItems items) {
    for (PrDrawItem item : items) {
        PrDrawItemKind kind = prDrawItemKind(item);
        if (kind == PrDrawItemKind_Mark)
            return prDrawItemMark(item);
        uint64_t key = 0;
        if (kind == PrDrawItemKind_Embed) {
            const PrDrawPicture* picture = prDrawItemEmbed(item)->picture;
            if ((prDrawPictureFacts(picture).flags & PrDrawPictureFlag_Marks) != 0)
                key = firstMark(prDrawPictureItems(picture));
        } else if (prDrawItemIsScope(item) && (prDrawItemFacts(item).flags & PrDrawPictureFlag_Marks) != 0) {
            key = firstMark(prDrawItemChildren(item));
        }
        if (key != 0)
            return key;
    }
    return 0;
}

// The text of the glyph runs that a raster holds, as the walk gathers it, and where the last run ended in the root's
// space, so that runs apart are separated by a space.
struct Gathered {
    PrTextBuffer* text;
    PrVec2 end;
    float em;                       // the last run's em in the root's space, or zero before the first run
};

// Appends the run's text, in `space`, to what has been gathered. A run continues the last on the line that it ended, a
// little past where it ended; any other run is apart from it.
void gatherRun(Gathered& g, const PrFontGlyphRun* run, const DrawSpace& space) {
    if (run->text.size == 0 || run->glyphCount == 0)
        return;
    PrAffine2 m = space.affine;
    PrVec2 start = prAffine2MapPoint(m, run->glyphs[0].position);
    float em = run->size * prAffine2MaxScale(m);
    if (g.text->size != 0) {
        float slack = prF32Max(g.em, em);
        bool continues = prF32Abs(start.y - g.end.y) <= 0.3f * slack && start.x >= g.end.x - 0.1f * slack &&
            start.x <= g.end.x + 0.25f * slack;
        char last = g.text->data[g.text->size - 1];
        char next = run->text.data[0];
        bool spaced = last == ' ' || last == '\n' || last == '\t' || next == ' ' || next == '\n' || next == '\t';
        if (!continues && !spaced)
            prTextBufferAppendChar(g.text, ' ');
    }
    prTextBufferAppend(g.text, run->text);
    const PrFontGlyph& lastGlyph = run->glyphs[run->glyphCount - 1];
    float advance = prFontGlyphAdvance(run->font, lastGlyph.id, 0) * run->size;
    g.end = prAffine2MapPoint(m, PrVec2{lastGlyph.position.x + advance, lastGlyph.position.y});
    g.em = em;
}

// Appends the text of the glyph runs among the items, in `space`, in paint order.
void gatherText(Gathered& g, PrDrawItems items, const DrawSpace& space) {
    for (PrDrawItem item : items) {
        switch (prDrawItemKind(item)) {
            case PrDrawItemKind_Glyphs:
                gatherRun(g, &prDrawItemGlyphs(item)->run, space);
                break;
            case PrDrawItemKind_Transform: {
                DrawSpace inner = drawSpacePush(&space, prDrawItemTransform(item));
                if (!inner.degenerate)
                    gatherText(g, prDrawItemChildren(item), inner);
                break;
            }
            case PrDrawItemKind_Embed: {
                const PrDrawItemEmbedDraw* embed = prDrawItemEmbed(item);
                DrawSpace inner = drawSpaceMoved(&space, embed->offset);
                gatherText(g, prDrawPictureItems(embed->picture), inner);
                break;
            }
            default:
                if (prDrawItemIsScope(item))
                    gatherText(g, prDrawItemChildren(item), space);
                break;
        }
    }
}

// Returns the area of the root's space that facts in `space` may cover, or the area that shows if they are unbounded.
PrRect reachOf(const Translator& t, const DrawSpace& space, const PrDrawPictureFacts& facts) {
    if (facts.unbounded || !prRectIsFinite(facts.bounds))
        return t.area;
    if (prRectIsEmpty(facts.bounds))
        return PrRect{};
    return prRectOutset(prAffine2MapRect(space.affine, facts.bounds), facts.reach);
}

// Returns the space of `step` under `root`, walked from the root again.
DrawSpace replay(const Step* PR_NULLABLE step, PrDAffine2 root) {
    if (step == nullptr)
        return drawSpaceFromDAffine2(root);
    DrawSpace outer = replay(step->parent, root);
    if (step->transform != nullptr)
        return drawSpacePush(&outer, step->transform);
    return drawSpaceMoved(&outer, step->offset);
}

// Returns the paint of an image drawn at `opacity`.
PrDrawTranslatePaint imagePaint(float opacity, PrDrawComposite composite, PrDrawBlendMode blendMode) {
    return PrDrawTranslatePaint{
        .color = PrColor{1, 1, 1, opacity},
        .brushToUser = prAffine2Identity(),
        .composite = composite,
        .blendMode = blendMode,
    };
}

PrDrawTranslatePaint imagePaint(PrDrawItem item) {
    return imagePaint(prColorFromColor16(prDrawItemColor(item)).a, prDrawItemComposite(item),
        prDrawItemBlendMode(item));
}

void releaseTextures(RawArray<DrawReadTexture>& textures) {
    for (const DrawReadTexture& read : textures)
        prTextureRelease(read.texture);
    textures.clear();
}

// Returns true if every texture that a part's render read still holds what it held.
bool texturesCurrent(const KeptPart& part) {
    for (const DrawReadTexture& read : part.textures) {
        if (!drawTextureHolds(read.texture, read.changes))
            return false;
    }
    return true;
}

// Forgets the parts that no draw drew for kPartAge draws.
void forgetParts(Translator& t) {
    uint32_t kept = 0;
    for (uint32_t i = 0; i < t.parts.count; ++i) {
        KeptPart& part = t.parts.data[i];
        if (t.serial - part.used < kPartAge) {
            // The slot moved into is free: its part was forgotten, or moved on before it.
            if (kept != i) {
                t.parts.data[kept] = part;
                part.textures = RawArray<DrawReadTexture>{};
            }
            ++kept;
            continue;
        }
        releaseTextures(part.textures);
        part.textures.reset();
    }
    if (kept == t.parts.count)
        return;
    t.parts.count = kept;
    t.partIndex.clear();
    for (uint32_t i = 0; i < kept; ++i)
        t.partIndex.insert(partHash(t.parts.data[i].signature), i);
}

// Draws the items, which close every scope that they open, as an image of what the rasterizer renders for them where
// the walk is. The format's clips cut the image, so the render plays none. Returns the area of the root's space that
// the image covers, or an empty rect if it draws nothing.
PrRect rasterize(Translator& t, const View& view, PrDrawItems items) {
    PrRect bounds{};
    bool pixels = false;
    for (PrDrawItem item : items) {
        PrDrawPictureFacts facts = prDrawItemFacts(item);
        // A pixel more for antialiased and snapped edges.
        bounds = prRectUnion(bounds, prRectOutset(reachOf(t, view.space, facts), 1));
        pixels = pixels || (facts.flags & PrDrawPictureFlag_WritesPixels) != 0;
    }
    // Written pixels land in the root's units, from its origin.
    PrRect area = pixels ? t.area : prRectIntersect(view.clip, bounds);
    if (prRectIsEmpty(area) || t.rasterizer == nullptr)
        return PrRect{};
    double scale = pixels ? 1 : double(t.rasterScale);
    double width = double(area.right) - double(area.left);
    double height = double(area.bottom) - double(area.top);
    double side = prF64Max(width, height) * scale;
    if (side > double(kPrDrawRenderMaxSize))
        scale *= double(kPrDrawRenderMaxSize) / side;
    double count = width * height * scale * scale;
    if (count > kImageMaxPixels)
        scale *= prF64Sqrt(kImageMaxPixels / count);
    double left = pixels ? 0 : prF64Floor(double(area.left) * scale);
    double top = pixels ? 0 : prF64Floor(double(area.top) * scale);
    double right = prF64Min(prF64Ceil(double(area.right) * scale), left + double(kPrDrawRenderMaxSize));
    double bottom = prF64Min(prF64Ceil(double(area.bottom) * scale), top + double(kPrDrawRenderMaxSize));
    PrUVec2 extent{uint32_t(prF64Max(right - left, 0)), uint32_t(prF64Max(bottom - top, 0))};
    if (extent.x == 0 || extent.y == 0)
        return PrRect{};
    PrDAffine2 placement{scale, 0, 0, scale, -left, -top};
    DrawPart part{
        .picture = view.picture,
        .items = items,
        .space = replay(view.step, prDAffine2Concat(t.root, placement)),
        .target = prAffine2FromDAffine2(placement),
    };
    const PrDrawTranslateFormat& f = t.format;
    PrDrawTranslateImage image{
        .key = PrDrawTranslateImageKey{.alpha = PrTextureAlpha_Premultiplied},
        .pixels = PrPixelView{nullptr, 0, extent},
        .format = PrPixelFormat_Rgba8,
    };
    // A format that keeps what the walk rendered draws a part again from what it kept, while the part's pictures and
    // textures hold still. The walk's own mask picture is recorded again each time, so its parts are never the same.
    KeptPart* kept = nullptr;
    bool held = false;
    if (f.held != nullptr && view.picture != t.mask) {
        PartSignature signature{
            .picture = prDrawPictureId(view.picture),
            .first = uint64_t(reinterpret_cast<const uint8_t*>(items.first) -
                reinterpret_cast<const uint8_t*>(prDrawPictureItems(view.picture).first)),
            .end = uint64_t(reinterpret_cast<const uint8_t*>(items.last) -
                reinterpret_cast<const uint8_t*>(prDrawPictureItems(view.picture).first)),
            .space = part.space.daffine,
            .snap = part.space.snap,
            .extent = extent,
        };
        uint32_t hash = partHash(signature);
        uint32_t found = t.partIndex.find(hash, [&](uint32_t at) {
            return prMemEquals(&t.parts.data[at].signature, &signature, sizeof(signature));
        });
        if (found == kHashMissing) {
            found = t.parts.count;
            t.parts.push(KeptPart{.signature = signature});
            t.partIndex.insert(hash, found);
        }
        kept = &t.parts.data[found];
        kept->used = t.serial;
        image.key.part = kept->id;
        held = kept->id != 0 && texturesCurrent(*kept) && f.held(f.context, &image.key);
    }
    if (!held) {
        size_t stride = size_t(extent.x) * 4;
        t.pixels.resize(uint32_t(stride * extent.y));
        prMemZero(t.pixels.data, t.pixels.count);
        PrPixels drawn{t.pixels.data, stride, extent};
        releaseTextures(t.read);
        if (drawRendererRenderPartPixels(t.rasterizer, &part, drawn, PrPixelFormat_Rgba8,
                kept != nullptr ? &t.read : nullptr) != PrStatus_Ok)
            return PrRect{};
        image.pixels = prPixelsView(drawn);
        if (kept != nullptr) {
            releaseTextures(kept->textures);
            kept->textures.append(t.read.data, t.read.count);
            t.read.clear();
            kept->id = ++t.nextPart;
            image.key.part = kept->id;
        }
    }
    prTextBufferClear(&t.text);
    Gathered gathered{.text = &t.text};
    gatherText(gathered, items, part.space);
    image.text = prTextBufferView(&t.text);
    PrRect placed{float(left / scale), float(top / scale), float(right / scale), float(bottom / scale)};
    PrDrawTranslateScope mark{.kind = PrDrawTranslateScopeKind_Mark};
    mark.mark = firstMark(items);
    if (mark.mark != 0)
        f.push(f.context, &mark);
    PrDrawTranslatePaint paint = imagePaint(1, PrDrawComposite_SourceOver, PrDrawBlendMode_Normal);
    f.image(f.context, &image, PrRect{0, 0, float(extent.x), float(extent.y)}, placed, prAffine2Identity(),
        PrDrawSampling_Linear, &paint);
    mark.bounds = prRectIntersect(placed, view.clip);
    if (mark.mark != 0)
        f.pop(f.context, &mark);
    return mark.bounds;
}

PrRect rasterizeItem(Translator& t, const View& view, PrDrawItem item) {
    return rasterize(t, view, PrDrawItems{item.record, prDrawItemNext(item).record});
}

// Writes to `out` the transform from a brush's space to the space that `toRoot` maps to the root's, for a draw in
// `space` whose fill geometry has `bounds`. Returns false if the brush paints nothing.
bool brushToUser(const PrDrawBrush* brush, const DrawSpace& space, PrRect bounds, PrAffine2 toRoot, PrAffine2* out) {
    PrAffine2 rootToBrush;
    if (!drawBrushFromTarget(brush, space.affine, prAffine2Identity(), bounds, &rootToBrush))
        return false;
    return prAffine2Invert(prAffine2Concat(toRoot, rootToBrush), out);
}

// Writes the paint of a painting leaf for geometry that `toRoot` maps to the root's space to `out`. A brush places
// itself by the bounds of the geometry, which `bounds` returns only when a brush asks for them. A snapped leaf's image
// brush is snapped into t.brush, which the paint refers to. Returns false if it paints nothing.
template <typename Bounds>
bool paintOf(Translator& t, PrDrawItem item, const DrawSpace& space, PrAffine2 toRoot, Bounds bounds,
        PrDrawTranslatePaint* out) {
    const PrDrawBrush* brush = prDrawItemBrush(item);
    if (brush != nullptr && brush->kind == PrDrawBrushKind_Image && prDrawItemEdges(item) == PrDrawEdges_Snapped) {
        t.brush = drawSpaceSnapBrush(&space, brush, PrDrawEdges_Snapped);
        brush = &t.brush;
    }
    *out = PrDrawTranslatePaint{
        .color = prColorFromColor16(prDrawItemColor(item)),
        .brush = brush,
        .brushToUser = prAffine2Identity(),
        .composite = prDrawItemComposite(item),
        .blendMode = prDrawItemBlendMode(item),
    };
    return brush == nullptr || brushToUser(brush, space, bounds(), toRoot, &out->brushToUser);
}

// The texels of a texture that an image holds, and how a rect of the texture's texels maps into the image's.
struct TextureImage {
    PrDrawTranslateImage image;
    PrVec2 origin;                  // the image's first texel, in the texture's
    PrVec2 scale;                   // the image's texels for each of the texture's

    PrRect toImage(PrRect r) const {
        return PrRect{
            (r.left - origin.x) * scale.x, (r.top - origin.y) * scale.y,
            (r.right - origin.x) * scale.x, (r.bottom - origin.y) * scale.y,
        };
    }
};

// Where an image draws a rect of a texture's texels: on a rect of a space that `toRoot` maps to the root's.
struct TexturePiece {
    PrRect texels;
    PrRect destination;
};

// Returns the texels of the texture's view that `source`, a rect of the source's texels, maps to.
PrRect viewTexels(const PrTextureView& view, const PrDrawSource& source, PrRect rect) {
    return prTextureViewRect(&view, rect, source.orientation);
}

// Writes to `out` the image of a Texture source that draws `pieces`, rects of its texture's texels each stretched over
// a destination that `toRoot` maps to the root's space. The image holds the texels that the pieces can show within
// `shown`, an area of the root's space, and the filter's reach around them, at the mip level whose density in the
// root's space is the least that still reaches the rasterizer's: under twice the raster scale, and at least it. The
// image holds no texels if the format reads the texture itself. Returns false if the texture holds nothing, if neither
// the format nor the rasterizer's device reads it, or if no texel can show.
bool textureImage(Translator& t, const PrTextureView& view, const TexturePiece* pieces,
        uint32_t count, PrAffine2 toRoot, PrRect shown, TextureImage* out) {
    if (view.texture.id == 0)
        return false;
    bool read = (t.format.caps.flags & PrDrawTranslateFlag_Textures) != 0 && view.alpha == PrTextureAlpha_Premultiplied;
    PrGpuNativeTexture held{};
    PrPixelFormat format = PrPixelFormat_Rgba8;
    PrPixels p{.extent = view.extent};
    if (!read) {
        if (t.rasterizer == nullptr ||
                !prGpuTextureNative(prDrawRendererDevice(t.rasterizer), view.texture, PrGpuNativeTextureKind_Pixels, &held) ||
                !prGpuFormatToPixelFormat(prGpuFormatPlain(held.pixels.format), &format))
            return false;
        p = held.pixels.pixels;
    }
    // The least density of texels in the root's space, along either of the texture's axes, over the pieces.
    float columnLength = prF32Sqrt(toRoot.a * toRoot.a + toRoot.b * toRoot.b);
    float rowLength = prF32Sqrt(toRoot.c * toRoot.c + toRoot.d * toRoot.d);
    float density = kPrF32Max;
    PrRect visible{};
    PrAffine2 fromRoot;
    bool invertible = prAffine2Invert(toRoot, &fromRoot);
    for (uint32_t i = 0; i < count; ++i) {
        const TexturePiece& piece = pieces[i];
        float across = prRectWidth(piece.texels) / (prRectWidth(piece.destination) * columnLength);
        float down = prRectHeight(piece.texels) / (prRectHeight(piece.destination) * rowLength);
        float least = prF32Min(prF32Abs(across), prF32Abs(down));
        if (prF32IsFinite(least))
            density = prF32Min(density, least);
        // What of the piece shows: the area that shows, in the destination's space, cut to the destination and mapped
        // to the piece's texels.
        PrRect cut = piece.destination;
        if (invertible)
            cut = prRectIntersect(cut, prAffine2MapRect(fromRoot, shown));
        if (prRectIsEmpty(cut))
            continue;
        float sx = prRectWidth(piece.texels) / prRectWidth(piece.destination);
        float sy = prRectHeight(piece.texels) / prRectHeight(piece.destination);
        PrRect texels{
            piece.texels.left + (cut.left - piece.destination.left) * sx,
            piece.texels.top + (cut.top - piece.destination.top) * sy,
            piece.texels.left + (cut.right - piece.destination.left) * sx,
            piece.texels.top + (cut.bottom - piece.destination.top) * sy,
        };
        texels = PrRect{
            prF32Min(texels.left, texels.right), prF32Min(texels.top, texels.bottom),
            prF32Max(texels.left, texels.right), prF32Max(texels.top, texels.bottom),
        };
        visible = prRectIsEmpty(visible) ? texels : prRectUnion(visible, texels);
    }
    if (prRectIsEmpty(visible))
        return false;
    // A level halves each axis, rounding down, until the density reaches under twice the raster scale. Only texels in
    // memory are reduced; a format that reads the texture itself samples it as it will.
    uint8_t level = 0;
    bool levels = !read && (format == PrPixelFormat_Rgba8 || format == PrPixelFormat_Bgra8 ||
        format == PrPixelFormat_RgbaF16);
    if (levels) {
        while (density != kPrF32Max && density >= 2 * t.rasterScale && level < 16) {
            density /= 2;
            ++level;
        }
    }
    // Filtering reads a texel past what shows, at the level's size.
    float margin = float(1u << level);
    PrIRect crop = prIRectIntersect(prIRectRoundOut(prRectOutset(visible, margin)),
        PrIRect{0, 0, int32_t(p.extent.x), int32_t(p.extent.y)});
    // Every piece's texels lie within the image's, so a piece's source never reaches past it.
    PrRect touched{};
    for (uint32_t i = 0; i < count; ++i)
        touched = i == 0 ? pieces[i].texels : prRectUnion(touched, pieces[i].texels);
    crop = prIRectIntersect(crop, prIRectRoundOut(touched));
    if (prIRectIsEmpty(crop))
        return false;
    PrUVec2 extent{uint32_t(prIRectWidth(crop)), uint32_t(prIRectHeight(crop))};
    // An image past the most pixels that the walk gives a format holds a level that is within them.
    auto pixelsAt = [&](uint8_t l) {
        return double(prF64Max(double(extent.x >> l), 1)) * double(prF64Max(double(extent.y >> l), 1));
    };
    while (levels && level < 16 && pixelsAt(level) > kImageMaxPixels)
        ++level;
    *out = TextureImage{
        .image = PrDrawTranslateImage{
            .key = PrDrawTranslateImageKey{.texture = view.texture, .texels = crop, .alpha = view.alpha, .level = level},
            .pixels = PrPixelView{nullptr, 0, extent},
            .format = format,
        },
        .origin = PrVec2{float(crop.left), float(crop.top)},
        .scale = PrVec2{1, 1},
    };
    if (read)
        return true;
    size_t bytes = prPixelFormatSize(format);
    PrPixelView level0{p.data + size_t(crop.top) * p.stride + size_t(crop.left) * bytes, p.stride, extent};
    PrPixelView above = level0;
    for (uint8_t l = 0; l < level; ++l) {
        PrUVec2 below{above.extent.x > 1 ? above.extent.x / 2 : 1, above.extent.y > 1 ? above.extent.y / 2 : 1};
        RawArray<uint8_t>& storage = t.levels[l & 1];
        storage.resize(uint32_t(size_t(below.x) * below.y * bytes));
        PrPixels made{storage.data, size_t(below.x) * bytes, below};
        prImageMipLevel(above, made, format);
        above = prPixelsView(made);
    }
    out->image.pixels = above;
    out->scale = PrVec2{float(above.extent.x) / float(extent.x), float(above.extent.y) / float(extent.y)};
    return true;
}

// Draws an image brush over a filled shape as the image cut to the shape, if the brush places its texels once, over a
// tile that holds the whole shape. Returns false if it does not.
bool drawImageBrush(Translator& t, const View& view, PrDrawItem item, const PrDrawGeometry& g) {
    const PrDrawBrush* brush = prDrawItemBrush(item);
    const PrDrawSource& source = brush->image.source;
    PrAffine2 toUser;
    PrAffine2 fromUser;
    PrRect bounds = drawGeometryBounds(&g);
    if (!brushToUser(brush, view.space, bounds, view.space.affine, &toUser) || !prAffine2Invert(toUser, &fromUser))
        return false;
    PrRect tile = drawSpaceSnapBrush(&view.space, brush, prDrawItemEdges(item)).image.tiles.tile;
    // The shape lies within the tile, so that nothing past the tile's edges shows. A little slack allows for rounding
    // where the shape is the tile.
    PrRect shape = prAffine2MapRect(fromUser, bounds);
    float slack = 1e-3f * prF32Max(tile.right - tile.left, tile.bottom - tile.top);
    if (shape.left < tile.left - slack || shape.top < tile.top - slack || shape.right > tile.right + slack ||
            shape.bottom > tile.bottom + slack)
        return false;
    PrTextureView textureView{};
    prTextureView(source.texture, &textureView);
    PrAffine2 toRoot = prAffine2Concat(toUser, view.space.affine);
    TexturePiece piece{viewTexels(textureView, source, source.rect), tile};
    PrRect shown = prRectIntersect(view.clip, prAffine2MapRect(view.space.affine, bounds));
    TextureImage image{};
    if (!textureImage(t, textureView, &piece, 1, toRoot, shown, &image))
        return false;
    const PrDrawTranslateFormat& f = t.format;
    PrDrawTranslateScope clip{.kind = PrDrawTranslateScopeKind_Clip};
    clip.clip.geometry = g;
    clip.clip.transform = view.space.affine;
    f.push(f.context, &clip);
    PrDrawTranslatePaint paint = imagePaint(item);
    f.image(f.context, &image.image, image.toImage(piece.texels), tile, toRoot, brush->image.sampling, &paint);
    f.pop(f.context, &clip);
    return true;
}

// Fills the outline in t.outline, in the root's space, with the leaf's paint, which a brush places by `bounds`.
bool fillOutline(Translator& t, const View& view, PrDrawItem item, PrRect bounds, PrPathFillRule rule,
        PrAffine2 transform) {
    PrDrawTranslatePaint paint;
    if (!paintOf(t, item, view.space, transform, [&] { return bounds; }, &paint))
        return false;
    PrDrawGeometry outline = polylineGeometry(&t.outline, rule);
    t.format.fill(t.format.context, &outline, transform, &paint);
    return true;
}

bool drawShape(Translator& t, const View& view, PrDrawItem item) {
    const PrDrawTranslateFormat& f = t.format;
    PrDrawGeometry recorded = prDrawItemGeometry(item);
    PrDrawGeometry g = drawSpaceSnapGeometry(&view.space, &recorded, prDrawItemEdges(item));
    const PrDrawStroke* stroke = prDrawItemStroke(item);
    const PrDrawBrush* brush = prDrawItemBrush(item);
    if (!brushIsNative(f.caps, brush))
        return drawImageBrush(t, view, item, g);
    if (stroke != nullptr && !strokeIsNative(f.caps, stroke, brush)) {
        // A stroke lowers into its outline in the root's space.
        prPathClear(t.path);
        prDrawGeometryToPath(&g, t.path);
        prPathPolylineClear(&t.outline);
        drawStrokeLower(t.path, stroke, view.space.affine, kTolerance, &t.outline);
        PrRect bounds = brush != nullptr ? drawGeometryBounds(&g) : PrRect{};
        return fillOutline(t, view, item, bounds, PrPathFillRule_NonZero, prAffine2Identity());
    }
    PrDrawTranslatePaint paint;
    if (!paintOf(t, item, view.space, view.space.affine, [&] { return drawGeometryBounds(&g); }, &paint))
        return true;
    if (stroke != nullptr)
        f.stroke(f.context, &g, stroke, view.space.affine, &paint);
    else
        f.fill(f.context, &g, view.space.affine, &paint);
    return true;
}

struct BorderEmit {
    Translator* translator;
    const View* view;
    const PrDrawBorder* border;
    PrDrawItem item;
};

void emitBorderPiece(void* PR_NULLABLE context, const DrawBorderPiece* piece, const PrPathPolyline* shape) {
    BorderEmit& e = *static_cast<BorderEmit*>(context);
    const PrDrawTranslateFormat& f = e.translator->format;
    const DrawSpace& space = e.view->space;
    const PrDrawBrush* brush = e.border->sides[piece->side].brush;
    PrDrawTranslatePaint paint{
        .color = piece->color,
        .brush = brush,
        .brushToUser = prAffine2Identity(),
        .composite = prDrawItemComposite(e.item),
        .blendMode = prDrawItemBlendMode(e.item),
    };
    if (brush != nullptr && !brushToUser(brush, space, e.border->shape.rect, space.affine, &paint.brushToUser))
        return;
    PrDrawGeometry g = polylineGeometry(shape, piece->rule);
    f.fill(f.context, &g, space.affine, &paint);
}

bool drawImage(Translator& t, const View& view, PrDrawItem item) {
    const PrDrawImageDraw* draw = prDrawItemImage(item);
    const PrDrawSource& source = draw->source;
    if (source.kind != PrDrawSourceKind_Texture)
        return false;
    PrTextureView textureView{};
    prTextureView(source.texture, &textureView);
    const PrDrawTranslateFormat& f = t.format;
    PrDrawTranslatePaint paint = imagePaint(item);
    PrRect shown = prRectIntersect(view.clip, prAffine2MapRect(view.space.affine, draw->destination));
    if (draw->slices == nullptr) {
        TexturePiece piece{viewTexels(textureView, source, source.rect), draw->destination};
        TextureImage image{};
        if (!textureImage(t, textureView, &piece, 1, view.space.affine, shown, &image))
            return false;
        f.image(f.context, &image.image, image.toImage(piece.texels), draw->destination, view.space.affine,
            draw->sampling, &paint);
        return true;
    }
    // A nine-slice is the images of its pieces that show, whose sources lie within the source's rect. They share one
    // image. A format has no image that repeats, so one of more than kTranslateMaxPieces pieces that show rasterizes.
    DrawNineSliceMap map{};
    PrAffine2 toUser{};
    if (!drawNineSliceMap(draw->slices, source.rect, draw->destination, &map) || prRectIsEmpty(shown) ||
            !prAffine2Invert(view.space.affine, &toUser))
        return true;
    PrRect area = prAffine2MapRect(toUser, shown);
    PrDrawImageRect rects[16];
    uint32_t count = drawNineSlicePieces(map, area, rects, 16);
    if (count > kTranslateMaxPieces)
        return false;
    RawArray<PrDrawImageRect> more;
    const PrDrawImageRect* all = rects;
    if (count > 16) {
        more.resize(count);
        drawNineSlicePieces(map, area, more.data, count);
        all = more.data;
    }
    RawArray<TexturePiece> pieces;
    pieces.resize(count);
    for (uint32_t i = 0; i < count; ++i)
        pieces.data[i] = TexturePiece{viewTexels(textureView, source, all[i].source), all[i].destination};
    TextureImage image{};
    if (textureImage(t, textureView, pieces.data, count, view.space.affine, shown, &image)) {
        for (uint32_t i = 0; i < count; ++i) {
            f.image(f.context, &image.image, image.toImage(pieces.data[i].texels), pieces.data[i].destination,
                view.space.affine, draw->sampling, &paint);
        }
    }
    pieces.reset();
    more.reset();
    return true;
}

// Draws a shadow through the format, in the space that its offset moves it to: a non-scaling shadow's offset and blur
// are in target pixels.
void drawShadow(Translator& t, const View& view, PrDrawItem item) {
    const PrDrawShadow& shadow = *prDrawItemShadow(item);
    DrawShadowPlace place{};
    if (!drawShadowPlace(&shadow, view.space.affine, &place))
        return;
    PrDrawTranslatePaint paint{
        .color = prColorFromColor16(prDrawItemColor(item)),
        .brushToUser = prAffine2Identity(),
        .composite = prDrawItemComposite(item),
        .blendMode = prDrawItemBlendMode(item),
    };
    const PrDrawTranslateFormat& f = t.format;
    f.shadow(f.context, shadow.kind, place.shape, place.caster, place.sigma, place.toTarget, &paint);
}

// Draws a leaf natively or lowered. Returns false, having drawn nothing, if it must rasterize.
bool drawLeaf(Translator& t, const View& view, PrDrawItem item) {
    const PrDrawTranslateFormat& f = t.format;
    const DrawSpace& space = view.space;
    switch (prDrawItemKind(item)) {
        case PrDrawItemKind_Shape:
            return drawShape(t, view, item);
        case PrDrawItemKind_Glyphs: {
            const PrDrawItemGlyphsDraw* glyphs = prDrawItemGlyphs(item);
            PrDrawTranslatePaint paint;
            if (paintOf(t, item, space, space.affine, [&] { return glyphs->bounds; }, &paint))
                f.glyphs(f.context, &glyphs->run, space.affine, prDrawItemStroke(item), &paint);
            return true;
        }
        case PrDrawItemKind_Border: {
            PrDrawBorder border = *prDrawItemBorder(item);
            if (prDrawItemEdges(item) == PrDrawEdges_Snapped)
                border = drawSpaceSnapBorder(&space, &border);
            BorderEmit emit{&t, &view, &border, item};
            DrawBorderShape shape{};
            drawBorderAnalyze(&border, &shape);
            drawBorderLower(shape, kTolerance / prAffine2MaxScale(space.affine), emitBorderPiece, &emit);
            return true;
        }
        case PrDrawItemKind_Decoration: {
            const PrDrawDecoration* decoration = prDrawItemDecoration(item);
            prPathPolylineClear(&t.outline);
            drawDecorationOutline(decoration, kTolerance / prAffine2MaxScale(space.affine), &t.outline);
            fillOutline(t, view, item, drawDecorationBounds(decoration), PrPathFillRule_NonZero, space.affine);
            return true;
        }
        case PrDrawItemKind_Image:
            return drawImage(t, view, item);
        case PrDrawItemKind_Shadow:
            drawShadow(t, view, item);
            return true;
        default:
            return false;
    }
}

PrRect walkItems(Translator& t, const View& view, PrDrawItems items, bool surface);

// Returns the format's scope of a clip in `view`, and narrows the view's clip to the clip's bounds.
PrDrawTranslateScope clipScope(View& view, const PrDrawClip& clip) {
    PrDrawTranslateScope scope{.kind = PrDrawTranslateScopeKind_Clip};
    scope.clip.geometry = clip.target ? clip.geometry : drawSpaceSnapGeometry(&view.space, &clip.geometry, clip.edges);
    scope.clip.transform = clip.target ? prAffine2Identity() : view.space.affine;
    PrRect bounds = prAffine2MapRect(scope.clip.transform, drawGeometryBounds(&scope.clip.geometry));
    view.clip = prRectIntersect(view.clip, bounds);
    return scope;
}

// Draws a layer's mask: its brush over `area`, the layer's result area in the layer's space, or over what shows of the
// layer if that is empty. The fill is a picture of its own, so that a brush that the format does not paint rasterizes
// as any item does.
void walkMask(Translator& t, const View& view, const PrDrawLayer& layer, PrRect area) {
    PrAffine2 fromRoot;
    if (prRectIsEmpty(area)) {
        if (!prAffine2Invert(view.space.affine, &fromRoot))
            return;
        area = prAffine2MapRect(fromRoot, view.clip);
    }
    // The recorder is the walk's own, which records nothing else.
    if (t.recorder == nullptr)
        t.recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(t.recorder);
    PrDrawGeometry rect = prDrawGeometryRect(area);
    prDrawShape(t.recorder, rect, PrDrawPaint{.color = PR_COLOR16(1, 1, 1, 1), .brush = &layer.mask->brush});
    const PrDrawPicture* picture = prDrawRecorderFinish(t.recorder);
    const PrDrawPicture* outer = t.mask;
    t.mask = picture;
    View inner{view.space, view.clip, view.step, picture, view.depth + 1};
    walkItems(t, inner, prDrawPictureItems(picture), true);
    t.mask = outer;
    prDrawPictureRelease(picture);
}

// Draws a native layer as a layer of the format, cut by its clip, and returns the area that it covers.
PrRect walkLayer(Translator& t, View view, PrDrawItem item) {
    const PrDrawTranslateFormat& f = t.format;
    ++view.depth;
    const PrDrawLayer& layer = *prDrawItemLayer(item);
    PrDrawTranslateScope clip{};
    if (layer.clip != nullptr)
        clip = clipScope(view, *layer.clip);
    PrRect area{};
    if (prDrawLayerResultArea(&layer, &area))
        view.clip = prRectIntersect(view.clip, prRectOutset(prAffine2MapRect(view.space.affine, area), 1));
    if (prRectIsEmpty(view.clip))
        return PrRect{};
    PrDrawTranslateScope scope{.kind = PrDrawTranslateScopeKind_Layer, .bounds = view.clip};
    scope.layer.filter = layer.filter;
    scope.layer.backdrop = layer.backdrop;
    scope.layer.transform = view.space.affine;
    scope.layer.opacity = prF32Clamp(layer.opacity, 0, 1);
    scope.layer.composite = layer.composite;
    scope.layer.blendMode = layer.blendMode;
    scope.layer.isolated = layer.isolated;
    scope.layer.knockout = layer.knockout;
    scope.layer.backdropRoot = prDrawLayerIsBackdropRoot(&layer);
    if (layer.clip != nullptr)
        f.push(f.context, &clip);
    f.push(f.context, &scope);
    PrRect covered = walkItems(t, view, prDrawItemChildren(item), true);
    if (layer.mask != nullptr) {
        PrDrawTranslateScope mask{.kind = PrDrawTranslateScopeKind_Mask, .bounds = view.clip};
        mask.mask.mode = layer.mask->mode;
        mask.mask.invert = layer.mask->invert;
        f.push(f.context, &mask);
        walkMask(t, view, layer, area);
        f.pop(f.context, &mask);
    }
    f.pop(f.context, &scope);
    if (layer.clip != nullptr)
        f.pop(f.context, &clip);
    return covered;
}

// Draws an item and returns the area of the root's space that it covers, or an empty rect.
PrRect walkItem(Translator& t, const View& view, PrDrawItem item) {
    const PrDrawTranslateFormat& f = t.format;
    PrRect reach = prRectIntersect(view.clip, reachOf(t, view.space, prDrawItemFacts(item)));
    if (prRectIsEmpty(reach))
        return PrRect{};
    // Past the deepest nesting that the walk enters, a scope is one image.
    if (view.depth >= kMaxDepth && (prDrawItemIsScope(item) || prDrawItemKind(item) == PrDrawItemKind_Embed))
        return rasterizeItem(t, view, item);
    switch (prDrawItemKind(item)) {
        case PrDrawItemKind_Transform: {
            const PrDrawTransform* transform = prDrawItemTransform(item);
            Step step{view.step, transform, {}};
            View inner{drawSpacePush(&view.space, transform), view.clip, &step, view.picture, view.depth + 1};
            if (inner.space.degenerate)
                return PrRect{};
            return walkItems(t, inner, prDrawItemChildren(item), false);
        }
        case PrDrawItemKind_Clip: {
            View inner = view;
            ++inner.depth;
            PrDrawTranslateScope scope = clipScope(inner, prDrawItemClip(item));
            if (prRectIsEmpty(inner.clip))
                return PrRect{};
            f.push(f.context, &scope);
            PrRect covered = walkItems(t, inner, prDrawItemChildren(item), false);
            f.pop(f.context, &scope);
            return covered;
        }
        case PrDrawItemKind_Layer:
            if (decideLayer(f.caps, *prDrawItemLayer(item)) != DrawTranslation_Native)
                return rasterizeItem(t, view, item);
            return walkLayer(t, view, item);
        case PrDrawItemKind_Mark: {
            PrDrawTranslateScope scope{.kind = PrDrawTranslateScopeKind_Mark};
            scope.mark = prDrawItemMark(item);
            f.push(f.context, &scope);
            View inner = view;
            ++inner.depth;
            scope.bounds = walkItems(t, inner, prDrawItemChildren(item), false);
            f.pop(f.context, &scope);
            return scope.bounds;
        }
        case PrDrawItemKind_Embed: {
            const PrDrawItemEmbedDraw* embed = prDrawItemEmbed(item);
            Step step{view.step, nullptr, embed->offset};
            View inner{drawSpaceMoved(&view.space, embed->offset), view.clip, &step, embed->picture, view.depth + 1};
            return walkItems(t, inner, prDrawPictureItems(embed->picture), false);
        }
        default:
            if (decideLeaf(f.caps, item) == DrawTranslation_Rasterized || !drawLeaf(t, view, item))
                return rasterizeItem(t, view, item);
            return reach;
    }
}

// Draws sibling items in paint order. In a surface, the start of a layer or of the play, the items up to the last that
// reads what lies beneath it where the format does not draw it are one image, so that it reads what they drew.
PrRect walkItems(Translator& t, const View& view, PrDrawItems items, bool surface) {
    PrRect covered{};
    if (surface) {
        const PrDrawRecord* split = nullptr;
        for (PrDrawItem item : items) {
            if (readsBeneath(t.format.caps, item, true))
                split = prDrawItemNext(item).record;
        }
        if (split != nullptr) {
            covered = rasterize(t, view, PrDrawItems{items.first, split});
            items.first = split;
        }
    }
    for (PrDrawItem item : items)
        covered = prRectUnion(covered, walkItem(t, view, item));
    return covered;
}

void walkPicture(Translator& t, const PrDrawPicture* picture) {
    View root{drawSpaceFromDAffine2(t.root), t.area, nullptr, picture, 0};
    if (root.space.degenerate || prDrawPictureMisses(picture, root.space.affine, t.area))
        return;
    walkItems(t, root, prDrawPictureItems(picture), true);
}

} // namespace

DrawTranslation drawTranslateDecide(const PrDrawTranslateCaps& caps, PrDrawItem item) {
    switch (prDrawItemKind(item)) {
        case PrDrawItemKind_Transform:
        case PrDrawItemKind_Clip:
        case PrDrawItemKind_Mark:
        case PrDrawItemKind_Embed:
        case PrDrawItemKind_Scroll:
        case PrDrawItemKind_Slot:
        case PrDrawItemKind_Region:
            return DrawTranslation_Native;
        case PrDrawItemKind_Layer:
            return decideLayer(caps, *prDrawItemLayer(item));
        default:
            return decideLeaf(caps, item);
    }
}

} // namespace pr_impl

using namespace pr_impl;

struct PrDrawTranslator : Translator {};

PrDrawTranslator* prDrawTranslatorCreate(const PrDrawTranslateFormat* format,
        PrDrawRenderer* PR_NULLABLE rasterizer, float rasterScale) {
    PR_ASSERT(prF32IsFinite(rasterScale) && rasterScale > 0);
    PrDrawTranslator* t = allocZeroed<PrDrawTranslator>();
    t->format = *format;
    t->rasterizer = rasterizer;
    t->rasterScale = rasterScale;
    t->path = prPathCreate();
    return t;
}

void prDrawTranslatorDestroy(PrDrawTranslator* PR_NULLABLE translator) {
    if (translator == nullptr)
        return;
    Translator& t = *translator;
    for (KeptPart& part : t.parts) {
        releaseTextures(part.textures);
        part.textures.reset();
    }
    t.parts.reset();
    t.partIndex.reset();
    releaseTextures(t.read);
    t.read.reset();
    t.pixels.reset();
    t.levels[0].reset();
    t.levels[1].reset();
    prTextBufferReset(&t.text);
    prPathDestroy(t.path);
    prPathPolylineReset(&t.outline);
    prDrawRecorderDestroy(t.recorder);
    prMemoryFree(translator);
}

void prDrawTranslatorDraw(PrDrawTranslator* translator, const PrDrawPlay* play, PrDAffine2 transform, PrRect area) {
    Translator& t = *translator;
    t.root = transform;
    t.area = area;
    ++t.serial;
    if (t.parts.count != 0)
        forgetParts(t);
    if (play->picture == nullptr)
        return;
    // A play with keyed scopes or slots is walked as the picture that flattens it.
    const PrDrawPicture* picture = prDrawPlayPicture(play);
    walkPicture(t, picture);
    prDrawPictureRelease(picture);
}
