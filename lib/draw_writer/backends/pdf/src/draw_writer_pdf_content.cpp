// The PDF writer's content: the operators of pages and forms, their graphics state, paints, images, layers and soft
// masks, and the marked content that tags them.

#include "draw_writer/backends/pdf/src/draw_writer_pdf_content.h"

#include "pr/draw_lower.h"
#include "pr/float.h"
#include "pr/float16.h"
#include "pr/hash.h"
#include "pr/mem.h"
#include "pr/semantic.h"
#include "pr/string_ops.h"

#include "draw_writer/backends/pdf/src/draw_writer_pdf_output.h"
#include "draw_writer/backends/pdf/src/draw_writer_pdf_structure.h"

namespace pr_impl {

namespace {

constexpr PrStringView kBlendModes[PrDrawBlendMode_Count] = {
    "Normal", "Multiply", "Screen", "Overlay", "Darken", "Lighten", "ColorDodge", "ColorBurn", "HardLight",
    "SoftLight", "Difference", "Exclusion", "", "Hue", "Saturation", "Color", "Luminosity",
};

// Appends a path's segments, mapped by `transform`.
void pathOps(PrTextBuffer& out, const PrPath* path, PrAffine2 transform) {
    const PrPathVerb* verbs = prPathVerbs(path);
    const PrVec2* points = prPathPoints(path);
    uint32_t at = 0;
    PrVec2 last{0, 0};
    auto point = [&]() {
        PrVec2 q = prAffine2MapPoint(transform, points[at++]);
        pdfOperand(out, double(q.x));
        pdfOperand(out, double(q.y));
        return q;
    };
    uint32_t count = prPathVerbCount(path);
    for (uint32_t i = 0; i < count; ++i) {
        switch (verbs[i]) {
            case PrPathVerb_Move:
                // A closed subpath of four sides along the axes, starting along x, is the rectangle that re appends
                // (ISO 32000-2, 8.5.2.1), which goes around it in the same direction.
                if (i + 4 < count && verbs[i + 1] == PrPathVerb_Line && verbs[i + 2] == PrPathVerb_Line &&
                        verbs[i + 3] == PrPathVerb_Line && verbs[i + 4] == PrPathVerb_Close) {
                    PrVec2 c[4];
                    for (uint32_t k = 0; k < 4; ++k)
                        c[k] = prAffine2MapPoint(transform, points[at + k]);
                    if (c[0].y == c[1].y && c[1].x == c[2].x && c[2].y == c[3].y && c[3].x == c[0].x) {
                        const float values[4] = {c[0].x, c[0].y, c[2].x - c[0].x, c[2].y - c[0].y};
                        for (float v : values)
                            pdfOperand(out, double(v));
                        pdfOperation(out, PrPdfOperator_re);
                        at += 4;
                        last = c[0];
                        i += 4;
                        break;
                    }
                }
                last = point();
                pdfOperation(out, PrPdfOperator_m);
                break;
            case PrPathVerb_Line:
                last = point();
                pdfOperation(out, PrPdfOperator_l);
                break;
            case PrPathVerb_Quad: {
                // A quadratic is the cubic whose controls lie two thirds of the way to its control.
                PrVec2 c = prAffine2MapPoint(transform, points[at]);
                PrVec2 e = prAffine2MapPoint(transform, points[at + 1]);
                at += 2;
                PrVec2 c1{last.x + (c.x - last.x) * 2 / 3, last.y + (c.y - last.y) * 2 / 3};
                PrVec2 c2{e.x + (c.x - e.x) * 2 / 3, e.y + (c.y - e.y) * 2 / 3};
                const PrVec2 values[3] = {c1, c2, e};
                for (const PrVec2& v : values) {
                    pdfOperand(out, double(v.x));
                    pdfOperand(out, double(v.y));
                }
                pdfOperation(out, PrPdfOperator_c);
                last = e;
                break;
            }
            case PrPathVerb_Cubic:
                point();
                point();
                last = point();
                pdfOperation(out, PrPdfOperator_c);
                break;
            default:
                pdfOperation(out, PrPdfOperator_h);
                break;
        }
    }
}

// Returns the geometry as a path, in the writer's scratch.
const PrPath* pathOf(PdfWriter& p, const PrDrawGeometry* geometry) {
    prPathClear(p.path);
    prDrawGeometryToPath(geometry, p.path);
    return p.path;
}

// Opens a marked-content sequence in the current stream: an artifact's, or one for the open mark at `index`, with a new
// id in the stream.
void openSequence(PdfWriter& p, uint32_t index) {
    PdfContentStream& s = pdfCurrent(p);
    PrTextBuffer& out = pdfContent(p);
    s.sequence = index;
    s.sequenceDepth = s.saved.count;
    if (index == kPdfArtifact) {
        prPdfContentWriteName(&out, "Artifact");
        pdfOperation(out, PrPdfOperator_BMC);
        return;
    }
    PdfOpenMark& open = p.openMarks.data[index];
    uint32_t mark = p.marks.count;
    p.marks.push(PdfMark{
        .key = open.key,
        .page = p.pages.count - 1,
        .stream = s.kind != PdfStreamKind_Page ? s.object : kPdfNoObject,
        .mcid = s.nextMcid++,
        .structParents = s.structParents,
        .bounds = PrRect{0, 0, 0, 0},
    });
    if (open.first == kHashMissing)
        open.first = mark;
    PrSemanticNodeDesc described = pdfWrittenDesc(p, pdfNodeOfKey(p, open.key));
    const PrPdfEntry properties[1] = {{"MCID", prPdfValueFromInteger(p.marks.last().mcid)}};
    PrPdfValue list = prPdfValueFromEntries(properties, 1);
    prPdfContentWriteName(&out, prSemanticNodeStructureName(&described));
    prPdfContentWriteValue(&out, &list);
    pdfOperation(out, PrPdfOperator_BDC);
}

// Returns the sequence that what paints now belongs in: the innermost tagged mark's, or an artifact's if no tagged mark
// is open or the stream is a soft mask's.
uint32_t wantedSequence(const PdfWriter& p, const PdfContentStream& s) {
    if (s.kind == PdfStreamKind_Mask)
        return kPdfArtifact;
    for (uint32_t i = p.openMarks.count; i-- > 0;) {
        if (p.openMarks.data[i].tagged)
            return i;
    }
    return kPdfArtifact;
}

// Selects the graphics state `key`, writing its object the first time that the document uses it.
void selectState(PdfWriter& p, const PdfStateKey& key) {
    PdfGraphicsState& tracked = pdfCurrent(p).state;
    bool initial =
        key.fill == 1 && key.stroke == 1 && key.blendMode == PrDrawBlendMode_Normal && !pdfIsObject(key.mask);
    if (initial && tracked.extGState == kHashMissing)
        return;
    if (tracked.extGState != kHashMissing && prMemEquals(&p.states.data[tracked.extGState].key, &key, sizeof(key)))
        return;
    uint32_t hash = uint32_t(prHashBytes(&key, sizeof(key), 0));
    uint32_t found = p.stateIndex.find(hash, [&](uint32_t at) {
        return prMemEquals(&p.states.data[at].key, &key, sizeof(key));
    });
    if (found == kHashMissing) {
        found = p.states.count;
        PrPdfReference object = prPdfWriterReserve(p.file);
        p.states.push(PdfState{key, object});
        p.stateIndex.insert(hash, found);
        PrPdfBuilder* values = p.values;
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("ExtGState"));
        prPdfBuilderAddEntry(values, "ca", pdfNumber(double(key.fill)));
        prPdfBuilderAddEntry(values, "CA", pdfNumber(double(key.stroke)));
        if (key.blendMode != PrDrawBlendMode_Normal)
            prPdfBuilderAddEntry(values, "BM", prPdfValueFromName(kBlendModes[key.blendMode]));
        if (pdfIsObject(key.mask)) {
            bool luminosity = key.maskMode == PrDrawMaskMode_Luminance;
            prPdfBuilderBeginDictionary(values);
            prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("Mask"));
            prPdfBuilderAddEntry(values, "S", prPdfValueFromName(luminosity ? "Luminosity" : "Alpha"));
            prPdfBuilderAddEntry(values, "G", prPdfValueFromReference(key.mask));
            if (key.maskInvert)
                prPdfBuilderAddEntry(values, "TR", prPdfValueFromReference(p.invert));
            prPdfBuilderAddEntry(values, "SMask", prPdfBuilderEnd(values));
        }
        pdfWriteDictionary(p, object);
    }
    PrTextBuffer& out = pdfCurrent(p).content;
    pdfResource(out, 'G', found);
    pdfOperation(out, PrPdfOperator_gs);
    pdfCurrent(p).state.extGState = initial ? kHashMissing : found;
}

// Returns the color's red, green and blue as an array.
PrPdfValue rgb(PrPdfBuilder* values, PrColor color) {
    color = drawWriterClamp(color);
    const double components[3] = {double(color.r), double(color.g), double(color.b)};
    return pdfNumbers(values, components);
}

// Returns a linear piece of a gradient's function, from `a` to `b` (ISO 32000-2, 7.10.3).
PrPdfValue gradientPiece(PrPdfBuilder* values, PrColor a, PrColor b) {
    static const double kDomain[2] = {0, 1};
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "FunctionType", prPdfValueFromInteger(2));
    prPdfBuilderAddEntry(values, "Domain", pdfNumbers(values, kDomain));
    prPdfBuilderAddEntry(values, "N", prPdfValueFromInteger(1));
    prPdfBuilderAddEntry(values, "C0", rgb(values, a));
    prPdfBuilderAddEntry(values, "C1", rgb(values, b));
    return prPdfBuilderEnd(values);
}

// Returns the function of a gradient's stops: a stitching function of linear pieces (ISO 32000-2, 7.10.4).
PrPdfValue gradientFunction(PrPdfBuilder* values, const PrDrawGradientStop* stops, uint32_t count) {
    if (count == 1)
        return gradientPiece(values, stops[0].color, stops[0].color);
    if (count == 2 && stops[0].offset == 0 && stops[1].offset == 1)
        return gradientPiece(values, stops[0].color, stops[1].color);
    // The pieces run between consecutive stops, from 0 to 1, with the end colors held before the first stop and after
    // the last.
    RawArray<PrDrawGradientStop> all;
    if (stops[0].offset > 0)
        all.push(PrDrawGradientStop{0, stops[0].color});
    all.append(stops, count);
    if (stops[count - 1].offset < 1)
        all.push(PrDrawGradientStop{1, stops[count - 1].color});
    static const double kDomain[2] = {0, 1};
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "FunctionType", prPdfValueFromInteger(3));
    prPdfBuilderAddEntry(values, "Domain", pdfNumbers(values, kDomain));
    prPdfBuilderBeginArray(values);
    for (uint32_t i = 0; i + 1 < all.count; ++i)
        prPdfBuilderAdd(values, gradientPiece(values, all.data[i].color, all.data[i + 1].color));
    prPdfBuilderAddEntry(values, "Functions", prPdfBuilderEnd(values));
    prPdfBuilderBeginArray(values);
    for (uint32_t i = 1; i + 1 < all.count; ++i)
        prPdfBuilderAdd(values, pdfNumber(double(all.data[i].offset)));
    prPdfBuilderAddEntry(values, "Bounds", prPdfBuilderEnd(values));
    prPdfBuilderBeginArray(values);
    for (uint32_t i = 0; i + 1 < all.count; ++i) {
        prPdfBuilderAdd(values, prPdfValueFromInteger(0));
        prPdfBuilderAdd(values, prPdfValueFromInteger(1));
    }
    prPdfBuilderAddEntry(values, "Encode", prPdfBuilderEnd(values));
    all.reset();
    return prPdfBuilderEnd(values);
}

// Returns the index of the shading of the brush times `color`, written the first time that the document uses it, and
// its constant alpha through `alpha`. Brushes of equal kind, coordinates, extension and stops share one.
uint32_t shadingOf(PdfWriter& p, const PrDrawBrush* brush, PrColor color, float* alpha) {
    p.stops.resize(prDrawGradientStopsMax(brush->stopCount, kDrawWriterRampResolution));
    p.stops.count = prDrawGradientStops(brush, color, PrDrawAlpha_Straight, kDrawWriterRampResolution, p.stops.data);
    *alpha = p.stops.count != 0 ? p.stops.data[0].color.a : 1;
    // What decides the shading, as bytes: the kind, the extension, the coordinates and the stops.
    float coords[6] = {};
    uint32_t coordCount = 0;
    if (brush->kind == PrDrawBrushKind_Linear) {
        const float linear[4] =
            {brush->linear.start.x, brush->linear.start.y, brush->linear.end.x, brush->linear.end.y};
        prMemCopy(coords, linear, sizeof(linear));
        coordCount = 4;
    } else {
        const PrDrawRadialGradient& r = brush->radial;
        const float radial[6] = {r.start.x, r.start.y, r.startRadius, r.end.x, r.end.y, r.endRadius};
        prMemCopy(coords, radial, sizeof(radial));
        coordCount = 6;
    }
    uint32_t start = p.shadingBytes.count;
    const uint8_t head[2] = {uint8_t(brush->kind), uint8_t(brush->extend == PrDrawExtend_Pad)};
    p.shadingBytes.append(head, 2);
    p.shadingBytes.append(reinterpret_cast<const uint8_t*>(coords), uint32_t(sizeof(float) * coordCount));
    p.shadingBytes.append(reinterpret_cast<const uint8_t*>(p.stops.data),
        uint32_t(sizeof(PrDrawGradientStop) * p.stops.count));
    uint32_t size = p.shadingBytes.count - start;
    const uint8_t* bytes = p.shadingBytes.data + start;
    uint32_t hash = uint32_t(prHashBytes(bytes, size, 0));
    uint32_t found = p.shadingIndex.find(hash, [&](uint32_t at) {
        const PdfShading& s = p.shadings.data[at];
        return s.size == size && prMemEquals(p.shadingBytes.data + s.start, p.shadingBytes.data + start, size);
    });
    if (found != kHashMissing) {
        p.shadingBytes.count = start;
        return found;
    }
    found = p.shadings.count;
    PrPdfReference object = prPdfWriterReserve(p.file);
    p.shadings.push(PdfShading{start, size, object});
    p.shadingIndex.insert(hash, found);
    PrPdfBuilder* values = p.values;
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "ShadingType", prPdfValueFromInteger(brush->kind == PrDrawBrushKind_Linear ? 2 : 3));
    prPdfBuilderAddEntry(values, "ColorSpace", prPdfValueFromName("DeviceRGB"));
    prPdfBuilderBeginArray(values);
    for (uint32_t i = 0; i < coordCount; ++i)
        prPdfBuilderAdd(values, pdfNumber(double(coords[i])));
    prPdfBuilderAddEntry(values, "Coords", prPdfBuilderEnd(values));
    prPdfBuilderAddEntry(values, "Function", gradientFunction(values, p.stops.data, p.stops.count));
    bool extend = brush->extend == PrDrawExtend_Pad;
    const PrPdfValue extends[2] = {prPdfValueFromBoolean(extend), prPdfValueFromBoolean(extend)};
    prPdfBuilderAddEntry(values, "Extend", prPdfValueFromArray(extends, 2));
    pdfWriteDictionary(p, object);
    return found;
}

// Returns the index of a shading pattern of the gradient of `paint`, whose geometry `toPattern` maps into the pattern
// space of the current stream, and its constant alpha through `alpha`. Equal shadings under equal matrices share one.
uint32_t patternOf(PdfWriter& p, const PrDrawTranslatePaint& paint, PrAffine2 toPattern, float* alpha) {
    PdfPatternKey key{
        .shading = shadingOf(p, paint.brush, paint.color, alpha),
        .matrix = pdfWrittenMatrix(prAffine2Concat(paint.brushToUser, toPattern)),
    };
    uint32_t hash = uint32_t(prHashBytes(&key, sizeof(key), 0));
    uint32_t found = p.patternIndex.find(hash, [&](uint32_t at) {
        return prMemEquals(&p.patterns.data[at].key, &key, sizeof(key));
    });
    if (found != kHashMissing)
        return found;
    found = p.patterns.count;
    PrPdfReference object = prPdfWriterReserve(p.file);
    p.patterns.push(PdfPattern{key, object});
    p.patternIndex.insert(hash, found);
    PrPdfBuilder* values = p.values;
    const PrAffine2& t = key.matrix;
    const double matrix[6] = {double(t.a), double(t.b), double(t.c), double(t.d), double(t.e), double(t.f)};
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("Pattern"));
    prPdfBuilderAddEntry(values, "PatternType", prPdfValueFromInteger(2));
    prPdfBuilderAddEntry(values, "Matrix", pdfNumbers(values, matrix));
    prPdfBuilderAddEntry(values, "Shading", prPdfValueFromReference(p.shadings.data[key.shading].object));
    pdfWriteDictionary(p, object);
    return found;
}

// The transform from the current stream's space to its pattern space: the page's default space for a page's stream, and
// the form's own space for a form, whose space is the page's in px.
PrAffine2 toPatternSpace(const PdfWriter& p) {
    if (p.streams.data[p.streamDepth - 1].kind != PdfStreamKind_Page)
        return prAffine2Identity();
    double height = double(p.pages.last().extent.y);
    return PrAffine2{float(kPdfPointsPerPx), 0, 0, -float(kPdfPointsPerPx), 0, float(height * kPdfPointsPerPx)};
}

// Returns the index of the image's object, which is written the first time that the image is drawn so.
uint32_t imageObject(PdfWriter& p, const PrDrawTranslateImage& image, bool interpolate) {
    const PrDrawTranslateImageKey& key = image.key;
    uint32_t hash = drawWriterImageKeyHash(key) ^ uint32_t(interpolate);
    uint32_t found = kHashMissing;
    if (key.texture.id != 0) {
        found = p.imageIndex.find(hash, [&](uint32_t at) {
            const PdfImage& held = p.images.data[at];
            return held.interpolate == interpolate && drawWriterImageKeyEquals(held.key, key);
        });
    }
    if (found != kHashMissing)
        return found;
    found = p.images.count;
    PrUVec2 extent = image.pixels.extent;
    bool translucent = drawWriterImageRgba8(image, p.rgba);
    uint32_t pixels = extent.x * extent.y;
    p.rgb.resize(pixels * 3);
    p.alpha.resize(pixels);
    for (uint32_t i = 0; i < pixels; ++i) {
        p.rgb.data[i * 3] = p.rgba.data[i * 4];
        p.rgb.data[i * 3 + 1] = p.rgba.data[i * 4 + 1];
        p.rgb.data[i * 3 + 2] = p.rgba.data[i * 4 + 2];
        p.alpha.data[i] = p.rgba.data[i * 4 + 3];
    }
    PrPdfBuilder* values = p.values;
    auto describe = [&](PrStringView space) {
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("XObject"));
        prPdfBuilderAddEntry(values, "Subtype", prPdfValueFromName("Image"));
        prPdfBuilderAddEntry(values, "ColorSpace", prPdfValueFromName(space));
        prPdfBuilderAddEntry(values, "BitsPerComponent", prPdfValueFromInteger(8));
        prPdfBuilderAddEntry(values, "Width", prPdfValueFromInteger(extent.x));
        prPdfBuilderAddEntry(values, "Height", prPdfValueFromInteger(extent.y));
        if (interpolate)
            prPdfBuilderAddEntry(values, "Interpolate", prPdfValueFromBoolean(true));
    };
    PrPdfReference mask = kPdfNoObject;
    if (translucent) {
        mask = prPdfWriterReserve(p.file);
        describe("DeviceGray");
        pdfWriteStream(p, mask, PrByteView{p.alpha.data, pixels});
    }
    PrPdfReference object = prPdfWriterReserve(p.file);
    describe("DeviceRGB");
    if (pdfIsObject(mask))
        prPdfBuilderAddEntry(values, "SMask", prPdfValueFromReference(mask));
    pdfWriteStream(p, object, PrByteView{p.rgb.data, pixels * 3});
    p.images.push(PdfImage{.key = key, .interpolate = interpolate, .object = object});
    if (key.texture.id != 0)
        p.imageIndex.insert(hash, found);
    return found;
}

void pushClip(PdfWriter& p, const PrDrawGeometry* geometry, PrAffine2 transform) {
    pdfSave(p);
    PrTextBuffer& out = pdfContent(p);
    pathOps(out, pathOf(p, geometry), transform);
    pdfOperation(out, geometry->rule == PrPathFillRule_EvenOdd ? PrPdfOperator_WStar : PrPdfOperator_W);
    pdfOperation(out, PrPdfOperator_n);
}

PdfContentStream& pushStream(PdfWriter& p, PdfStreamKind kind) {
    if (p.streamDepth == p.streams.count)
        p.streams.emplace() = PdfContentStream{};
    PdfContentStream& s = p.streams.data[p.streamDepth++];
    prTextBufferClear(&s.content);
    s.kind = kind;
    s.nextMcid = 0;
    s.mask = kPdfNoObject;
    s.saved.clear();
    s.text = false;
    s.sequence = kPdfNoSequence;
    s.sequenceDepth = 0;
    // A form starts in the state of the stream that paints it, and a transparency group starts with the initial alphas
    // and blend mode (ISO 32000-2, 11.6.6). A page starts in the initial state.
    if (p.streamDepth > 1)
        s.state = p.streams.data[p.streamDepth - 2].state;
    else
        s.state = PdfGraphicsState{.font = kHashMissing, .renderMode = 0};
    s.state.extGState = kHashMissing;
    return s;
}

// Opens a layer, or the soft mask of the layer that is open, as a form, a transparency group, whose stream what it
// holds goes in.
void pushForm(PdfWriter& p, const PrDrawTranslateScope& scope, PdfStreamKind kind) {
    PdfContentStream& s = pushStream(p, kind);
    s.object = prPdfWriterReserve(p.file);
    s.group = scope;
    s.structParents = pdfTagged(p) && kind == PdfStreamKind_Layer ? p.nextStructParents++ : 0;
}

// Writes the form of the stream being written, and returns to the stream around it.
PdfContentStream& popForm(PdfWriter& p) {
    pdfEndSequence(p);
    pdfContent(p);
    PdfContentStream& s = pdfCurrent(p);
    PrPdfBuilder* values = p.values;
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("XObject"));
    prPdfBuilderAddEntry(values, "Subtype", prPdfValueFromName("Form"));
    prPdfBuilderAddEntry(values, "BBox", pdfRect(values, s.group.bounds));
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "S", prPdfValueFromName("Transparency"));
    // A soft mask's luminosity is measured in the group's own color space.
    if (s.kind == PdfStreamKind_Mask)
        prPdfBuilderAddEntry(values, "CS", prPdfValueFromName("DeviceRGB"));
    if (s.kind == PdfStreamKind_Layer && s.group.layer.isolated)
        prPdfBuilderAddEntry(values, "I", prPdfValueFromBoolean(true));
    if (s.kind == PdfStreamKind_Layer && s.group.layer.knockout)
        prPdfBuilderAddEntry(values, "K", prPdfValueFromBoolean(true));
    prPdfBuilderAddEntry(values, "Group", prPdfBuilderEnd(values));
    prPdfBuilderAddEntry(values, "Resources", prPdfValueFromReference(p.resources));
    if (s.kind == PdfStreamKind_Layer && pdfTagged(p))
        prPdfBuilderAddEntry(values, "StructParents", prPdfValueFromInteger(s.structParents));
    pdfWriteStream(p, s.object, prStringBytes(prTextBufferView(&s.content)));
    --p.streamDepth;
    return s;
}

// Writes the layer's form, and paints it in the stream around it with the layer's opacity, blend mode and soft mask.
void popLayer(PdfWriter& p) {
    PdfContentStream& form = popForm(p);
    uint32_t index = p.forms.count;
    p.forms.push(form.object);
    if (pdfIsObject(form.mask) && form.maskInvert && !pdfIsObject(p.invert)) {
        p.invert = prPdfWriterReserve(p.file);
        static const double kDomain[2] = {0, 1};
        static const double kFrom[1] = {1};
        static const double kTo[1] = {0};
        PrPdfBuilder* values = p.values;
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderAddEntry(values, "FunctionType", prPdfValueFromInteger(2));
        prPdfBuilderAddEntry(values, "Domain", pdfNumbers(values, kDomain));
        prPdfBuilderAddEntry(values, "C0", pdfNumbers(values, kFrom));
        prPdfBuilderAddEntry(values, "C1", pdfNumbers(values, kTo));
        prPdfBuilderAddEntry(values, "N", prPdfValueFromInteger(1));
        pdfWriteDictionary(p, p.invert);
    }
    float opacity = form.group.layer.opacity;
    PdfStateKey key{
        .fill = opacity,
        .stroke = opacity,
        .mask = form.mask,
        .blendMode = form.group.layer.blendMode,
        .maskMode = form.maskMode,
        .maskInvert = form.maskInvert,
    };
    // The form's sequences are its own, so it is painted outside the stream's.
    pdfEndSequence(p);
    pdfSave(p);
    selectState(p, key);
    pdfResource(pdfContent(p), 'X', index);
    pdfOperation(pdfContent(p), PrPdfOperator_Do);
    pdfRestore(p);
}

// Writes the soft mask's group, which the layer around it paints through.
void popMask(PdfWriter& p, const PrDrawTranslateScope& scope) {
    PdfContentStream& mask = popForm(p);
    PdfContentStream& layer = pdfCurrent(p);
    layer.mask = mask.object;
    layer.maskMode = scope.mask.mode;
    layer.maskInvert = scope.mask.invert;
}

void pushMark(PdfWriter& p, uint64_t key) {
    p.openMarks.push(PdfOpenMark{key, pdfTagged(p) && pdfKeyTagged(p, key), kHashMissing});
}

void popMark(PdfWriter& p, PrRect bounds) {
    uint32_t index = p.openMarks.count - 1;
    PdfOpenMark open = p.openMarks.last();
    if (pdfCurrent(p).sequence == index)
        pdfEndSequence(p);
    p.openMarks.pop();
    if (open.first != kHashMissing)
        p.marks.data[open.first].bounds = bounds;
}

} // namespace

bool pdfBrush(const PrDrawBrush* brush) {
    if (brush->kind != PrDrawBrushKind_Linear && brush->kind != PrDrawBrushKind_Radial)
        return false;
    if (brush->extend != PrDrawExtend_Pad && brush->extend != PrDrawExtend_None)
        return false;
    // A shading has no alpha of its own, so a gradient whose stops vary in alpha is drawn otherwise.
    for (uint32_t i = 0; i < brush->stopCount; ++i) {
        if (prFloat16ToFloat(brush->stops[i].color.a) < 1)
            return false;
    }
    return true;
}

void pdfFill(void* PR_NULLABLE context, const PrDrawGeometry* geometry, PrAffine2 transform, const PrDrawTranslatePaint* paint) {
    PdfWriter& p = *static_cast<PdfWriter*>(context);
    pdfBeginPainting(p);
    pdfContent(p);
    float alpha = pdfSelectPaint(p, *paint, transform, false);
    pdfSelectState(p, alpha, 1, paint->blendMode);
    pathOps(pdfContent(p), pathOf(p, geometry), transform);
    pdfOperation(pdfContent(p), geometry->rule == PrPathFillRule_EvenOdd ? PrPdfOperator_fStar : PrPdfOperator_f);
}

void pdfStroke(void* PR_NULLABLE context, const PrDrawGeometry* geometry, const PrDrawStroke* stroke,
        PrAffine2 transform, const PrDrawTranslatePaint* paint) {
    PdfWriter& p = *static_cast<PdfWriter*>(context);
    pdfBeginPainting(p);
    pdfSave(p);
    pdfMatrix(pdfContent(p), transform);
    pdfOperation(pdfContent(p), PrPdfOperator_cm);
    float alpha = pdfSelectPaint(p, *paint, transform, true);
    pdfSelectState(p, 1, alpha, paint->blendMode);
    pdfStrokeState(p, pdfContent(p), stroke);
    pathOps(pdfContent(p), pathOf(p, geometry), prAffine2Identity());
    pdfOperation(pdfContent(p), PrPdfOperator_S);
    pdfRestore(p);
}

void pdfImage(void* PR_NULLABLE context, const PrDrawTranslateImage* image, PrRect source, PrRect destination,
        PrAffine2 transform, PrDrawSampling sampling, const PrDrawTranslatePaint* paint) {
    PdfWriter& p = *static_cast<PdfWriter*>(context);
    float sx = (destination.right - destination.left) / (source.right - source.left);
    float sy = (destination.bottom - destination.top) / (source.bottom - source.top);
    if (!prF32IsFinite(sx) || !prF32IsFinite(sy))
        return;
    // Nearest-neighbor sampling keeps the texels' edges sharp, where a reader would otherwise smooth them. PDF/A leaves
    // smoothing an image that is scaled up to the reader (ISO 19005-4, 6.2.7.1).
    bool interpolate = (sampling & PrDrawSamplingFlag_Kind) != PrDrawSampling_Nearest && !p.options.archival;
    uint32_t index = imageObject(p, *image, interpolate);
    PrUVec2 extent = image->pixels.extent;
    pdfBeginPainting(p);
    // An image of what was text reads as that text, unless it is an artifact.
    bool replaced = image->text.size != 0 && (!pdfTagged(p) || pdfCurrent(p).sequence != kPdfArtifact);
    if (replaced)
        pdfBeginActualText(p, image->text);
    pdfSave(p);
    PrTextBuffer& out = pdfContent(p);
    pdfMatrix(out, transform);
    pdfOperation(out, PrPdfOperator_cm);
    pdfSelectState(p, paint->color.a, 1, paint->blendMode);
    // The source is cut from the image by a clip to the destination, and the whole image is scaled so that the source
    // lands on it. An image fills the unit square from its bottom row up, so its rows are flipped to run down.
    pdfOperand(out, double(destination.left));
    pdfOperand(out, double(destination.top));
    pdfOperand(out, double(destination.right - destination.left));
    pdfOperand(out, double(destination.bottom - destination.top));
    pdfOperation(out, PrPdfOperator_re);
    pdfOperation(out, PrPdfOperator_W);
    pdfOperation(out, PrPdfOperator_n);
    float width = float(extent.x) * sx;
    float height = float(extent.y) * sy;
    float left = destination.left - source.left * sx;
    float top = destination.top - source.top * sy;
    pdfMatrix(out, PrAffine2{width, 0, 0, -height, left, top + height});
    pdfOperation(out, PrPdfOperator_cm);
    pdfResource(out, 'I', index);
    pdfOperation(out, PrPdfOperator_Do);
    pdfRestore(p);
    if (replaced)
        pdfEndActualText(p);
}

void pdfPush(void* PR_NULLABLE context, const PrDrawTranslateScope* scope) {
    PdfWriter& p = *static_cast<PdfWriter*>(context);
    switch (scope->kind) {
        case PrDrawTranslateScopeKind_Clip:
            pushClip(p, &scope->clip.geometry, scope->clip.transform);
            break;
        case PrDrawTranslateScopeKind_Layer:
            pushForm(p, *scope, PdfStreamKind_Layer);
            break;
        case PrDrawTranslateScopeKind_Mask:
            pushForm(p, *scope, PdfStreamKind_Mask);
            break;
        default:
            pushMark(p, scope->mark);
            break;
    }
}

void pdfPop(void* PR_NULLABLE context, const PrDrawTranslateScope* scope) {
    PdfWriter& p = *static_cast<PdfWriter*>(context);
    switch (scope->kind) {
        case PrDrawTranslateScopeKind_Clip:
            pdfRestore(p);
            break;
        case PrDrawTranslateScopeKind_Layer:
            popLayer(p);
            break;
        case PrDrawTranslateScopeKind_Mask:
            popMask(p, *scope);
            break;
        default:
            popMark(p, scope->bounds);
            break;
    }
}

PdfContentStream& pdfCurrent(PdfWriter& p) {
    return p.streams.data[p.streamDepth - 1];
}

PrTextBuffer& pdfContent(PdfWriter& p) {
    PdfContentStream& s = pdfCurrent(p);
    if (s.text) {
        pdfOperation(s.content, PrPdfOperator_ET);
        s.text = false;
    }
    return s.content;
}

void pdfSave(PdfWriter& p) {
    pdfOperation(pdfContent(p), PrPdfOperator_q);
    PdfContentStream& s = pdfCurrent(p);
    s.saved.push(s.state);
}

void pdfRestore(PdfWriter& p) {
    PdfContentStream& s = pdfCurrent(p);
    // A sequence that opened within the state ends with it.
    if (s.sequence != kPdfNoSequence && s.sequenceDepth >= s.saved.count)
        pdfEndSequence(p);
    pdfOperation(pdfContent(p), PrPdfOperator_Q);
    s.state = s.saved.last();
    s.saved.pop();
}

void pdfBeginPainting(PdfWriter& p) {
    if (!pdfTagged(p))
        return;
    PdfContentStream& s = pdfCurrent(p);
    uint32_t wanted = wantedSequence(p, s);
    if (s.sequence == wanted)
        return;
    pdfEndSequence(p);
    openSequence(p, wanted);
}

void pdfEndSequence(PdfWriter& p) {
    PdfContentStream& s = pdfCurrent(p);
    if (s.sequence == kPdfNoSequence)
        return;
    pdfOperation(pdfContent(p), PrPdfOperator_EMC);
    s.sequence = kPdfNoSequence;
}

void pdfBeginActualText(PdfWriter& p, PrStringView text) {
    PrTextBuffer& out = pdfContent(p);
    PrPdfBuilder* values = p.values;
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "ActualText", prPdfBuilderEncodeText(values, text));
    PrPdfValue properties = prPdfBuilderEnd(values);
    prPdfContentWriteName(&out, "Span");
    prPdfContentWriteValue(&out, &properties);
    prPdfBuilderClear(values);
    pdfOperation(out, PrPdfOperator_BDC);
}

void pdfEndActualText(PdfWriter& p) {
    pdfOperation(pdfContent(p), PrPdfOperator_EMC);
}

float pdfSelectPaint(PdfWriter& p, const PrDrawTranslatePaint& paint, PrAffine2 transform, bool stroke) {
    PdfContentStream& s = pdfCurrent(p);
    if (paint.brush != nullptr) {
        float alpha = 1;
        uint32_t pattern = patternOf(p, paint, prAffine2Concat(transform, toPatternSpace(p)), &alpha);
        PrTextBuffer& out = pdfCurrent(p).content;
        prPdfContentWriteName(&out, "Pattern");
        pdfOperation(out, stroke ? PrPdfOperator_CS : PrPdfOperator_cs);
        pdfResource(out, 'P', pattern);
        pdfOperation(out, stroke ? PrPdfOperator_SCN : PrPdfOperator_scn);
        if (!stroke)
            pdfCurrent(p).state.fillKnown = false;
        return alpha;
    }
    PrTextBuffer& out = s.content;
    PrColor c = drawWriterClamp(paint.color);
    if (!stroke) {
        const PrColor& known = s.state.fill;
        if (s.state.fillKnown && known.r == c.r && known.g == c.g && known.b == c.b)
            return c.a;
        s.state.fill = c;
        s.state.fillKnown = true;
    }
    pdfOperand(out, double(c.r));
    pdfOperand(out, double(c.g));
    pdfOperand(out, double(c.b));
    pdfOperation(out, stroke ? PrPdfOperator_RG : PrPdfOperator_rg);
    return c.a;
}

void pdfSelectState(PdfWriter& p, float fill, float stroke, PrDrawBlendMode blendMode) {
    selectState(p, PdfStateKey{
        .fill = prF32Clamp(fill, 0, 1),
        .stroke = prF32Clamp(stroke, 0, 1),
        .blendMode = blendMode,
    });
}

void pdfStrokeState(PdfWriter& p, PrTextBuffer& out, const PrDrawStroke* stroke) {
    const PrPathStroke& s = stroke->shape;
    pdfOperand(out, double(s.width));
    pdfOperation(out, PrPdfOperator_w);
    uint32_t cap = s.startCap == PrPathCap_Round ? 1 : s.startCap == PrPathCap_Square ? 2 : 0;
    pdfOperand(out, cap);
    pdfOperation(out, PrPdfOperator_J);
    uint32_t join = s.join == PrPathJoin_Round ? 1 : s.join == PrPathJoin_Bevel ? 2 : 0;
    pdfOperand(out, join);
    pdfOperation(out, PrPdfOperator_j);
    pdfOperand(out, double(prF32Max(s.miterLimit, 1)));
    pdfOperation(out, PrPdfOperator_M);
    if (s.dashes != nullptr && s.dashCount != 0) {
        PrPdfBuilder* values = p.values;
        prPdfBuilderBeginArray(values);
        for (uint32_t i = 0; i < s.dashCount; ++i)
            prPdfBuilderAdd(values, pdfNumber(double(prF32Max(s.dashes[i], 0))));
        PrPdfValue dashes = prPdfBuilderEnd(values);
        prPdfContentWriteValue(&out, &dashes);
        prPdfBuilderClear(values);
        pdfOperand(out, double(s.dashOffset));
        pdfOperation(out, PrPdfOperator_d);
    }
}

void pdfBeginPage(PdfWriter& p, PdfWrittenPage& page) {
    p.streamDepth = 0;
    p.openMarks.clear();
    PdfContentStream& s = pushStream(p, PdfStreamKind_Page);
    s.object = page.object;
    s.structParents = page.structParents;
    // The page's content is in px with y down, from its top left.
    double height = double(page.extent.y) * kPdfPointsPerPx;
    pdfMatrix(s.content, PrAffine2{float(kPdfPointsPerPx), 0, 0, -float(kPdfPointsPerPx), 0, float(height)});
    pdfOperation(s.content, PrPdfOperator_cm);
}

void pdfEndPage(PdfWriter& p, PdfWrittenPage& page) {
    pdfEndSequence(p);
    pdfContent(p);
    PdfContentStream& done = p.streams.data[0];
    prPdfWriterWriteStream(p.file, page.content, nullptr, prStringBytes(prTextBufferView(&done.content)));
    p.streamDepth = 0;
}

bool pdfTagged(const PdfWriter& p) {
    return p.semantics != nullptr;
}

} // namespace pr_impl
