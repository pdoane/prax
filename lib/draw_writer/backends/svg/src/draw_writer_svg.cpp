// The SVG writer, which writes each page's play as an SVG 2 document of its own, since SVG has no pages.
//
// SVG is written for interchange: what lib/draw expresses and SVG has a form of stays in that form. Masks are masks,
// filters are filter primitives, box shadows are blurred paths, and glyphs are outlines placed by use. A group carries
// the transform that its leaves share, so a leaf is written in the group's space.
//
// SVG2 - https://www.w3.org/TR/SVG2/. Filter Effects 1 - https://www.w3.org/TR/filter-effects-1/. CSS Masking 1 -
// https://www.w3.org/TR/css-masking-1/.

#include "pr/draw_writer_svg.h"

#include "pr/alloc.h"
#include "pr/base64.h"
#include "pr/draw_filter.h"
#include "pr/draw_glyph.h"
#include "pr/draw_lower.h"
#include "pr/draw_translate.h"
#include "pr/draw_writer_backend.h"
#include "pr/float.h"
#include "pr/hash_index.h"
#include "pr/mem.h"
#include "pr/raw_array.h"
#include "pr/string_ops.h"

#include "draw_writer/backends/shared/src/draw_writer_shared.h"

namespace pr_impl {

namespace {

// Glyph outlines are defined in thousandths of an em, and placed in them: a tenth of a unit, a ten-thousandth of an em,
// is finer than any size that text is read at.
constexpr float kGlyphUnits = 1000;
constexpr uint32_t kGlyphDecimals = 1;

// A glyph whose outline the document defines, by its font's id and its id in the font.
struct SvgGlyph {
    uint64_t font;
    uint16_t id;
    bool outlined;              // true if the glyph has an outline, which a path defines
};

// An image of a texture that the document defines once, however often it is drawn.
struct SvgImage {
    PrDrawTranslateImageKey key;
    uint32_t id;
};

// A layer that is open: where its group's opening tag ends in the content it is written in, so that a mask can join it.
struct SvgOpenLayer {
    PrTextBuffer* out;
    uint32_t tagEnd;
    bool inverse;               // the group is in the layer's space, and holds a group of `fromRoot` in the root's
    PrAffine2 fromRoot;
};

struct SvgWriter : PrDrawWriter {
    PrDrawWriterOptions options;
    PrDrawTranslator* translator;
    PrDrawWriterDocumentDesc document;
    PrTextBuffer defs{};
    PrTextBuffer glyphDefs{};   // the glyphs' outlines, which other definitions use
    PrTextBuffer body{};
    PrTextBuffer scratch{};
    RawArray<uint8_t> rgba;
    RawArray<uint8_t> png;
    PrTextBuffer encoded{};
    RawArray<PrDrawGradientStop> stops;
    RawArray<SvgGlyph> glyphs;
    HashIndex glyphIndex;
    RawArray<SvgImage> images;
    HashIndex imageIndex;
    PrPath* path;
    uint32_t nextId;
    uint32_t page;              // the index of the next page, which is the output that it is written to

    // Where leaves are written: the body, or the content of a mask being written. Masks' contents nest.
    RawArray<PrTextBuffer*> outputs;
    RawArray<PrTextBuffer*> spare;
    RawArray<SvgOpenLayer> layers;

    // The transform of the group that the leaves just written share, if `grouped`.
    bool grouped;
    PrAffine2 groupTransform;
};

uint32_t glyphHash(uint64_t font, uint16_t id) {
    return KeyIndex::hashOf(font * 65537 + id);
}

PrTextBuffer& output(SvgWriter& s) {
    return *s.outputs.last();
}

// Appends `text` escaped for XML's character data and attribute values.
void escaped(PrTextBuffer& out, PrStringView text) {
    for (size_t i = 0; i < text.size; ++i) {
        char c = text.data[i];
        switch (c) {
            case '&': prTextBufferAppend(&out, "&amp;"); break;
            case '<': prTextBufferAppend(&out, "&lt;"); break;
            case '>': prTextBufferAppend(&out, "&gt;"); break;
            case '"': prTextBufferAppend(&out, "&quot;"); break;
            default: prTextBufferAppendChar(&out, c); break;
        }
    }
}

uint32_t nextId(SvgWriter& s) {
    return ++s.nextId;
}

// Appends ` name="prefix<id>"`.
void idAttribute(PrTextBuffer& out, PrStringView name, char prefix, uint32_t id) {
    prTextBufferAppendChar(&out, ' ');
    prTextBufferAppend(&out, name);
    prTextBufferAppend(&out, "=\"");
    prTextBufferAppendChar(&out, prefix);
    prTextBufferAppendU64(&out, id, 10);
    prTextBufferAppendChar(&out, '"');
}

// Appends ` name="url(#<prefix><id>)"`.
void urlAttribute(PrTextBuffer& out, PrStringView name, char prefix, uint32_t id) {
    prTextBufferAppendChar(&out, ' ');
    prTextBufferAppend(&out, name);
    prTextBufferAppend(&out, "=\"url(#");
    prTextBufferAppendChar(&out, prefix);
    prTextBufferAppendU64(&out, id, 10);
    prTextBufferAppend(&out, ")\"");
}

void numberAttribute(PrTextBuffer& out, PrStringView name, double value, uint32_t decimals = 4) {
    prTextBufferAppendChar(&out, ' ');
    prTextBufferAppend(&out, name);
    prTextBufferAppend(&out, "=\"");
    drawWriterAppendNumber(out, value, decimals);
    prTextBufferAppendChar(&out, '"');
}

// Appends numbers separated by spaces.
void numbers(PrTextBuffer& out, const float* values, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        if (i != 0)
            prTextBufferAppendChar(&out, ' ');
        drawWriterAppendNumber(out, double(values[i]));
    }
}

// Appends ` name="x y"`.
void pairAttribute(PrTextBuffer& out, PrStringView name, float x, float y) {
    prTextBufferAppendChar(&out, ' ');
    prTextBufferAppend(&out, name);
    prTextBufferAppend(&out, "=\"");
    const float values[2] = {x, y};
    numbers(out, values, 2);
    prTextBufferAppendChar(&out, '"');
}

// Appends ` x=".." y=".." width=".." height=".."` of a rect.
void rectAttributes(PrTextBuffer& out, PrRect r) {
    numberAttribute(out, "x", double(r.left));
    numberAttribute(out, "y", double(r.top));
    numberAttribute(out, "width", double(r.right - r.left));
    numberAttribute(out, "height", double(r.bottom - r.top));
}

// Appends a transform attribute, unless the transform is the identity: a translation as such, and any other as a
// matrix.
void transformAttribute(PrTextBuffer& out, PrAffine2 t, PrStringView name = "transform") {
    if (prAffine2IsIdentity(t))
        return;
    prTextBufferAppendChar(&out, ' ');
    prTextBufferAppend(&out, name);
    const float values[6] = {t.a, t.b, t.c, t.d, t.e, t.f};
    if (t.a == 1 && t.b == 0 && t.c == 0 && t.d == 1) {
        prTextBufferAppend(&out, "=\"translate(");
        numbers(out, values + 4, 2);
    } else if (t.b == 0 && t.c == 0 && t.e == 0 && t.f == 0) {
        prTextBufferAppend(&out, "=\"scale(");
        const float scale[2] = {t.a, t.d};
        numbers(out, scale, t.a == t.d ? 1 : 2);
    } else {
        prTextBufferAppend(&out, "=\"matrix(");
        numbers(out, values, 6);
    }
    prTextBufferAppend(&out, ")\"");
}

// Appends a path's data, its coordinates rounded to `decimals` places.
void pathData(PrTextBuffer& out, const PrPath* path, uint32_t decimals = 4) {
    const PrPathVerb* verbs = prPathVerbs(path);
    const PrVec2* points = prPathPoints(path);
    uint32_t p = 0;
    auto point = [&]() {
        drawWriterAppendNumber(out, double(points[p].x), decimals);
        prTextBufferAppendChar(&out, ' ');
        drawWriterAppendNumber(out, double(points[p].y), decimals);
        ++p;
    };
    for (uint32_t i = 0; i < prPathVerbCount(path); ++i) {
        switch (verbs[i]) {
            case PrPathVerb_Move:
                prTextBufferAppendChar(&out, 'M');
                point();
                break;
            case PrPathVerb_Line:
                prTextBufferAppendChar(&out, 'L');
                point();
                break;
            case PrPathVerb_Quad:
                prTextBufferAppendChar(&out, 'Q');
                point();
                prTextBufferAppendChar(&out, ' ');
                point();
                break;
            case PrPathVerb_Cubic:
                prTextBufferAppendChar(&out, 'C');
                point();
                prTextBufferAppendChar(&out, ' ');
                point();
                prTextBufferAppendChar(&out, ' ');
                point();
                break;
            default:
                prTextBufferAppendChar(&out, 'Z');
                break;
        }
    }
}

// Appends a color as #rrggbb.
void color(PrTextBuffer& out, PrColor c) {
    PrColor clamped = drawWriterClamp(c);
    uint32_t r = uint32_t(clamped.r * 255 + 0.5f);
    uint32_t g = uint32_t(clamped.g * 255 + 0.5f);
    uint32_t b = uint32_t(clamped.b * 255 + 0.5f);
    prTextBufferAppendChar(&out, '#');
    drawWriterAppendHex(out, (r << 16) | (g << 8) | b, 3);
}

// Appends ` name="#rrggbb"`, and ` opacityName="a"` if the color is not opaque.
void colorAttributes(PrTextBuffer& out, PrStringView name, PrStringView opacityName, PrColor c) {
    prTextBufferAppendChar(&out, ' ');
    prTextBufferAppend(&out, name);
    prTextBufferAppend(&out, "=\"");
    color(out, c);
    prTextBufferAppendChar(&out, '"');
    float alpha = prF32Clamp(c.a, 0, 1);
    if (alpha < 1)
        numberAttribute(out, opacityName, double(alpha));
}

constexpr PrStringView kBlendModes[PrDrawBlendMode_Count] = {
    "normal", "multiply", "screen", "overlay", "darken", "lighten", "color-dodge", "color-burn", "hard-light",
    "soft-light", "difference", "exclusion", "", "hue", "saturation", "color", "luminosity",
};

void blendStyle(PrTextBuffer& out, PrDrawBlendMode mode) {
    if (mode == PrDrawBlendMode_Normal)
        return;
    prTextBufferAppend(&out, " style=\"mix-blend-mode:");
    prTextBufferAppend(&out, kBlendModes[mode]);
    prTextBufferAppendChar(&out, '"');
}

// ---------------------------------------------------------------------------------------------------------------------
// Groups

// Closes the group of the leaves' shared transform, if one is open.
void endGroup(SvgWriter& s) {
    if (!s.grouped)
        return;
    prTextBufferAppend(&output(s), "</g>\n");
    s.grouped = false;
}

// Places what is written next in the space that `transform` maps to the root's: in the group of the leaves before it if
// they share the transform, or in a group of its own.
void place(SvgWriter& s, PrAffine2 transform) {
    if (s.grouped && prMemEquals(&s.groupTransform, &transform, sizeof(transform)))
        return;
    endGroup(s);
    if (prAffine2IsIdentity(transform))
        return;
    PrTextBuffer& out = output(s);
    prTextBufferAppend(&out, "<g");
    transformAttribute(out, transform);
    prTextBufferAppend(&out, ">\n");
    s.grouped = true;
    s.groupTransform = transform;
}

// ---------------------------------------------------------------------------------------------------------------------
// Paint

// Defines the gradient of `paint` and returns its id.
uint32_t defineGradient(SvgWriter& s, const PrDrawTranslatePaint& paint) {
    const PrDrawBrush* brush = paint.brush;
    uint32_t id = nextId(s);
    PrTextBuffer& out = s.defs;
    if (brush->kind == PrDrawBrushKind_Linear) {
        prTextBufferAppend(&out, "<linearGradient");
        idAttribute(out, "id", 'g', id);
        numberAttribute(out, "x1", double(brush->linear.start.x));
        numberAttribute(out, "y1", double(brush->linear.start.y));
        numberAttribute(out, "x2", double(brush->linear.end.x));
        numberAttribute(out, "y2", double(brush->linear.end.y));
    } else {
        prTextBufferAppend(&out, "<radialGradient");
        idAttribute(out, "id", 'g', id);
        numberAttribute(out, "cx", double(brush->radial.end.x));
        numberAttribute(out, "cy", double(brush->radial.end.y));
        numberAttribute(out, "r", double(brush->radial.endRadius));
        numberAttribute(out, "fx", double(brush->radial.start.x));
        numberAttribute(out, "fy", double(brush->radial.start.y));
        numberAttribute(out, "fr", double(brush->radial.startRadius));
    }
    prTextBufferAppend(&out, " gradientUnits=\"userSpaceOnUse\"");
    transformAttribute(out, paint.brushToUser, "gradientTransform");
    if (brush->extend == PrDrawExtend_Repeat)
        prTextBufferAppend(&out, " spreadMethod=\"repeat\"");
    else if (brush->extend == PrDrawExtend_Reflect)
        prTextBufferAppend(&out, " spreadMethod=\"reflect\"");
    prTextBufferAppend(&out, ">");
    s.stops.resize(prDrawGradientStopsMax(brush->stopCount, kDrawWriterRampResolution));
    s.stops.count =
        prDrawGradientStops(brush, paint.color, PrDrawAlpha_Straight, kDrawWriterRampResolution, s.stops.data);
    for (const PrDrawGradientStop& stop : s.stops) {
        prTextBufferAppend(&out, "<stop");
        numberAttribute(out, "offset", double(stop.offset));
        colorAttributes(out, "stop-color", "stop-opacity", stop.color);
        prTextBufferAppend(&out, "/>");
    }
    prTextBufferAppend(&out, brush->kind == PrDrawBrushKind_Linear ? "</linearGradient>\n" : "</radialGradient>\n");
    return id;
}

// Appends the attributes that paint `paint` as `property`, fill or stroke.
void paintAttributes(SvgWriter& s, PrTextBuffer& out, PrStringView property, const PrDrawTranslatePaint& paint) {
    if (paint.brush != nullptr) {
        urlAttribute(out, property, 'g', defineGradient(s, paint));
    } else {
        prTextBufferClear(&s.scratch);
        prTextBufferAppend(&s.scratch, property);
        prTextBufferAppend(&s.scratch, "-opacity");
        colorAttributes(out, property, prTextBufferView(&s.scratch), paint.color);
    }
    blendStyle(out, paint.blendMode);
}

void strokeAttributes(PrTextBuffer& out, const PrDrawStroke* stroke, float scale = 1) {
    const PrPathStroke& shape = stroke->shape;
    numberAttribute(out, "stroke-width", double(shape.width * scale));
    if (shape.join == PrPathJoin_Round)
        prTextBufferAppend(&out, " stroke-linejoin=\"round\"");
    else if (shape.join == PrPathJoin_Bevel)
        prTextBufferAppend(&out, " stroke-linejoin=\"bevel\"");
    if (shape.join == PrPathJoin_Miter && shape.miterLimit != 4)
        numberAttribute(out, "stroke-miterlimit", double(prF32Max(shape.miterLimit, 1)));
    if (shape.startCap == PrPathCap_Round)
        prTextBufferAppend(&out, " stroke-linecap=\"round\"");
    else if (shape.startCap == PrPathCap_Square)
        prTextBufferAppend(&out, " stroke-linecap=\"square\"");
    if (shape.dashes != nullptr && shape.dashCount != 0) {
        prTextBufferAppend(&out, " stroke-dasharray=\"");
        for (uint32_t i = 0; i < shape.dashCount; ++i) {
            if (i != 0)
                prTextBufferAppendChar(&out, ' ');
            drawWriterAppendNumber(out, double(prF32Max(shape.dashes[i], 0) * scale));
        }
        prTextBufferAppendChar(&out, '"');
        if (shape.dashOffset != 0)
            numberAttribute(out, "stroke-dashoffset", double(shape.dashOffset * scale));
    }
}

// Returns true if a gradient of SVG draws the brush: a linear gradient, or a radial one whose start circle lies within
// its end circle, that extends past its ends.
bool svgBrush(const PrDrawBrush* brush) {
    if (brush->extend == PrDrawExtend_None)
        return false;
    if (brush->kind == PrDrawBrushKind_Linear)
        return true;
    if (brush->kind != PrDrawBrushKind_Radial)
        return false;
    // SVG's radial gradient draws a cone between two circles only where the start circle lies within the end circle.
    const PrDrawRadialGradient& r = brush->radial;
    float distance =
        prF32Sqrt((r.end.x - r.start.x) * (r.end.x - r.start.x) + (r.end.y - r.start.y) * (r.end.y - r.start.y));
    return r.startRadius >= 0 && distance + r.startRadius <= r.endRadius;
}

// Returns the geometry as a path, in the writer's scratch.
const PrPath* pathOf(SvgWriter& s, const PrDrawGeometry* geometry) {
    prPathClear(s.path);
    prDrawGeometryToPath(geometry, s.path);
    return s.path;
}

// ---------------------------------------------------------------------------------------------------------------------
// Leaves

void svgFill(void* PR_NULLABLE context, const PrDrawGeometry* geometry, PrAffine2 transform, const PrDrawTranslatePaint* paint) {
    SvgWriter& s = *static_cast<SvgWriter*>(context);
    place(s, transform);
    PrTextBuffer& out = output(s);
    prTextBufferAppend(&out, "<path d=\"");
    pathData(out, pathOf(s, geometry));
    prTextBufferAppendChar(&out, '"');
    paintAttributes(s, out, "fill", *paint);
    if (geometry->rule == PrPathFillRule_EvenOdd)
        prTextBufferAppend(&out, " fill-rule=\"evenodd\"");
    prTextBufferAppend(&out, "/>\n");
}

void svgStroke(void* PR_NULLABLE context, const PrDrawGeometry* geometry, const PrDrawStroke* stroke,
        PrAffine2 transform, const PrDrawTranslatePaint* paint) {
    SvgWriter& s = *static_cast<SvgWriter*>(context);
    place(s, transform);
    PrTextBuffer& out = output(s);
    prTextBufferAppend(&out, "<path d=\"");
    pathData(out, pathOf(s, geometry));
    prTextBufferAppend(&out, "\" fill=\"none\"");
    paintAttributes(s, out, "stroke", *paint);
    strokeAttributes(out, stroke);
    prTextBufferAppend(&out, "/>\n");
}

// Encodes the image's texels as a PNG in data URL form, into s.encoded. Returns false if it cannot.
bool encodeImage(SvgWriter& s, const PrDrawTranslateImage& image) {
    PrUVec2 extent = image.pixels.extent;
    drawWriterImageRgba8(image, s.rgba);
    PrPixelView pixels{s.rgba.data, size_t(extent.x) * 4, extent};
    size_t size = 0;
    if (prImageCodecSetEncode(s.options.images, "image/png", pixels, nullptr, 0, &size) != PrStatus_Ok || size == 0)
        return false;
    s.png.resize(uint32_t(size));
    if (prImageCodecSetEncode(s.options.images, "image/png", pixels, s.png.data, size, &size) != PrStatus_Ok)
        return false;
    prTextBufferClear(&s.encoded);
    prTextBufferAppend(&s.encoded, "data:image/png;base64,");
    uint32_t start = s.encoded.size;
    prTextBufferResize(&s.encoded, start + uint32_t(prBase64EncodedSize(size)));
    size_t written = prBase64Encode(PrStringView{reinterpret_cast<const char*>(s.png.data), size},
        s.encoded.data + start, s.encoded.size - start);
    prTextBufferResize(&s.encoded, start + uint32_t(written));
    return true;
}

// Appends an image element of the encoded texels in s.encoded, of `extent`, with the remaining attributes `attributes`.
void imageElement(SvgWriter& s, PrTextBuffer& out, PrUVec2 extent, PrStringView attributes) {
    prTextBufferAppend(&out, "<image");
    prTextBufferAppend(&out, attributes);
    prTextBufferAppend(&out, " width=\"");
    prTextBufferAppendU64(&out, extent.x, 10);
    prTextBufferAppend(&out, "\" height=\"");
    prTextBufferAppendU64(&out, extent.y, 10);
    prTextBufferAppend(&out, "\" preserveAspectRatio=\"none\" href=\"");
    prTextBufferAppend(&out, prTextBufferView(&s.encoded));
    prTextBufferAppend(&out, "\"/>");
}

void svgImage(void* PR_NULLABLE context, const PrDrawTranslateImage* image, PrRect source, PrRect destination,
        PrAffine2 transform, PrDrawSampling sampling, const PrDrawTranslatePaint* paint) {
    SvgWriter& s = *static_cast<SvgWriter*>(context);
    if (s.options.images == nullptr)
        return;
    // A texture's texels are defined once, and each draw uses them. What the walk rendered is drawn once.
    uint32_t defined = kHashMissing;
    const PrDrawTranslateImageKey& key = image->key;
    uint32_t hash = drawWriterImageKeyHash(key);
    if (key.texture.id != 0) {
        uint32_t found = s.imageIndex.find(hash, [&](uint32_t at) {
            return drawWriterImageKeyEquals(s.images.data[at].key, key);
        });
        if (found == kHashMissing) {
            if (!encodeImage(s, *image))
                return;
            found = s.images.count;
            s.images.push(SvgImage{key, nextId(s)});
            s.imageIndex.insert(hash, found);
            prTextBufferClear(&s.scratch);
            idAttribute(s.scratch, "id", 'i', s.images.last().id);
            imageElement(s, s.defs, image->pixels.extent, prTextBufferView(&s.scratch));
            prTextBufferAppendChar(&s.defs, '\n');
        }
        defined = s.images.data[found].id;
    } else if (!encodeImage(s, *image)) {
        return;
    }
    place(s, transform);
    PrTextBuffer& out = output(s);
    // The source's texels map onto the destination through a nested viewport, which cuts them to the source.
    prTextBufferAppend(&out, "<svg");
    rectAttributes(out, destination);
    prTextBufferAppend(&out, " viewBox=\"");
    const float box[4] = {source.left, source.top, source.right - source.left, source.bottom - source.top};
    numbers(out, box, 4);
    prTextBufferAppend(&out, "\" preserveAspectRatio=\"none\" overflow=\"hidden\"");
    float opacity = prF32Clamp(paint->color.a, 0, 1);
    if (opacity < 1)
        numberAttribute(out, "opacity", double(opacity));
    blendStyle(out, paint->blendMode);
    if ((sampling & PrDrawSamplingFlag_Kind) == PrDrawSampling_Nearest)
        prTextBufferAppend(&out, " image-rendering=\"pixelated\"");
    // What was text reads as its text.
    if (image->text.size != 0) {
        prTextBufferAppend(&out, " role=\"img\" aria-label=\"");
        escaped(out, image->text);
        prTextBufferAppendChar(&out, '"');
    }
    prTextBufferAppendChar(&out, '>');
    if (defined != kHashMissing) {
        prTextBufferAppend(&out, "<use href=\"#i");
        prTextBufferAppendU64(&out, defined, 10);
        prTextBufferAppend(&out, "\"/>");
    } else {
        imageElement(s, out, image->pixels.extent, "");
    }
    prTextBufferAppend(&out, "</svg>\n");
}

// Returns the index of the glyph's definition, defining its outline the first time that the page uses it.
uint32_t glyphOf(SvgWriter& s, const PrFont* font, uint16_t glyph) {
    uint64_t id = prFontId(font);
    uint32_t hash = glyphHash(id, glyph);
    uint32_t found = s.glyphIndex.find(hash, [&](uint32_t at) {
        return s.glyphs.data[at].font == id && s.glyphs.data[at].id == glyph;
    });
    if (found != kHashMissing)
        return found;
    found = s.glyphs.count;
    prPathClear(s.path);
    PrAffine2 units{kGlyphUnits, 0, 0, kGlyphUnits, 0, 0};
    bool outlined = prFontGlyphOutline(font, glyph, 0, units, s.path) && prPathVerbCount(s.path) != 0;
    s.glyphs.push(SvgGlyph{id, glyph, outlined});
    s.glyphIndex.insert(hash, found);
    if (outlined) {
        prTextBufferAppend(&s.glyphDefs, "<path");
        idAttribute(s.glyphDefs, "id", 'f', found);
        prTextBufferAppend(&s.glyphDefs, " d=\"");
        pathData(s.glyphDefs, s.path, kGlyphDecimals);
        prTextBufferAppend(&s.glyphDefs, "\"/>\n");
    }
    return found;
}

// The space of a run's em, in which its glyphs are placed: the run's space scaled and sheared by the em, from the first
// glyph's origin, so that a glyph that only moves is placed by its position alone. Glyph outlines are in its units.
struct RunEm {
    PrAffine2 toRun;
    PrAffine2 fromRun;
    double oblique;
    double scale;               // units of the em's space per unit of the run's space
    PrVec2 origin;
};

// Returns false if the run's em has no size.
bool runEm(const PrFontGlyphRun* run, RunEm* out) {
    float oblique = prFontOblique(run->font);
    float size = run->size / kGlyphUnits;
    PrVec2 origin = run->glyphCount != 0 ? run->glyphs[0].position : PrVec2{0, 0};
    out->toRun = PrAffine2{size, 0, -oblique * size, size, origin.x, origin.y};
    out->oblique = double(oblique);
    out->scale = double(kGlyphUnits) / double(run->size);
    out->origin = origin;
    return prF32IsFinite(size) && size > 0 && prAffine2Invert(out->toRun, &out->fromRun);
}

// Appends the uses of the run's glyphs, in the space of the run's em.
void glyphUses(SvgWriter& s, PrTextBuffer& out, const PrFontGlyphRun* run, const RunEm& em) {
    const PrAffine2 fromUnits{1 / kGlyphUnits, 0, 0, 1 / kGlyphUnits, 0, 0};
    for (uint32_t i = 0; i < run->glyphCount; ++i) {
        uint32_t found = glyphOf(s, run->font, run->glyphs[i].id);
        if (!s.glyphs.data[found].outlined)
            continue;
        prTextBufferAppend(&out, "<use href=\"#f");
        prTextBufferAppendU64(&out, found, 10);
        prTextBufferAppendChar(&out, '"');
        if (run->transforms != nullptr) {
            PrAffine2 glyph = prAffine2Concat(prAffine2Concat(fromUnits, prDrawGlyphTransform(run, i)), em.fromRun);
            transformAttribute(out, glyph);
        } else {
            // The em's inverse, in doubles, so that a position a whole number of units away stays whole.
            double dx = double(run->glyphs[i].position.x) - double(em.origin.x);
            double dy = double(run->glyphs[i].position.y) - double(em.origin.y);
            double x = (dx + em.oblique * dy) * em.scale;
            double y = dy * em.scale;
            if (drawWriterRound(x, kGlyphDecimals) != 0)
                numberAttribute(out, "x", x, kGlyphDecimals);
            if (drawWriterRound(y, kGlyphDecimals) != 0)
                numberAttribute(out, "y", y, kGlyphDecimals);
        }
        prTextBufferAppend(&out, "/>");
    }
}

// Appends the run's label, its text, if it has one.
void labelAttribute(PrTextBuffer& out, const PrFontGlyphRun* run) {
    if (run->text.size == 0)
        return;
    prTextBufferAppend(&out, " aria-label=\"");
    escaped(out, run->text);
    prTextBufferAppendChar(&out, '"');
}

// Returns the bounds of the run's outlines in the run's space.
PrRect runBounds(const PrFontGlyphRun* run) {
    PrRect bounds{};
    for (uint32_t i = 0; i < run->glyphCount; ++i) {
        PrRect glyph = prAffine2MapRect(prDrawGlyphTransform(run, i), prFontGlyphBounds(run->font, run->glyphs[i].id));
        bounds = prRectIsEmpty(bounds) ? glyph : prRectUnion(bounds, glyph);
    }
    return bounds;
}

void svgGlyphs(void* PR_NULLABLE context, const PrFontGlyphRun* run, PrAffine2 transform,
        const PrDrawStroke* PR_NULLABLE stroke, const PrDrawTranslatePaint* paint) {
    SvgWriter& s = *static_cast<SvgWriter*>(context);
    PrTextBuffer& out = output(s);
    RunEm em{};
    bool scaled = runEm(run, &em);
    // A stroke is measured in the run's space, as a brush paints there. Under an em that only scales, a stroke in a
    // color is scaled with the outlines; any other is of each outline placed in the run's space.
    if (stroke != nullptr && (em.oblique != 0 || run->transforms != nullptr || !scaled || paint->brush != nullptr)) {
        place(s, transform);
        prTextBufferAppend(&out, "<g fill=\"none\"");
        paintAttributes(s, out, "stroke", *paint);
        strokeAttributes(out, stroke);
        labelAttribute(out, run);
        prTextBufferAppend(&out, ">");
        for (uint32_t i = 0; i < run->glyphCount; ++i) {
            prPathClear(s.path);
            if (!prDrawGlyphPath(run, i, nullptr, s.path))
                continue;
            prTextBufferAppend(&out, "<path d=\"");
            pathData(out, s.path);
            prTextBufferAppend(&out, "\"/>");
        }
        prTextBufferAppend(&out, "</g>\n");
        return;
    }
    if (!scaled)
        return;
    if (paint->brush != nullptr) {
        place(s, transform);
        // A brush paints in the run's space: the glyphs cut a rect of the run's bounds that the brush paints.
        uint32_t clip = nextId(s);
        PrTextBuffer& defs = s.defs;
        prTextBufferAppend(&defs, "<clipPath");
        idAttribute(defs, "id", 'c', clip);
        transformAttribute(defs, em.toRun);
        prTextBufferAppendChar(&defs, '>');
        glyphUses(s, defs, run, em);
        prTextBufferAppend(&defs, "</clipPath>\n");
        // The rect reaches past the outlines, so that its edges never cut an outline's antialiased edge.
        prTextBufferAppend(&out, "<rect");
        rectAttributes(out, prRectOutset(runBounds(run), 1));
        paintAttributes(s, out, "fill", *paint);
        urlAttribute(out, "clip-path", 'c', clip);
        labelAttribute(out, run);
        prTextBufferAppend(&out, "/>\n");
        return;
    }
    // The em's group carries the run's transform too, unless the leaves around the run share a group of it.
    PrAffine2 toGroup = em.toRun;
    if (!s.grouped || !prMemEquals(&s.groupTransform, &transform, sizeof(transform))) {
        endGroup(s);
        toGroup = prAffine2Concat(em.toRun, transform);
    }
    prTextBufferAppend(&out, "<g");
    transformAttribute(out, toGroup);
    if (stroke == nullptr) {
        paintAttributes(s, out, "fill", *paint);
    } else {
        prTextBufferAppend(&out, " fill=\"none\"");
        paintAttributes(s, out, "stroke", *paint);
        strokeAttributes(out, stroke, float(em.scale));
    }
    labelAttribute(out, run);
    prTextBufferAppendChar(&out, '>');
    glyphUses(s, out, run, em);
    prTextBufferAppend(&out, "</g>\n");
}

// Draws a box's shadow: its shape blurred, cut to outside or inside its caster.
void svgShadow(void* PR_NULLABLE context, PrDrawShadowKind kind, PrCornerRect shape, PrCornerRect caster, float sigma,
        PrAffine2 transform, const PrDrawTranslatePaint* paint) {
    SvgWriter& s = *static_cast<SvgWriter*>(context);
    float reach = 3 * sigma;
    // The area that the shadow may cover, around the shape and the caster.
    PrRect area = prRectOutset(prRectUnion(shape.rect, caster.rect), reach + 1);
    PrTextBuffer& defs = s.defs;
    // A drop shadow is cut to outside its caster, and an inner shadow to inside it.
    uint32_t clip = nextId(s);
    prTextBufferAppend(&defs, "<clipPath");
    idAttribute(defs, "id", 'c', clip);
    prTextBufferAppend(&defs, "><path d=\"");
    prPathClear(s.path);
    if (kind == PrDrawShadowKind_Drop)
        prPathAddRect(s.path, area);
    prPathAddCornerRect(s.path, caster);
    pathData(defs, s.path);
    prTextBufferAppend(&defs, kind == PrDrawShadowKind_Drop ? "\" clip-rule=\"evenodd\"/></clipPath>\n" : "\"/></clipPath>\n");
    uint32_t blur = 0;
    if (sigma > 0) {
        blur = nextId(s);
        prTextBufferAppend(&defs, "<filter");
        idAttribute(defs, "id", 'x', blur);
        prTextBufferAppend(&defs, " filterUnits=\"userSpaceOnUse\"");
        rectAttributes(defs, area);
        prTextBufferAppend(&defs, "><feGaussianBlur");
        numberAttribute(defs, "stdDeviation", double(sigma));
        prTextBufferAppend(&defs, "/></filter>\n");
    }
    place(s, transform);
    PrTextBuffer& out = output(s);
    prTextBufferAppend(&out, "<g");
    urlAttribute(out, "clip-path", 'c', clip);
    blendStyle(out, paint->blendMode);
    prTextBufferAppend(&out, "><path d=\"");
    // An inner shadow is the shadow of what lies outside its shape.
    prPathClear(s.path);
    if (kind == PrDrawShadowKind_Inner)
        prPathAddRect(s.path, area);
    prPathAddCornerRect(s.path, shape);
    pathData(out, s.path);
    prTextBufferAppendChar(&out, '"');
    if (kind == PrDrawShadowKind_Inner)
        prTextBufferAppend(&out, " fill-rule=\"evenodd\"");
    colorAttributes(out, "fill", "fill-opacity", paint->color);
    if (blur != 0)
        urlAttribute(out, "filter", 'x', blur);
    prTextBufferAppend(&out, "/></g>\n");
}

// ---------------------------------------------------------------------------------------------------------------------
// Filters

// Returns the composite operator of feComposite that composites as `composite`, with its inputs swapped if `swapped`,
// or empty if there is none.
PrStringView compositeOperator(PrDrawComposite composite, bool* swapped) {
    *swapped = false;
    switch (composite) {
        case PrDrawComposite_SourceOver: return "over";
        case PrDrawComposite_SourceIn: return "in";
        case PrDrawComposite_SourceOut: return "out";
        case PrDrawComposite_SourceAtop: return "atop";
        case PrDrawComposite_Xor: return "xor";
        case PrDrawComposite_PlusLighter: return "lighter";
        case PrDrawComposite_DestinationOver: *swapped = true; return "over";
        case PrDrawComposite_DestinationIn: *swapped = true; return "in";
        case PrDrawComposite_DestinationOut: *swapped = true; return "out";
        case PrDrawComposite_DestinationAtop: *swapped = true; return "atop";
        default: return {};
    }
}

// Returns the edge mode of a primitive that reads past its input, or empty for one that SVG lacks.
PrStringView edgeMode(PrImageEdgeMode edge) {
    switch (edge) {
        case PrImageEdgeMode_None: return "none";
        case PrImageEdgeMode_Duplicate: return "duplicate";
        case PrImageEdgeMode_Wrap: return "wrap";
        default: return {};
    }
}

// Returns true if a filter primitive of SVG applies the node.
bool nodeMaps(const PrDrawFilterNode& n) {
    for (PrDrawFilterInput input : n.inputs) {
        if (input == PrDrawFilterInput_Backdrop)
            return false;
    }
    bool swapped = false;
    switch (n.kind) {
        case PrDrawFilterKind_Offset:
        case PrDrawFilterKind_Flood:
        case PrDrawFilterKind_ColorMatrix:
        case PrDrawFilterKind_ComponentTransfer:
        case PrDrawFilterKind_Arithmetic:
        case PrDrawFilterKind_Morphology:
        case PrDrawFilterKind_Turbulence:
        case PrDrawFilterKind_Tile:
        case PrDrawFilterKind_Shadow:
        case PrDrawFilterKind_DisplacementMap:
        case PrDrawFilterKind_Lighting:
            return true;
        case PrDrawFilterKind_Merge:
            for (uint32_t i = 0; i < n.merge.inputCount; ++i) {
                if (n.merge.inputs[i] == PrDrawFilterInput_Backdrop)
                    return false;
            }
            return true;
        case PrDrawFilterKind_Composite:
            return compositeOperator(n.composite, &swapped).size != 0;
        case PrDrawFilterKind_Blend:
            return n.blend != PrDrawBlendMode_HardMix;
        case PrDrawFilterKind_Blur:
            return edgeMode(n.blur.edge).size != 0;
        case PrDrawFilterKind_Convolution:
            return edgeMode(n.convolution.edge).size != 0;
        default:
            return false;
    }
}

// Returns true if SVG's filter primitives apply the filter: every node maps to primitives, none reads a backdrop, which
// SVG has no input for.
bool svgFilter(const PrDrawFilter* filter, bool backdrop) {
    if (backdrop)
        return false;
    const PrDrawFilterNode* nodes = prDrawFilterNodes(filter);
    uint32_t count = prDrawFilterNodeCount(filter);
    for (uint32_t i = 0; i < count; ++i) {
        if (!nodeMaps(nodes[i]))
            return false;
    }
    return true;
}

// Appends ` name="<input>"` for a node's input.
void inputAttribute(PrTextBuffer& out, PrStringView name, PrDrawFilterInput input) {
    prTextBufferAppendChar(&out, ' ');
    prTextBufferAppend(&out, name);
    prTextBufferAppend(&out, "=\"");
    if (input == PrDrawFilterInput_Source) {
        prTextBufferAppend(&out, "SourceGraphic");
    } else if (input == PrDrawFilterInput_SourceAlpha) {
        prTextBufferAppend(&out, "SourceAlpha");
    } else {
        prTextBufferAppendChar(&out, 'n');
        prTextBufferAppendU64(&out, uint32_t(input), 10);
    }
    prTextBufferAppendChar(&out, '"');
}

// Appends the attributes that every primitive of a node has: its space, its region and its result, with `suffix` after
// the result's name for a primitive that is not the node's last.
void primitiveAttributes(PrTextBuffer& out, const PrDrawFilterNode& n, uint32_t index, PrStringView suffix = {}) {
    prTextBufferAppend(&out, n.space == PrColorSpace_Srgb ? " color-interpolation-filters=\"sRGB\"" :
        " color-interpolation-filters=\"linearRGB\"");
    if (!prRectIsEmpty(n.region))
        rectAttributes(out, n.region);
    prTextBufferAppend(&out, " result=\"n");
    prTextBufferAppendU64(&out, index, 10);
    prTextBufferAppend(&out, suffix);
    prTextBufferAppendChar(&out, '"');
}

void transferFunction(PrTextBuffer& out, char channel, const PrDrawTransfer& t) {
    prTextBufferAppend(&out, "<feFunc");
    prTextBufferAppendChar(&out, channel);
    switch (t.kind) {
        case PrDrawTransferKind_Table:
        case PrDrawTransferKind_Discrete:
            prTextBufferAppend(&out, t.kind == PrDrawTransferKind_Table ? " type=\"table\" tableValues=\"" :
                " type=\"discrete\" tableValues=\"");
            if (t.values != nullptr)
                numbers(out, t.values, t.valueCount);
            prTextBufferAppendChar(&out, '"');
            break;
        case PrDrawTransferKind_Linear:
            prTextBufferAppend(&out, " type=\"linear\"");
            numberAttribute(out, "slope", double(t.slope));
            numberAttribute(out, "intercept", double(t.intercept));
            break;
        case PrDrawTransferKind_Gamma:
            prTextBufferAppend(&out, " type=\"gamma\"");
            numberAttribute(out, "amplitude", double(t.amplitude));
            numberAttribute(out, "exponent", double(t.exponent));
            numberAttribute(out, "offset", double(t.offset));
            break;
        default:
            prTextBufferAppend(&out, " type=\"identity\"");
            break;
    }
    prTextBufferAppend(&out, "/>");
}

// Appends the primitives of a Shadow node: the input's alpha, or inside, the alpha that it leaves empty, grown by the
// spread, blurred, moved and tinted, then outside under the input, or inside within the input's alpha over it.
void shadowPrimitives(PrTextBuffer& out, const PrDrawFilterNode& n, uint32_t index) {
    const PrDrawFilterShadow& shadow = n.shadow;
    PrDrawFilterInput input = n.inputs[0];
    // The alpha, inverted inside.
    prTextBufferAppend(&out, "<feComponentTransfer");
    inputAttribute(out, "in", input);
    primitiveAttributes(out, n, index, "a");
    prTextBufferAppend(&out, "><feFuncR type=\"linear\" slope=\"0\"/><feFuncG type=\"linear\" slope=\"0\"/>"
        "<feFuncB type=\"linear\" slope=\"0\"/>");
    if (shadow.inside)
        prTextBufferAppend(&out, "<feFuncA type=\"table\" tableValues=\"1 0\"/>");
    prTextBufferAppend(&out, "</feComponentTransfer>");
    PrStringView last = "a";
    if (shadow.spread != 0) {
        prTextBufferAppend(&out, shadow.spread > 0 ? "<feMorphology operator=\"dilate\"" :
            "<feMorphology operator=\"erode\"");
        prTextBufferAppend(&out, " in=\"n");
        prTextBufferAppendU64(&out, index, 10);
        prTextBufferAppend(&out, "a\"");
        numberAttribute(out, "radius", double(prF32Abs(shadow.spread)));
        primitiveAttributes(out, n, index, "s");
        prTextBufferAppend(&out, "/>");
        last = "s";
    }
    prTextBufferAppend(&out, "<feGaussianBlur in=\"n");
    prTextBufferAppendU64(&out, index, 10);
    prTextBufferAppend(&out, last);
    prTextBufferAppendChar(&out, '"');
    pairAttribute(out, "stdDeviation", shadow.sigma.x, shadow.sigma.y);
    primitiveAttributes(out, n, index, "b");
    prTextBufferAppend(&out, "/><feOffset in=\"n");
    prTextBufferAppendU64(&out, index, 10);
    prTextBufferAppend(&out, "b\"");
    numberAttribute(out, "dx", double(shadow.offset.x));
    numberAttribute(out, "dy", double(shadow.offset.y));
    primitiveAttributes(out, n, index, "o");
    prTextBufferAppend(&out, "/><feFlood");
    colorAttributes(out, "flood-color", "flood-opacity", prColorFromColor16(shadow.color));
    primitiveAttributes(out, n, index, "c");
    prTextBufferAppend(&out, "/><feComposite in=\"n");
    prTextBufferAppendU64(&out, index, 10);
    prTextBufferAppend(&out, "c\" in2=\"n");
    prTextBufferAppendU64(&out, index, 10);
    prTextBufferAppend(&out, "o\" operator=\"in\"");
    primitiveAttributes(out, n, index, shadow.alone && !shadow.inside ? PrStringView{} : PrStringView{"t"});
    prTextBufferAppend(&out, "/>");
    if (shadow.alone && !shadow.inside)
        return;
    // Outside, the input over its shadow; inside, the shadow within the input's alpha, over it unless alone.
    prTextBufferAppend(&out, "<feComposite");
    if (shadow.inside) {
        prTextBufferAppend(&out, " in=\"n");
        prTextBufferAppendU64(&out, index, 10);
        prTextBufferAppendChar(&out, 't');
        prTextBufferAppendChar(&out, '"');
        inputAttribute(out, "in2", input);
        prTextBufferAppend(&out, shadow.alone ? " operator=\"in\"" : " operator=\"atop\"");
    } else {
        inputAttribute(out, "in", input);
        prTextBufferAppend(&out, " in2=\"n");
        prTextBufferAppendU64(&out, index, 10);
        prTextBufferAppend(&out, "t\" operator=\"over\"");
    }
    primitiveAttributes(out, n, index);
    prTextBufferAppend(&out, "/>");
}

constexpr char kChannels[PrDrawChannel_Count] = {'R', 'G', 'B', 'A'};

// Appends the primitives of a node, whose result is named for its index.
void nodePrimitives(PrTextBuffer& out, const PrDrawFilterNode& n, uint32_t index) {
    switch (n.kind) {
        case PrDrawFilterKind_Offset:
            prTextBufferAppend(&out, "<feOffset");
            inputAttribute(out, "in", n.inputs[0]);
            numberAttribute(out, "dx", double(n.offset.x));
            numberAttribute(out, "dy", double(n.offset.y));
            break;
        case PrDrawFilterKind_Flood:
            prTextBufferAppend(&out, "<feFlood");
            colorAttributes(out, "flood-color", "flood-opacity", prColorFromColor16(n.flood));
            break;
        case PrDrawFilterKind_ColorMatrix:
            prTextBufferAppend(&out, "<feColorMatrix");
            inputAttribute(out, "in", n.inputs[0]);
            prTextBufferAppend(&out, " type=\"matrix\" values=\"");
            numbers(out, &n.matrix.m[0][0], 20);
            prTextBufferAppendChar(&out, '"');
            break;
        case PrDrawFilterKind_ComponentTransfer:
            prTextBufferAppend(&out, "<feComponentTransfer");
            inputAttribute(out, "in", n.inputs[0]);
            primitiveAttributes(out, n, index);
            prTextBufferAppendChar(&out, '>');
            for (uint32_t c = 0; c < PrDrawChannel_Count; ++c)
                transferFunction(out, kChannels[c], n.transfer[c]);
            prTextBufferAppend(&out, "</feComponentTransfer>");
            return;
        case PrDrawFilterKind_Composite: {
            bool swapped = false;
            PrStringView op = compositeOperator(n.composite, &swapped);
            prTextBufferAppend(&out, "<feComposite");
            inputAttribute(out, "in", n.inputs[swapped ? 1 : 0]);
            inputAttribute(out, "in2", n.inputs[swapped ? 0 : 1]);
            prTextBufferAppend(&out, " operator=\"");
            prTextBufferAppend(&out, op);
            prTextBufferAppendChar(&out, '"');
            break;
        }
        case PrDrawFilterKind_Arithmetic:
            prTextBufferAppend(&out, "<feComposite");
            inputAttribute(out, "in", n.inputs[0]);
            inputAttribute(out, "in2", n.inputs[1]);
            prTextBufferAppend(&out, " operator=\"arithmetic\"");
            numberAttribute(out, "k1", double(n.k[0]));
            numberAttribute(out, "k2", double(n.k[1]));
            numberAttribute(out, "k3", double(n.k[2]));
            numberAttribute(out, "k4", double(n.k[3]));
            break;
        case PrDrawFilterKind_Blend:
            prTextBufferAppend(&out, "<feBlend");
            inputAttribute(out, "in", n.inputs[0]);
            inputAttribute(out, "in2", n.inputs[1]);
            prTextBufferAppend(&out, " mode=\"");
            prTextBufferAppend(&out, kBlendModes[n.blend]);
            prTextBufferAppendChar(&out, '"');
            break;
        case PrDrawFilterKind_Merge:
            prTextBufferAppend(&out, "<feMerge");
            primitiveAttributes(out, n, index);
            prTextBufferAppendChar(&out, '>');
            for (uint32_t i = 0; i < n.merge.inputCount; ++i) {
                prTextBufferAppend(&out, "<feMergeNode");
                inputAttribute(out, "in", n.merge.inputs[i]);
                prTextBufferAppend(&out, "/>");
            }
            prTextBufferAppend(&out, "</feMerge>");
            return;
        case PrDrawFilterKind_Blur:
            prTextBufferAppend(&out, "<feGaussianBlur");
            inputAttribute(out, "in", n.inputs[0]);
            pairAttribute(out, "stdDeviation", n.blur.sigma.x, n.blur.sigma.y);
            prTextBufferAppend(&out, " edgeMode=\"");
            prTextBufferAppend(&out, edgeMode(n.blur.edge));
            prTextBufferAppendChar(&out, '"');
            break;
        case PrDrawFilterKind_Morphology:
            prTextBufferAppend(&out, "<feMorphology operator=\"");
            prTextBufferAppend(&out, n.morphology.op == PrDrawMorphologyOp_Erode ? "erode\"" : "dilate\"");
            inputAttribute(out, "in", n.inputs[0]);
            pairAttribute(out, "radius", n.morphology.radius.x, n.morphology.radius.y);
            break;
        case PrDrawFilterKind_Convolution: {
            const PrDrawFilterConvolution& c = n.convolution;
            prTextBufferAppend(&out, "<feConvolveMatrix");
            inputAttribute(out, "in", n.inputs[0]);
            prTextBufferAppend(&out, " order=\"");
            prTextBufferAppendU64(&out, c.extent.x, 10);
            prTextBufferAppendChar(&out, ' ');
            prTextBufferAppendU64(&out, c.extent.y, 10);
            prTextBufferAppend(&out, "\" kernelMatrix=\"");
            numbers(out, c.kernel, c.extent.x * c.extent.y);
            prTextBufferAppendChar(&out, '"');
            if (c.divisor != 0)
                numberAttribute(out, "divisor", double(c.divisor));
            numberAttribute(out, "bias", double(c.bias));
            numberAttribute(out, "targetX", double(c.target.x));
            numberAttribute(out, "targetY", double(c.target.y));
            prTextBufferAppend(&out, " edgeMode=\"");
            prTextBufferAppend(&out, edgeMode(c.edge));
            prTextBufferAppend(&out, c.preserveAlpha ? "\" preserveAlpha=\"true\"" : "\"");
            break;
        }
        case PrDrawFilterKind_Turbulence: {
            const PrDrawFilterTurbulence& t = n.turbulence;
            prTextBufferAppend(&out, t.kind == PrDrawTurbulenceKind_FractalNoise ? "<feTurbulence type=\"fractalNoise\"" :
                "<feTurbulence type=\"turbulence\"");
            pairAttribute(out, "baseFrequency", t.baseFrequency.x, t.baseFrequency.y);
            numberAttribute(out, "numOctaves", double(t.octaves));
            numberAttribute(out, "seed", double(t.seed));
            if (t.stitch)
                prTextBufferAppend(&out, " stitchTiles=\"stitch\"");
            break;
        }
        case PrDrawFilterKind_Tile:
            // feTile repeats its input's region, so the tile is first cut to a region of its own.
            prTextBufferAppend(&out, "<feOffset");
            inputAttribute(out, "in", n.inputs[0]);
            prTextBufferAppend(&out, n.space == PrColorSpace_Srgb ? " color-interpolation-filters=\"sRGB\"" :
                " color-interpolation-filters=\"linearRGB\"");
            rectAttributes(out, n.tile);
            prTextBufferAppend(&out, " result=\"n");
            prTextBufferAppendU64(&out, index, 10);
            prTextBufferAppend(&out, "t\"/><feTile in=\"n");
            prTextBufferAppendU64(&out, index, 10);
            prTextBufferAppend(&out, "t\"");
            break;
        case PrDrawFilterKind_Shadow:
            shadowPrimitives(out, n, index);
            return;
        case PrDrawFilterKind_DisplacementMap:
            prTextBufferAppend(&out, "<feDisplacementMap");
            inputAttribute(out, "in", n.inputs[0]);
            inputAttribute(out, "in2", n.inputs[1]);
            numberAttribute(out, "scale", double(n.displacement.scale));
            prTextBufferAppend(&out, " xChannelSelector=\"");
            prTextBufferAppendChar(&out, kChannels[n.displacement.x]);
            prTextBufferAppend(&out, "\" yChannelSelector=\"");
            prTextBufferAppendChar(&out, kChannels[n.displacement.y]);
            prTextBufferAppendChar(&out, '"');
            break;
        case PrDrawFilterKind_Lighting: {
            const PrDrawFilterLighting& l = n.lighting;
            bool diffuse = l.kind == PrDrawLightingKind_Diffuse;
            prTextBufferAppend(&out, diffuse ? "<feDiffuseLighting" : "<feSpecularLighting");
            inputAttribute(out, "in", n.inputs[0]);
            numberAttribute(out, "surfaceScale", double(l.surfaceScale));
            numberAttribute(out, diffuse ? "diffuseConstant" : "specularConstant", double(l.constant));
            if (!diffuse)
                numberAttribute(out, "specularExponent", double(l.specularExponent));
            colorAttributes(out, "lighting-color", "lighting-opacity", prColorFromColor16(l.color));
            primitiveAttributes(out, n, index);
            prTextBufferAppendChar(&out, '>');
            const PrDrawLight& light = l.light;
            constexpr float kDegrees = 180 / kPrF32Pi;
            if (light.kind == PrDrawLightKind_Distant) {
                prTextBufferAppend(&out, "<feDistantLight");
                numberAttribute(out, "azimuth", double(light.azimuth * kDegrees));
                numberAttribute(out, "elevation", double(light.elevation * kDegrees));
            } else {
                prTextBufferAppend(&out, light.kind == PrDrawLightKind_Point ? "<fePointLight" : "<feSpotLight");
                numberAttribute(out, "x", double(light.position.x));
                numberAttribute(out, "y", double(light.position.y));
                numberAttribute(out, "z", double(light.position.z));
                if (light.kind == PrDrawLightKind_Spot) {
                    numberAttribute(out, "pointsAtX", double(light.pointsAt.x));
                    numberAttribute(out, "pointsAtY", double(light.pointsAt.y));
                    numberAttribute(out, "pointsAtZ", double(light.pointsAt.z));
                    numberAttribute(out, "specularExponent", double(light.spotExponent));
                    if (light.coneAngle != 0)
                        numberAttribute(out, "limitingConeAngle", double(light.coneAngle * kDegrees));
                }
            }
            prTextBufferAppend(&out, diffuse ? "/></feDiffuseLighting>" : "/></feSpecularLighting>");
            return;
        }
        default:
            return;
    }
    primitiveAttributes(out, n, index);
    prTextBufferAppend(&out, "/>");
}

// Defines the layer's filter, measured in the layer's space, over `region`, an area of that space, and returns its id.
uint32_t defineFilter(SvgWriter& s, const PrDrawFilter* filter, PrRect region) {
    uint32_t id = nextId(s);
    PrTextBuffer& out = s.defs;
    prTextBufferAppend(&out, "<filter");
    idAttribute(out, "id", 'x', id);
    prTextBufferAppend(&out, " filterUnits=\"userSpaceOnUse\" primitiveUnits=\"userSpaceOnUse\"");
    rectAttributes(out, region);
    prTextBufferAppendChar(&out, '>');
    const PrDrawFilterNode* nodes = prDrawFilterNodes(filter);
    uint32_t count = prDrawFilterNodeCount(filter);
    for (uint32_t i = 0; i < count; ++i)
        nodePrimitives(out, nodes[i], i);
    prTextBufferAppend(&out, "</filter>\n");
    return id;
}

// ---------------------------------------------------------------------------------------------------------------------
// Scopes

void pushClip(SvgWriter& s, const PrDrawGeometry* geometry, PrAffine2 transform) {
    uint32_t id = nextId(s);
    PrTextBuffer& defs = s.defs;
    prTextBufferAppend(&defs, "<clipPath");
    idAttribute(defs, "id", 'c', id);
    prTextBufferAppend(&defs, "><path d=\"");
    pathData(defs, pathOf(s, geometry));
    prTextBufferAppendChar(&defs, '"');
    transformAttribute(defs, transform);
    if (geometry->rule == PrPathFillRule_EvenOdd)
        prTextBufferAppend(&defs, " clip-rule=\"evenodd\"");
    prTextBufferAppend(&defs, "/></clipPath>\n");
    PrTextBuffer& out = output(s);
    prTextBufferAppend(&out, "<g");
    urlAttribute(out, "clip-path", 'c', id);
    prTextBufferAppend(&out, ">\n");
}

// Opens a layer's group. A filter is measured in the layer's space, so a filtered layer's group is in that space, and a
// group inside it of the inverse transform returns to the root's space, in which the walk gives what the layer holds.
void pushLayer(SvgWriter& s, const PrDrawTranslateScope& scope) {
    PrTextBuffer& out = output(s);
    PrAffine2 toRoot = scope.layer.transform;
    PrAffine2 fromRoot{};
    const PrDrawFilter* filter = scope.layer.filter;
    bool inverse = filter != nullptr && !prAffine2IsIdentity(toRoot) && prAffine2Invert(toRoot, &fromRoot);
    if (filter != nullptr && !inverse)
        fromRoot = prAffine2Identity();
    prTextBufferAppend(&out, "<g");
    if (inverse)
        transformAttribute(out, toRoot);
    if (filter != nullptr) {
        PrRect region = prDrawFilterRegion(filter);
        if (prRectIsEmpty(region))
            region = prAffine2MapRect(fromRoot, scope.bounds);
        urlAttribute(out, "filter", 'x', defineFilter(s, filter, region));
    }
    if (scope.layer.opacity < 1)
        numberAttribute(out, "opacity", double(scope.layer.opacity));
    PrDrawBlendMode blendMode = scope.layer.blendMode;
    if (blendMode != PrDrawBlendMode_Normal || scope.layer.isolated) {
        prTextBufferAppend(&out, " style=\"");
        if (blendMode != PrDrawBlendMode_Normal) {
            prTextBufferAppend(&out, "mix-blend-mode:");
            prTextBufferAppend(&out, kBlendModes[blendMode]);
            prTextBufferAppend(&out, ";");
        }
        if (scope.layer.isolated)
            prTextBufferAppend(&out, "isolation:isolate");
        prTextBufferAppendChar(&out, '"');
    }
    s.layers.push(SvgOpenLayer{&out, out.size, inverse, fromRoot});
    prTextBufferAppend(&out, ">\n");
    if (inverse) {
        prTextBufferAppend(&out, "<g");
        transformAttribute(out, fromRoot);
        prTextBufferAppend(&out, ">\n");
    }
}

void popLayer(SvgWriter& s) {
    SvgOpenLayer layer = s.layers.last();
    s.layers.pop();
    prTextBufferAppend(&output(s), layer.inverse ? "</g></g>\n" : "</g>\n");
}

// Opens the mask of the layer that is open: what is drawn next is the mask's content.
void pushMask(SvgWriter& s) {
    PrTextBuffer* content = nullptr;
    if (s.spare.count != 0) {
        content = s.spare.last();
        s.spare.pop();
    } else {
        content = allocZeroed<PrTextBuffer>();
    }
    prTextBufferClear(content);
    s.outputs.push(content);
}

// Defines the mask from its content, and gives the layer that is open the mask: its alpha or luminance, inverted by a
// filter over the mask's area if it inverts. A luminance mask that inverts is the alpha of one minus its luminance
// times its alpha.
void popMask(SvgWriter& s, const PrDrawTranslateScope& scope) {
    PrTextBuffer* content = s.outputs.last();
    s.outputs.pop();
    s.spare.push(content);
    // The mask is in the space of the layer's group, which the content returns to the root's from.
    const SvgOpenLayer& layer = s.layers.last();
    PrRect area = layer.inverse ? prAffine2MapRect(layer.fromRoot, scope.bounds) : scope.bounds;
    bool luminance = scope.mask.mode == PrDrawMaskMode_Luminance;
    bool invert = scope.mask.invert;
    PrTextBuffer& defs = s.defs;
    uint32_t inverted = 0;
    if (invert) {
        inverted = nextId(s);
        prTextBufferAppend(&defs, "<filter");
        idAttribute(defs, "id", 'x', inverted);
        prTextBufferAppend(&defs, " filterUnits=\"userSpaceOnUse\" color-interpolation-filters=\"sRGB\"");
        rectAttributes(defs, area);
        prTextBufferAppendChar(&defs, '>');
        if (luminance) {
            prTextBufferAppend(&defs, "<feColorMatrix type=\"luminanceToAlpha\" result=\"l\"/>"
                "<feComposite in=\"l\" in2=\"SourceAlpha\" operator=\"in\"/>");
        }
        prTextBufferAppend(&defs, "<feComponentTransfer><feFuncA type=\"table\" tableValues=\"1 0\"/>"
            "</feComponentTransfer></filter>\n");
    }
    uint32_t id = nextId(s);
    prTextBufferAppend(&defs, "<mask");
    idAttribute(defs, "id", 'm', id);
    prTextBufferAppend(&defs, " maskUnits=\"userSpaceOnUse\"");
    rectAttributes(defs, area);
    prTextBufferAppend(&defs, luminance && !invert ? " mask-type=\"luminance\">" : " mask-type=\"alpha\">");
    if (inverted != 0) {
        prTextBufferAppend(&defs, "<g");
        urlAttribute(defs, "filter", 'x', inverted);
        prTextBufferAppendChar(&defs, '>');
    }
    if (layer.inverse) {
        prTextBufferAppend(&defs, "<g");
        transformAttribute(defs, layer.fromRoot);
        prTextBufferAppendChar(&defs, '>');
    }
    prTextBufferAppend(&defs, prTextBufferView(content));
    if (layer.inverse)
        prTextBufferAppend(&defs, "</g>");
    if (inverted != 0)
        prTextBufferAppend(&defs, "</g>");
    prTextBufferAppend(&defs, "</mask>\n");
    // The layer's group takes the mask: its tag gains the attribute where it ends.
    PrTextBuffer& tag = *layer.out;
    prTextBufferClear(&s.scratch);
    urlAttribute(s.scratch, "mask", 'm', id);
    prTextBufferInsert(&tag, layer.tagEnd, prTextBufferView(&s.scratch));
}

void svgPush(void* PR_NULLABLE context, const PrDrawTranslateScope* scope) {
    SvgWriter& s = *static_cast<SvgWriter*>(context);
    if (scope->kind == PrDrawTranslateScopeKind_Mark)
        return;
    endGroup(s);
    switch (scope->kind) {
        case PrDrawTranslateScopeKind_Clip:
            pushClip(s, &scope->clip.geometry, scope->clip.transform);
            break;
        case PrDrawTranslateScopeKind_Layer:
            pushLayer(s, *scope);
            break;
        default:
            pushMask(s);
            break;
    }
}

void svgPop(void* PR_NULLABLE context, const PrDrawTranslateScope* scope) {
    SvgWriter& s = *static_cast<SvgWriter*>(context);
    if (scope->kind == PrDrawTranslateScopeKind_Mark)
        return;
    endGroup(s);
    switch (scope->kind) {
        case PrDrawTranslateScopeKind_Clip:
            prTextBufferAppend(&output(s), "</g>\n");
            break;
        case PrDrawTranslateScopeKind_Layer:
            popLayer(s);
            break;
        default:
            popMask(s, *scope);
            break;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Documents

void destroyWriter(PrDrawWriter* writer) {
    SvgWriter* s = static_cast<SvgWriter*>(writer);
    prDrawTranslatorDestroy(s->translator);
    prTextBufferReset(&s->defs);
    prTextBufferReset(&s->glyphDefs);
    prTextBufferReset(&s->body);
    prTextBufferReset(&s->scratch);
    s->rgba.reset();
    s->png.reset();
    prTextBufferReset(&s->encoded);
    s->stops.reset();
    s->glyphs.reset();
    s->glyphIndex.reset();
    s->images.reset();
    s->imageIndex.reset();
    for (PrTextBuffer* spare : s->spare) {
        prTextBufferReset(spare);
        prMemoryFree(spare);
    }
    s->spare.reset();
    s->outputs.reset();
    s->layers.reset();
    prPathDestroy(s->path);
    prMemoryFree(s);
}

void begin(PrDrawWriter* writer, const PrDrawWriterDocumentDesc* desc) {
    SvgWriter& s = *static_cast<SvgWriter*>(writer);
    s.document = *desc;
    s.page = 0;
}

// Writes the page as a document of its own, of its sheet's extent, which defines what it uses, so each page's ids start
// again. SVG has no boxes of print production.
void addPage(PrDrawWriter* writer, const PrDrawWriterPage* page) {
    SvgWriter& s = *static_cast<SvgWriter*>(writer);
    PrVec2 extent = page->extent;
    prTextBufferClear(&s.defs);
    prTextBufferClear(&s.glyphDefs);
    prTextBufferClear(&s.body);
    s.glyphs.clear();
    s.glyphIndex.clear();
    s.images.clear();
    s.imageIndex.clear();
    s.nextId = 0;
    s.outputs.clear();
    s.outputs.push(&s.body);
    s.layers.clear();
    s.grouped = false;
    prDrawTranslatorDraw(s.translator, &page->play, prDAffine2Identity(), PrRect{0, 0, extent.x, extent.y});
    endGroup(s);
    PrTextBuffer& out = s.scratch;
    prTextBufferClear(&out);
    prTextBufferAppend(&out, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<svg xmlns=\"http://www.w3.org/2000/svg\"");
    numberAttribute(out, "width", double(extent.x));
    numberAttribute(out, "height", double(extent.y));
    prTextBufferAppend(&out, " viewBox=\"0 0 ");
    drawWriterAppendNumber(out, double(extent.x));
    prTextBufferAppendChar(&out, ' ');
    drawWriterAppendNumber(out, double(extent.y));
    prTextBufferAppendChar(&out, '"');
    if (s.document.language.size != 0) {
        prTextBufferAppend(&out, " lang=\"");
        escaped(out, s.document.language);
        prTextBufferAppendChar(&out, '"');
    }
    prTextBufferAppend(&out, ">\n");
    if (s.document.title.size != 0) {
        prTextBufferAppend(&out, "<title>");
        escaped(out, s.document.title);
        prTextBufferAppend(&out, "</title>\n");
    }
    if (s.defs.size != 0 || s.glyphDefs.size != 0) {
        prTextBufferAppend(&out, "<defs>\n");
        prTextBufferAppend(&out, prTextBufferView(&s.glyphDefs));
        prTextBufferAppend(&out, prTextBufferView(&s.defs));
        prTextBufferAppend(&out, "</defs>\n");
    }
    uint32_t written = s.page++;
    s.document.write(s.document.context, written, prStringBytes(prTextBufferView(&out)));
    s.document.write(s.document.context, written, prStringBytes(prTextBufferView(&s.body)));
    s.document.write(s.document.context, written, PrByteView{reinterpret_cast<const uint8_t*>("</svg>\n"), 7});
}

void end(PrDrawWriter* writer) {
    (void)writer;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrDrawWriter* prDrawWriterSvgCreate(const PrDrawWriterOptions* PR_NULLABLE options) {
    SvgWriter* s = allocZeroed<SvgWriter>();
    s->destroyFn = destroyWriter;
    s->beginFn = begin;
    s->addPageFn = addPage;
    s->endFn = end;
    s->options = options != nullptr ? *options : prDrawWriterOptionsDefault();
    s->path = prPathCreate();
    PrDrawTranslateFormat format{
        .context = s,
        .caps = PrDrawTranslateCaps{
            .blendModes = ((1u << PrDrawBlendMode_Count) - 1) & ~(1u << PrDrawBlendMode_HardMix),
            .composites = 1u << PrDrawComposite_SourceOver,
            .flags = PrDrawTranslateFlag_BrushedStrokes | PrDrawTranslateFlag_Masks | PrDrawTranslateFlag_Shadows,
            .brush = svgBrush,
            .filter = svgFilter,
        },
        .fill = svgFill,
        .stroke = svgStroke,
        .glyphs = svgGlyphs,
        .image = svgImage,
        .shadow = svgShadow,
        .push = svgPush,
        .pop = svgPop,
    };
    s->translator = prDrawTranslatorCreate(&format, s->options.rasterizer, s->options.rasterScale);
    return s;
}
