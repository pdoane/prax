// The PDF draw writer, which writes draw lists as a PDF 2.0 document (ISO 32000-2), a page for each list, tagged if the
// document has a structure. lib/pdf writes the file from the values that the writer builds, and the operations of its
// content streams.
//
// PDF 2.0 - ISO 32000-2:2020. Tagged PDF - ISO 32000-2, 14.7 and 14.8. PDF/UA-2 - ISO 14289-2.

#include "pr/draw_pdf.h"

#include "pr/alloc.h"
#include "pr/color_profile.h"
#include "pr/draw_glyph.h"
#include "pr/draw_lower.h"
#include "pr/draw_writer_backend.h"
#include "pr/float.h"
#include "pr/font_subset.h"
#include "pr/hash_index.h"
#include "pr/integer.h"
#include "pr/mem.h"
#include "pr/min_max.h"
#include "pr/pdf.h"
#include "pr/pdf_content.h"
#include "pr/pdf_writer.h"
#include "pr/raw_array.h"
#include "pr/sort.h"
#include "pr/span.h"
#include "pr/string_ops.h"
#include "pr/utf8.h"

#include "draw/backends/shared/src/draw_shared_writer.h"

namespace pr_impl {

namespace {

// Points per px: a px is a 96th of an inch, and PDF's default space has 72 points to the inch.
constexpr double kPointsPerPx = 0.75;

// The most objects that an object stream holds, if the writer has a codec. A stream of more objects compresses better,
// and a reader decompresses the whole stream to read any one of them.
constexpr uint32_t kObjectStreamCapacity = 512;

// The structure namespaces (ISO 32000-2, 14.7.4).
constexpr PrStringView kNamespace1 = "http://iso.org/pdf/ssn";
constexpr PrStringView kNamespace2 = "http://iso.org/pdf2/ssn";

// The reference to no object.
constexpr PrPdfReference kNoObject = {kPrPdfObjectNone, 0};

// A font that the document shows text in, and the glyphs that it shows.
struct PdfFont {
    const PrFont* font;
    PrPdfReference object;              // the Type 0 font
    PrFontSubsetFormat format;
    RawArray<uint8_t> used;             // by glyph: nonzero if shown
    RawArray<double> widths;            // by glyph: its width in the font's widths, once it is shown
    RawArray<uint32_t> unicodeStart;    // by glyph: where its characters start in `unicode`, or zero for none
    RawArray<uint32_t> unicodeSize;     // by glyph
    PrTextBuffer unicode{};             // UTF-8, starting with one byte so that offsets are never zero

    // By glyph: the characters of the cluster that it first showed without characters of its own, where they start in
    // `unicode`, or zero for none, and their size, which map it if nothing else does.
    RawArray<uint32_t> clusterStart;
    RawArray<uint32_t> clusterSize;
};

// An image that the document holds once, however many times it is drawn.
struct PdfImage {
    DrawSharedImageKey key;
    PrPdfReference object;
};

// A graphics state of constant alphas and a blend mode.
struct PdfState {
    float fill;
    float stroke;
    PrDrawBlendMode blendMode;
    PrPdfReference object;
};

// The parameters of a content stream's graphics state that the writer tracks, so that it leaves out an operator that
// would set a parameter to the value that it holds. Saving and restoring the graphics state (q and Q) saves and
// restores them.
struct PdfGraphicsState {
    PrColor fill;                       // the nonstroking color, if `fillKnown`
    uint32_t extGState;                 // by state: the selected state, or kHashMissing for the initial alphas
    uint32_t font;                      // by font: the text font, or kHashMissing if it is not known
    double fontSize;                    // the text font size, as written
    double charSpacing;                 // the character spacing (Tc), as written
    uint8_t renderMode;                 // the text rendering mode
    bool fillKnown;
};

// A content stream being written: a page's, or a group's form.
struct PdfContentStream {
    PrTextBuffer content{};
    PrPdfReference object;              // the form, or the page for a page's stream
    uint32_t structParents;             // its key in the parent tree, if the document is tagged
    uint32_t nextMcid;
    PrRect bounds;                      // a form's bounding box, in page px
    DrawSharedGroup group;
    bool form;

    PdfGraphicsState state;
    RawArray<PdfGraphicsState> saved;   // the states that q saved, innermost last

    // The text object that the stream has open, if `text`. Text runs that follow one another share it, and any other
    // operator closes it first. The text line matrix is as written, and moves from one run to the next by Td while its
    // linear part stays the same.
    bool text;
    PrAffine2 line;

    // True while the stream has an artifact's marked-content sequence open. Operations that paint artifacts one after
    // another share one sequence, which closes before anything that is not an artifact and before q and Q, so that it
    // nests with the graphics state.
    bool artifact;
};

// A mark's content as the document holds it: a marked-content sequence of a stream.
struct PdfMark {
    uint64_t key;
    uint32_t page;                      // the index of the page
    PrPdfReference stream;              // the form that holds it, or kNoObject for the page's own stream
    uint32_t mcid;
    uint32_t structParents;
    PrRect bounds;                      // in page px
};

// A mark that a walk has open, and the marked-content sequence that it is in, if any.
struct PdfOpenMark {
    uint64_t key;
    uint32_t mark;                      // the index of the mark, or kHashMissing for a mark that tags nothing
};

// A page as the document holds it.
struct WrittenPage {
    PrPdfReference object;
    PrPdfReference content;
    uint32_t structParents;
    PrVec2 extent;                      // px
    PrRect bleed;                       // px from the top left, empty for the whole page
    PrRect trim;                        // px from the top left, empty for the whole page
    RawArray<PrPdfReference> annotations;
};

struct PdfWriter : PrDrawWriter {
    PrDrawWriterOptions options;
    DrawSharedWalker walker;
    PrDrawDocumentDesc document;
    const PrSemanticTree* PR_NULLABLE semantics;

    PrPdfWriter* PR_NULLABLE file;      // the document's file, between its begin and its end
    PrPdfBuilder* values;               // the values of the object being written, cleared once it is written

    // The objects that every document has, reserved first.
    PrPdfReference catalog;
    PrPdfReference pageTree;
    PrPdfReference resources;           // the resources that every page and form shares

    RawArray<WrittenPage> pages;
    RawArray<PdfContentStream> streams;        // the streams being written, innermost last
    uint32_t streamDepth;

    RawArray<PdfFont> fonts;
    KeyIndex fontIndex;
    RawArray<PdfImage> images;
    HashIndex imageIndex;               // `images`, by the hash of the key
    RawArray<PdfState> states;
    RawArray<PrPdfReference> patterns;  // by pattern
    RawArray<PrPdfReference> forms;     // by form

    // Tagging: the node that each key belongs to, the marks of each, and what each stream's parent tree entry holds.
    RawArray<uint64_t> keys;            // the structure's keys
    RawArray<uint32_t> keyNodes;        // by key: its node
    KeyIndex keyIndex;
    RawArray<PdfMark> marks;
    RawArray<PdfOpenMark> openMarks;
    uint32_t nextStructParents;
    PrPdfReference namespaceObject;     // the namespace of PDF 2.0's structure types
    PrPdfReference legacyNamespace;     // the namespace of PDF 1.7's
    bool accessible;                    // the structure gives what PDF/UA requires of its producer (planNode)

    // Scratch.
    RawArray<uint32_t> glyphStarts;     // by glyph of a run: where its characters start in the run's text
    RawArray<uint32_t> glyphSizes;      // by glyph of a run
    RawArray<uint32_t> clusterSizes;    // by glyph of a run: the size of its cluster's characters
    RawArray<uint64_t> clusterOrder;
    RawArray<int64_t> gaps;             // by glyph of a text line: its gap after the glyph before it, in thousandths
    RawArray<uint8_t> shown;            // the glyph ids of a string of a TJ array, each in two bytes
    RawArray<uint8_t> alpha;
    RawArray<DrawSharedStop> stops;
    PrPath* path;
};

// ---------------------------------------------------------------------------------------------------------------------
// Values

// Returns a number at `decimals` places, as drawSharedRound rounds it.
PrPdfValue number(double value, uint32_t decimals = 4) {
    return prPdfValueFromNumber(drawSharedRound(value, decimals));
}

// Returns an array of numbers, each at four places.
PrPdfValue numbers(PrPdfBuilder* values, Span<const double> items) {
    prPdfBuilderBeginArray(values);
    for (double item : items)
        prPdfBuilderAdd(values, number(item));
    return prPdfBuilderEnd(values);
}

// Returns a rect as an array of its left, top, right and bottom.
PrPdfValue rect(PrPdfBuilder* values, PrRect r) {
    const double sides[4] = {double(r.left), double(r.top), double(r.right), double(r.bottom)};
    return numbers(values, sides);
}

// The most bytes of a resource's name: a letter and the digits of its index.
constexpr uint32_t kResourceNameMaxBytes = 1 + kPrU64TextMaxBytes;

// Returns the name in the shared resources of resource `index` of the kind that `prefix` names: F for a font, I for an
// image, X for a form, G for a graphics state and P for a pattern.
PrStringView resourceName(char (&buffer)[kResourceNameMaxBytes], char prefix, uint32_t index) {
    buffer[0] = prefix;
    return PrStringView{buffer, 1 + prU64Format(index, buffer + 1, 10)};
}

// Writes the dictionary that the builder has open as object `object`, and clears the builder.
void writeDictionary(PdfWriter& p, PrPdfReference object) {
    PrPdfValue value = prPdfBuilderEnd(p.values);
    prPdfWriterWriteObject(p.file, object, &value);
    prPdfBuilderClear(p.values);
}

// Writes a stream of `data` with the entries of the dictionary that the builder has open, compressed if the writer has
// a codec, as object `object`, and clears the builder.
void writeStream(PdfWriter& p, PrPdfReference object, PrByteView data) {
    PrPdfValue dictionary = prPdfBuilderEnd(p.values);
    prPdfWriterWriteStream(p.file, object, &dictionary, data);
    prPdfBuilderClear(p.values);
}

// Adds the page's box `key`, `box` in px from the page's top left, to the page's dictionary in default user space (ISO
// 32000-2, 14.11.2), unless the box is empty or is the media box, which a missing box defaults to.
void addBox(PdfWriter& p, PrStringView key, const WrittenPage& page, PrRect box) {
    if (box.right <= box.left || box.bottom <= box.top)
        return;
    if (box.left == 0 && box.top == 0 && box.right == page.extent.x && box.bottom == page.extent.y)
        return;
    double height = double(page.extent.y);
    const double corners[4] = {
        double(box.left) * kPointsPerPx, (height - double(box.bottom)) * kPointsPerPx,
        double(box.right) * kPointsPerPx, (height - double(box.top)) * kPointsPerPx,
    };
    prPdfBuilderAddEntry(p.values, key, numbers(p.values, corners));
}

// Returns a rect of page px in the page's default space, in points with y up.
PrRect pageRect(const WrittenPage& page, PrRect r) {
    double height = double(page.extent.y);
    return PrRect{
        float(double(r.left) * kPointsPerPx), float((height - double(r.bottom)) * kPointsPerPx),
        float(double(r.right) * kPointsPerPx), float((height - double(r.top)) * kPointsPerPx),
    };
}

// ---------------------------------------------------------------------------------------------------------------------
// Content

// Appends a number operand at `decimals` places, as drawSharedRound rounds it.
void operand(PrTextBuffer& out, double value, uint32_t decimals = 4) {
    prPdfContentWriteNumber(&out, drawSharedRound(value, decimals));
}

void operation(PrTextBuffer& out, PrPdfOperator op) {
    prPdfContentWriteOperator(&out, op);
}

// Appends the name of a resource, as resourceName names it.
void resource(PrTextBuffer& out, char prefix, uint32_t index) {
    char buffer[kResourceNameMaxBytes];
    prPdfContentWriteName(&out, resourceName(buffer, prefix, index));
}

// Appends a matrix's six entries as operands.
void matrix(PrTextBuffer& out, PrAffine2 t) {
    const float values[6] = {t.a, t.b, t.c, t.d, t.e, t.f};
    for (float value : values)
        operand(out, double(value));
}

PdfContentStream& current(PdfWriter& p) {
    return p.streams.data[p.streamDepth - 1];
}

// The current stream's content, after the text object that it has open, for an operator that a text object may not hold
// (ISO 32000-2, 8.2, figure 9).
PrTextBuffer& content(PdfWriter& p) {
    PdfContentStream& s = current(p);
    if (s.text) {
        operation(s.content, PrPdfOperator_ET);
        s.text = false;
    }
    return s.content;
}

// Closes the stream's artifact sequence, if it has one open.
void endArtifact(PdfWriter& p) {
    PdfContentStream& s = current(p);
    if (!s.artifact)
        return;
    operation(content(p), PrPdfOperator_EMC);
    s.artifact = false;
}

// Saves or restores the graphics state, with the parameters that the writer tracks.
void save(PdfWriter& p) {
    endArtifact(p);
    operation(content(p), PrPdfOperator_q);
    PdfContentStream& s = current(p);
    s.saved.push(s.state);
}

void restore(PdfWriter& p) {
    endArtifact(p);
    operation(content(p), PrPdfOperator_Q);
    PdfContentStream& s = current(p);
    s.state = s.saved.last();
    s.saved.pop();
}

// Appends a path's segments, mapped by `transform`.
void pathOps(PrTextBuffer& out, const PrPath* path, PrAffine2 transform) {
    const PrPathVerb* verbs = prPathVerbs(path);
    const PrVec2* points = prPathPoints(path);
    uint32_t at = 0;
    PrVec2 last{0, 0};
    auto point = [&]() {
        PrVec2 q = prAffine2MapPoint(transform, points[at++]);
        operand(out, double(q.x));
        operand(out, double(q.y));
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
                            operand(out, double(v));
                        operation(out, PrPdfOperator_re);
                        at += 4;
                        last = c[0];
                        i += 4;
                        break;
                    }
                }
                last = point();
                operation(out, PrPdfOperator_m);
                break;
            case PrPathVerb_Line:
                last = point();
                operation(out, PrPdfOperator_l);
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
                    operand(out, double(v.x));
                    operand(out, double(v.y));
                }
                operation(out, PrPdfOperator_c);
                last = e;
                break;
            }
            case PrPathVerb_Cubic:
                point();
                point();
                last = point();
                operation(out, PrPdfOperator_c);
                break;
            default:
                operation(out, PrPdfOperator_h);
                break;
        }
    }
}

bool tagged(const PdfWriter& p) {
    return p.semantics != nullptr;
}

// Returns true if the document conforms to PDF/UA-2 (ISO 14289-2), which the writer claims for it. The writer makes
// tagged output conform where it can. What only the document's producer knows it cannot make up, so it claims
// conformance only if the document gives it: a title (8.11.1), a language (8.4.4), and alternate text for every figure
// and formula and at most one caption at the start or the end of every table (planNode). A document without them is
// tagged all the same.
bool universallyAccessible(const PdfWriter& p) {
    return tagged(p) && p.accessible && p.document.title.size != 0 && p.document.language.size != 0;
}

// Returns true if the content written now belongs to a mark that the structure names.
bool inTaggedMark(const PdfWriter& p) {
    for (uint32_t i = p.openMarks.count; i-- > 0;) {
        if (p.openMarks.data[i].mark != kHashMissing)
            return true;
    }
    return false;
}

// Brackets an operation that paints: as an artifact if it belongs to no tagged mark of a tagged document. The
// artifact's sequence stays open for the artifacts that follow it, and closes before q and Q, so an operation that
// saves the graphics state brackets what it paints after it saves.
void beginPainting(PdfWriter& p) {
    if (!tagged(p) || inTaggedMark(p) || current(p).artifact)
        return;
    PrTextBuffer& out = content(p);
    prPdfContentWriteName(&out, "Artifact");
    operation(out, PrPdfOperator_BMC);
    current(p).artifact = true;
}

constexpr PrStringView kBlendModes[PrDrawBlendMode_Count] = {
    "Normal", "Multiply", "Screen", "Overlay", "Darken", "Lighten", "ColorDodge", "ColorBurn", "HardLight",
    "SoftLight", "Difference", "Exclusion", "", "Hue", "Saturation", "Color", "Luminosity",
};

// Selects the graphics state of the alphas and the blend mode, unless the stream has it selected. A text object may
// hold the operator, so the stream's text object stays open.
void state(PdfWriter& p, float fill, float stroke, PrDrawBlendMode blendMode) {
    fill = prF32Clamp(fill, 0, 1);
    stroke = prF32Clamp(stroke, 0, 1);
    PdfGraphicsState& tracked = current(p).state;
    bool initial = fill == 1 && stroke == 1 && blendMode == PrDrawBlendMode_Normal;
    if (initial && tracked.extGState == kHashMissing)
        return;
    if (tracked.extGState != kHashMissing) {
        const PdfState& s = p.states.data[tracked.extGState];
        if (s.fill == fill && s.stroke == stroke && s.blendMode == blendMode)
            return;
    }
    uint32_t found = kHashMissing;
    for (uint32_t i = 0; i < p.states.count && found == kHashMissing; ++i) {
        const PdfState& s = p.states.data[i];
        if (s.fill == fill && s.stroke == stroke && s.blendMode == blendMode)
            found = i;
    }
    if (found == kHashMissing) {
        found = p.states.count;
        PrPdfReference object = prPdfWriterReserve(p.file);
        p.states.push(PdfState{fill, stroke, blendMode, object});
        PrPdfBuilder* values = p.values;
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("ExtGState"));
        prPdfBuilderAddEntry(values, "ca", number(double(fill)));
        prPdfBuilderAddEntry(values, "CA", number(double(stroke)));
        if (blendMode != PrDrawBlendMode_Normal)
            prPdfBuilderAddEntry(values, "BM", prPdfValueFromName(kBlendModes[blendMode]));
        writeDictionary(p, object);
    }
    PrTextBuffer& out = current(p).content;
    resource(out, 'G', found);
    operation(out, PrPdfOperator_gs);
    current(p).state.extGState = initial ? kHashMissing : found;
}

// Returns the color's red, green and blue as an array.
PrPdfValue rgb(PrPdfBuilder* values, const PrColor& color) {
    const double components[3] = {double(color.r), double(color.g), double(color.b)};
    return numbers(values, components);
}

// Returns a linear piece of a gradient's function, from `a` to `b` (ISO 32000-2, 7.10.3).
PrPdfValue gradientPiece(PrPdfBuilder* values, const PrColor& a, const PrColor& b) {
    static const double kDomain[2] = {0, 1};
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "FunctionType", prPdfValueFromInteger(2));
    prPdfBuilderAddEntry(values, "Domain", numbers(values, kDomain));
    prPdfBuilderAddEntry(values, "N", prPdfValueFromInteger(1));
    prPdfBuilderAddEntry(values, "C0", rgb(values, a));
    prPdfBuilderAddEntry(values, "C1", rgb(values, b));
    return prPdfBuilderEnd(values);
}

// Returns the function of a gradient's stops: a stitching function of linear pieces (ISO 32000-2, 7.10.4).
PrPdfValue gradientFunction(PrPdfBuilder* values, const RawArray<DrawSharedStop>& stops) {
    if (stops.count == 1)
        return gradientPiece(values, stops.data[0].color, stops.data[0].color);
    if (stops.count == 2 && stops.data[0].offset == 0 && stops.data[1].offset == 1)
        return gradientPiece(values, stops.data[0].color, stops.data[1].color);
    // The pieces run between consecutive stops, from 0 to 1, with the end colors held before the first stop and after
    // the last.
    RawArray<DrawSharedStop> all;
    if (stops.data[0].offset > 0)
        all.push(DrawSharedStop{0, stops.data[0].color});
    all.append(stops.data, stops.count);
    if (stops.last().offset < 1)
        all.push(DrawSharedStop{1, stops.last().color});
    static const double kDomain[2] = {0, 1};
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "FunctionType", prPdfValueFromInteger(3));
    prPdfBuilderAddEntry(values, "Domain", numbers(values, kDomain));
    prPdfBuilderBeginArray(values);
    for (uint32_t i = 0; i + 1 < all.count; ++i)
        prPdfBuilderAdd(values, gradientPiece(values, all.data[i].color, all.data[i + 1].color));
    prPdfBuilderAddEntry(values, "Functions", prPdfBuilderEnd(values));
    prPdfBuilderBeginArray(values);
    for (uint32_t i = 1; i + 1 < all.count; ++i)
        prPdfBuilderAdd(values, number(double(all.data[i].offset)));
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

// Defines a shading pattern of the gradient of `paint`, whose geometry `toPattern` maps into the pattern space of the
// current stream, and returns its index. Returns the constant alpha of the gradient's colors through `alpha`.
uint32_t definePattern(PdfWriter& p, const DrawSharedPaint& paint, PrAffine2 toPattern, float* alpha) {
    const PrDrawBrush* brush = paint.brush;
    drawSharedGradientStops(brush, paint.color, p.stops);
    *alpha = p.stops.count != 0 ? p.stops.data[0].color.a : 1;
    PrPdfReference object = prPdfWriterReserve(p.file);
    uint32_t index = p.patterns.count;
    p.patterns.push(object);
    PrPdfBuilder* values = p.values;
    PrAffine2 t = prAffine2Concat(paint.brushToUser, toPattern);
    const double entries[6] = {double(t.a), double(t.b), double(t.c), double(t.d), double(t.e), double(t.f)};
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("Pattern"));
    prPdfBuilderAddEntry(values, "PatternType", prPdfValueFromInteger(2));
    prPdfBuilderAddEntry(values, "Matrix", numbers(values, entries));
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "ColorSpace", prPdfValueFromName("DeviceRGB"));
    if (brush->kind == PrDrawBrushKind_Linear) {
        const PrDrawLinearGradient& l = brush->linear;
        const double coords[4] = {double(l.start.x), double(l.start.y), double(l.end.x), double(l.end.y)};
        prPdfBuilderAddEntry(values, "ShadingType", prPdfValueFromInteger(2));
        prPdfBuilderAddEntry(values, "Coords", numbers(values, coords));
    } else {
        const PrDrawRadialGradient& r = brush->radial;
        const double coords[6] = {
            double(r.start.x), double(r.start.y), double(r.startRadius), double(r.end.x), double(r.end.y),
            double(r.endRadius),
        };
        prPdfBuilderAddEntry(values, "ShadingType", prPdfValueFromInteger(3));
        prPdfBuilderAddEntry(values, "Coords", numbers(values, coords));
    }
    prPdfBuilderAddEntry(values, "Function", gradientFunction(values, p.stops));
    bool extend = brush->extend == PrDrawExtend_Pad;
    prPdfBuilderBeginArray(values);
    prPdfBuilderAdd(values, prPdfValueFromBoolean(extend));
    prPdfBuilderAdd(values, prPdfValueFromBoolean(extend));
    prPdfBuilderAddEntry(values, "Extend", prPdfBuilderEnd(values));
    prPdfBuilderAddEntry(values, "Shading", prPdfBuilderEnd(values));
    writeDictionary(p, object);
    return index;
}

// The transform from the current stream's space to its pattern space: the page's default space for a page's stream, and
// the form's own space for a form, whose space is the page's in px.
PrAffine2 toPatternSpace(const PdfWriter& p) {
    if (p.streams.data[p.streamDepth - 1].form)
        return prAffine2Identity();
    double height = double(p.pages.last().extent.y);
    return PrAffine2{float(kPointsPerPx), 0, 0, -float(kPointsPerPx), 0, float(height * kPointsPerPx)};
}

// Selects the paint as the fill or the stroke color, unless the stream has it selected, and returns its alpha. A text
// object may hold the operators, so the stream's text object stays open.
float selectPaint(PdfWriter& p, const DrawSharedPaint& paint, PrAffine2 transform, bool stroke) {
    PdfContentStream& s = current(p);
    PrTextBuffer& out = s.content;
    if (paint.brush != nullptr) {
        float alpha = 1;
        uint32_t pattern = definePattern(p, paint, prAffine2Concat(transform, toPatternSpace(p)), &alpha);
        prPdfContentWriteName(&out, "Pattern");
        operation(out, stroke ? PrPdfOperator_CS : PrPdfOperator_cs);
        resource(out, 'P', pattern);
        operation(out, stroke ? PrPdfOperator_SCN : PrPdfOperator_scn);
        if (!stroke)
            s.state.fillKnown = false;
        return alpha;
    }
    PrColor c = drawSharedClamp(paint.color);
    if (!stroke) {
        const PrColor& known = s.state.fill;
        if (s.state.fillKnown && known.r == c.r && known.g == c.g && known.b == c.b)
            return c.a;
        s.state.fill = c;
        s.state.fillKnown = true;
    }
    operand(out, double(c.r));
    operand(out, double(c.g));
    operand(out, double(c.b));
    operation(out, stroke ? PrPdfOperator_RG : PrPdfOperator_rg);
    return c.a;
}

void strokeState(PdfWriter& p, PrTextBuffer& out, const PrDrawStroke* stroke) {
    const PrPathStroke& s = stroke->shape;
    operand(out, double(s.width));
    operation(out, PrPdfOperator_w);
    uint32_t cap = s.startCap == PrPathCap_Round ? 1 : s.startCap == PrPathCap_Square ? 2 : 0;
    operand(out, cap);
    operation(out, PrPdfOperator_J);
    uint32_t join = s.join == PrPathJoin_Round ? 1 : s.join == PrPathJoin_Bevel ? 2 : 0;
    operand(out, join);
    operation(out, PrPdfOperator_j);
    operand(out, double(prF32Max(s.miterLimit, 1)));
    operation(out, PrPdfOperator_M);
    if (s.dashes != nullptr && s.dashCount != 0) {
        PrPdfBuilder* values = p.values;
        prPdfBuilderBeginArray(values);
        for (uint32_t i = 0; i < s.dashCount; ++i)
            prPdfBuilderAdd(values, number(double(prF32Max(s.dashes[i], 0))));
        PrPdfValue dashes = prPdfBuilderEnd(values);
        prPdfContentWriteValue(&out, &dashes);
        prPdfBuilderClear(values);
        operand(out, double(s.dashOffset));
        operation(out, PrPdfOperator_d);
    }
}

bool pdfGradient(void* PR_NULLABLE context, const PrDrawBrush* brush) {
    (void)context;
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

bool pdfBlendMode(void* PR_NULLABLE context, PrDrawBlendMode blendMode) {
    (void)context;
    return blendMode != PrDrawBlendMode_HardMix;
}

void pdfFill(void* PR_NULLABLE context, const PrPath* path, PrPathFillRule rule, PrAffine2 transform,
        const DrawSharedPaint* paint) {
    PdfWriter& p = *static_cast<PdfWriter*>(context);
    beginPainting(p);
    content(p);
    float alpha = selectPaint(p, *paint, transform, false);
    state(p, alpha, 1, paint->blendMode);
    pathOps(content(p), path, transform);
    operation(content(p), rule == PrPathFillRule_EvenOdd ? PrPdfOperator_fStar : PrPdfOperator_f);
}

void pdfStroke(void* PR_NULLABLE context, const PrPath* path, const PrDrawStroke* stroke, PrAffine2 transform,
        const DrawSharedPaint* paint) {
    PdfWriter& p = *static_cast<PdfWriter*>(context);
    save(p);
    beginPainting(p);
    matrix(content(p), transform);
    operation(content(p), PrPdfOperator_cm);
    float alpha = selectPaint(p, *paint, transform, true);
    state(p, 1, alpha, paint->blendMode);
    strokeState(p, content(p), stroke);
    pathOps(content(p), path, prAffine2Identity());
    operation(content(p), PrPdfOperator_S);
    restore(p);
}

// Returns the index of the image's object, which is written the first time that the image is drawn.
uint32_t imageObject(PdfWriter& p, const DrawSharedImage& image) {
    const DrawSharedImageKey& key = image.key;
    uint32_t hash = drawSharedImageKeyHash(key);
    uint32_t found = kHashMissing;
    if (key.texture.id != 0) {
        found = p.imageIndex.find(hash, [&](uint32_t at) {
            return drawSharedImageKeyEquals(p.images.data[at].key, key);
        });
    }
    if (found != kHashMissing)
        return found;
    found = p.images.count;
    PrUVec2 extent = image.pixels.extent;
    RawArray<uint8_t> rgba;
    bool translucent = drawSharedImageRgba8(image, rgba);
    uint32_t pixels = extent.x * extent.y;
    RawArray<uint8_t> rgb;
    rgb.resize(pixels * 3);
    p.alpha.resize(pixels);
    for (uint32_t i = 0; i < pixels; ++i) {
        rgb.data[i * 3] = rgba.data[i * 4];
        rgb.data[i * 3 + 1] = rgba.data[i * 4 + 1];
        rgb.data[i * 3 + 2] = rgba.data[i * 4 + 2];
        p.alpha.data[i] = rgba.data[i * 4 + 3];
    }
    rgba.reset();
    PrPdfBuilder* values = p.values;
    PrPdfReference mask = kNoObject;
    if (translucent) {
        mask = prPdfWriterReserve(p.file);
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("XObject"));
        prPdfBuilderAddEntry(values, "Subtype", prPdfValueFromName("Image"));
        prPdfBuilderAddEntry(values, "ColorSpace", prPdfValueFromName("DeviceGray"));
        prPdfBuilderAddEntry(values, "BitsPerComponent", prPdfValueFromInteger(8));
        prPdfBuilderAddEntry(values, "Width", prPdfValueFromInteger(extent.x));
        prPdfBuilderAddEntry(values, "Height", prPdfValueFromInteger(extent.y));
        writeStream(p, mask, PrByteView{p.alpha.data, pixels});
    }
    PrPdfReference object = prPdfWriterReserve(p.file);
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("XObject"));
    prPdfBuilderAddEntry(values, "Subtype", prPdfValueFromName("Image"));
    prPdfBuilderAddEntry(values, "ColorSpace", prPdfValueFromName("DeviceRGB"));
    prPdfBuilderAddEntry(values, "BitsPerComponent", prPdfValueFromInteger(8));
    // A reader smooths an image that it scales up, which PDF/A leaves to the reader instead (ISO 19005-4, 6.2.7.1).
    if (!p.options.archival)
        prPdfBuilderAddEntry(values, "Interpolate", prPdfValueFromBoolean(true));
    prPdfBuilderAddEntry(values, "Width", prPdfValueFromInteger(extent.x));
    prPdfBuilderAddEntry(values, "Height", prPdfValueFromInteger(extent.y));
    if (translucent)
        prPdfBuilderAddEntry(values, "SMask", prPdfValueFromReference(mask));
    writeStream(p, object, PrByteView{rgb.data, pixels * 3});
    rgb.reset();
    p.images.push(PdfImage{.key = key, .object = object});
    if (key.texture.id != 0)
        p.imageIndex.insert(hash, found);
    return found;
}

void pdfImage(void* PR_NULLABLE context, const DrawSharedImage& image, PrRect source, PrRect destination,
        PrAffine2 transform, float opacity) {
    PdfWriter& p = *static_cast<PdfWriter*>(context);
    uint32_t index = imageObject(p, image);
    PrUVec2 extent = image.pixels.extent;
    float sx = (destination.right - destination.left) / (source.right - source.left);
    float sy = (destination.bottom - destination.top) / (source.bottom - source.top);
    if (!prF32IsFinite(sx) || !prF32IsFinite(sy))
        return;
    save(p);
    beginPainting(p);
    PrTextBuffer& out = content(p);
    matrix(out, transform);
    operation(out, PrPdfOperator_cm);
    state(p, opacity, 1, PrDrawBlendMode_Normal);
    // The source is cut from the image by a clip to the destination, and the whole image is scaled so that the source
    // lands on it. An image fills the unit square from its bottom row up, so its rows are flipped to run down.
    operand(out, double(destination.left));
    operand(out, double(destination.top));
    operand(out, double(destination.right - destination.left));
    operand(out, double(destination.bottom - destination.top));
    operation(out, PrPdfOperator_re);
    operation(out, PrPdfOperator_W);
    operation(out, PrPdfOperator_n);
    float width = float(extent.x) * sx;
    float height = float(extent.y) * sy;
    float left = destination.left - source.left * sx;
    float top = destination.top - source.top * sy;
    matrix(out, PrAffine2{width, 0, 0, -height, left, top + height});
    operation(out, PrPdfOperator_cm);
    resource(out, 'I', index);
    operation(out, PrPdfOperator_Do);
    restore(p);
}

// ---------------------------------------------------------------------------------------------------------------------
// Text

PdfFont& fontOf(PdfWriter& p, const PrFont* font) {
    uint64_t id = prFontId(font);
    uint32_t found = p.fontIndex.find(id, [&](uint32_t at) { return prFontId(p.fonts.data[at].font); });
    if (found == kHashMissing) {
        found = p.fonts.count;
        PdfFont& made = p.fonts.emplace();
        made = PdfFont{};
        prFontRetain(font);
        made.font = font;
        made.format = prFontSubsetFormat(font);
        made.object = made.format != PrFontSubsetFormat_None ? prPdfWriterReserve(p.file) : kNoObject;
        uint32_t count = prFontGlyphCount(font);
        made.used.resizeZeroed(count);
        made.widths.resizeZeroed(count);
        made.unicodeStart.resizeZeroed(count);
        made.unicodeSize.resizeZeroed(count);
        made.clusterStart.resizeZeroed(count);
        made.clusterSize.resizeZeroed(count);
        prTextBufferAppendChar(&made.unicode, 0);
        p.fontIndex.insert(id, found);
    }
    return p.fonts.data[found];
}

// Finds the characters of each of the run's glyphs: from its cluster up to the next greater cluster of the run, or to
// the end of the run's text. Glyphs of one cluster share its characters, which the first of them in the run carries,
// and the others have none. Writes where each glyph's characters start in the run's text to `p.glyphStarts`, their size
// to `p.glyphSizes`, and the size of its cluster's characters, which start at its cluster, to `p.clusterSizes`, by
// glyph. A run whose clusters are in the order of its text takes linear time, and any other run takes the time of
// sorting its clusters.
void glyphTexts(PdfWriter& p, const PrFontGlyphRun* run) {
    uint32_t count = run->glyphCount;
    uint32_t size = uint32_t(run->text.size);
    const uint32_t* clusters = run->clusters;
    p.glyphStarts.resize(count);
    p.glyphSizes.resize(count);
    p.clusterSizes.resize(count);
    bool ordered = true;
    for (uint32_t i = 1; i < count && ordered; ++i)
        ordered = clusters[i] >= clusters[i - 1];
    auto set = [&](uint32_t glyph, uint32_t start, uint32_t end, uint32_t clusterEnd) {
        bool valid = start < end && end <= size;
        p.glyphStarts.data[glyph] = valid ? start : 0;
        p.glyphSizes.data[glyph] = valid ? end - start : 0;
        p.clusterSizes.data[glyph] = start < clusterEnd && clusterEnd <= size ? clusterEnd - start : 0;
    };
    if (ordered) {
        uint32_t end = size;
        for (uint32_t i = count; i-- > 0;) {
            if (i + 1 < count && clusters[i + 1] != clusters[i])
                end = clusters[i + 1];
            bool first = i == 0 || clusters[i - 1] != clusters[i];
            set(i, clusters[i], first ? end : clusters[i], end);
        }
        return;
    }
    // The glyphs by cluster, and by their order in the run within a cluster.
    p.clusterOrder.resize(count);
    for (uint32_t i = 0; i < count; ++i)
        p.clusterOrder.data[i] = uint64_t(clusters[i]) << 32 | i;
    sortItems(p.clusterOrder.span(), [](uint64_t a, uint64_t b) { return a < b; });
    for (uint32_t at = 0; at < count;) {
        uint32_t cluster = uint32_t(p.clusterOrder.data[at] >> 32);
        uint32_t past = at + 1;
        while (past < count && uint32_t(p.clusterOrder.data[past] >> 32) == cluster)
            ++past;
        uint32_t end = past < count ? uint32_t(p.clusterOrder.data[past] >> 32) : size;
        for (uint32_t k = at; k < past; ++k)
            set(uint32_t(p.clusterOrder.data[k]), cluster, k == at ? end : cluster, end);
        at = past;
    }
}

// The advance of a glyph in the font's file, in thousandths of an em before size-adjust, as the font's widths (W) give
// it.
double glyphWidth(const PrFont* font, uint16_t glyph) {
    float adjust = prFontSizeAdjust(font);
    return drawSharedRound(double(prFontGlyphAdvance(font, glyph, 0) / adjust * 1000), 2);
}

// The glyph that a font shows for characters that it has no glyph for, .notdef. No text of a PDF/A-4 or PDF/UA-2
// document may refer to it (ISO 19005-4, 6.2.10.9; ISO 14289-2, 8.4.5.9), so the writer draws its outline in every
// document.
constexpr uint16_t kNotdef = 0;

// Returns how many of the run's glyphs are .notdef.
uint32_t notdefCount(const PrFontGlyphRun* run) {
    uint32_t count = 0;
    for (uint32_t i = 0; i < run->glyphCount; ++i)
        count += run->glyphs[i].id == kNotdef ? 1 : 0;
    return count;
}

// Marks the run's glyphs as used, and records their characters in the font's map back to characters, each glyph's first
// characters winning. Returns true if the map gives the run's text back, so that the run needs no replacement text. A
// glyph that shows no characters of its own, as the second glyph of a cluster does, reads back only through replacement
// text, since the map gives every glyph characters (completeMap), and so does .notdef, which is drawn as an outline.
bool mapText(PdfWriter& p, PdfFont& font, const PrFontGlyphRun* run) {
    bool hasText = run->clusters != nullptr && run->text.size != 0;
    if (hasText)
        glyphTexts(p, run);
    bool same = hasText;
    uint32_t previous = 0;
    for (uint32_t i = 0; i < run->glyphCount; ++i) {
        uint16_t glyph = run->glyphs[i].id;
        if (glyph == kNotdef) {
            same = false;
            continue;
        }
        if (glyph >= font.used.count)
            continue;
        if (font.used.data[glyph] == 0) {
            font.used.data[glyph] = 1;
            font.widths.data[glyph] = glyphWidth(font.font, glyph);
        }
        PrStringView text{};
        if (hasText) {
            text = PrStringView{run->text.data + p.glyphStarts.data[i], p.glyphSizes.data[i]};
            // A run whose clusters fall in the order of its text reads back in that order.
            if (i != 0 && run->clusters[i] < previous)
                same = false;
            previous = run->clusters[i];
            uint32_t cluster = p.clusterSizes.data[i];
            if (text.size == 0) {
                same = false;
                if (font.clusterStart.data[glyph] == 0 && cluster != 0) {
                    font.clusterStart.data[glyph] = font.unicode.size;
                    font.clusterSize.data[glyph] = cluster;
                    prTextBufferAppend(&font.unicode, PrStringView{run->text.data + run->clusters[i], cluster});
                }
            }
        }
        if (font.unicodeStart.data[glyph] == 0) {
            if (text.size != 0) {
                font.unicodeStart.data[glyph] = font.unicode.size;
                font.unicodeSize.data[glyph] = uint32_t(text.size);
                prTextBufferAppend(&font.unicode, PrStringView{text.data, uint32_t(text.size)});
            }
            continue;
        }
        PrStringView mapped{font.unicode.data + font.unicodeStart.data[glyph], font.unicodeSize.data[glyph]};
        if (!(mapped == text))
            same = false;
    }
    return same;
}

// Opens a span whose replacement text is `text` (ISO 32000-2, 14.9.4).
void beginActualText(PdfWriter& p, PrStringView text) {
    PrTextBuffer& out = content(p);
    PrPdfBuilder* values = p.values;
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "ActualText", prPdfBuilderEncodeText(values, text));
    PrPdfValue properties = prPdfBuilderEnd(values);
    prPdfContentWriteName(&out, "Span");
    prPdfContentWriteValue(&out, &properties);
    prPdfBuilderClear(values);
    operation(out, PrPdfOperator_BDC);
}

// Draws the run's glyphs as filled or stroked outlines, in a graphics state that the caller has saved.
void glyphOutlines(PdfWriter& p, const PrFontGlyphRun* run, PrAffine2 transform, const PrDrawStroke* PR_NULLABLE stroke,
        const DrawSharedPaint* paint) {
    PrTextBuffer& out = content(p);
    matrix(out, transform);
    operation(out, PrPdfOperator_cm);
    float alpha = selectPaint(p, *paint, transform, stroke != nullptr);
    if (stroke != nullptr) {
        state(p, 1, alpha, paint->blendMode);
        strokeState(p, content(p), stroke);
    } else {
        state(p, alpha, 1, paint->blendMode);
    }
    for (uint32_t i = 0; i < run->glyphCount; ++i) {
        prPathClear(p.path);
        if (!prDrawGlyphPath(run, i, nullptr, p.path))
            continue;
        pathOps(content(p), p.path, prAffine2Identity());
        operation(content(p), stroke != nullptr ? PrPdfOperator_S : PrPdfOperator_f);
    }
}

// Draws the outlines of the run's .notdef glyphs, which showGlyphs leaves out, with the run's transform `toStream`, in
// the paint and the graphics state that the stream has selected for the run's text. `paint` is the operator that fills
// or strokes a path.
void notdefOutlines(PdfWriter& p, const PrFontGlyphRun* run, PrAffine2 toStream, PrPdfOperator paint) {
    for (uint32_t i = 0; i < run->glyphCount; ++i) {
        prPathClear(p.path);
        if (run->glyphs[i].id != kNotdef || !prDrawGlyphPath(run, i, nullptr, p.path))
            continue;
        pathOps(content(p), p.path, toStream);
        operation(content(p), paint);
    }
}

// Returns the matrix with each of its entries as `matrix` writes it.
PrAffine2 writtenMatrix(PrAffine2 t) {
    return PrAffine2{
        float(drawSharedRound(double(t.a), 4)), float(drawSharedRound(double(t.b), 4)),
        float(drawSharedRound(double(t.c), 4)), float(drawSharedRound(double(t.d), 4)),
        float(drawSharedRound(double(t.e), 4)), float(drawSharedRound(double(t.f), 4)),
    };
}

// Returns true if the text matrix `next`, as written, has the linear part of the stream's text line matrix, and that
// part can be inverted, so that a move by Td from the line reaches the origin of `next`.
bool continuesLine(const PdfContentStream& s, PrAffine2 next) {
    PrAffine2 written = writtenMatrix(next);
    const PrAffine2& line = s.line;
    double det = double(line.a) * double(line.d) - double(line.b) * double(line.c);
    return written.a == line.a && written.b == line.b && written.c == line.c && written.d == line.d && det != 0 &&
        prF64IsFinite(det);
}

// Returns the point (x, y) of the stream's space in the space of its text line, which the text line matrix maps to the
// stream's space. The line's linear part must be invertible.
PrDVec2 onLine(const PdfContentStream& s, double x, double y) {
    const PrAffine2& l = s.line;
    double dx = x - double(l.e);
    double dy = y - double(l.f);
    double det = double(l.a) * double(l.d) - double(l.b) * double(l.c);
    return PrDVec2{(dx * double(l.d) - dy * double(l.c)) / det, (dy * double(l.a) - dx * double(l.b)) / det};
}

// Starts a text line at the origin of the text matrix `next`: by Td from the line before if `next` continues it, and by
// Tm otherwise. The stream must have a text object open.
void moveLine(PdfContentStream& s, PrAffine2 next) {
    PrTextBuffer& out = s.content;
    if (!continuesLine(s, next)) {
        s.line = writtenMatrix(next);
        matrix(out, s.line);
        operation(out, PrPdfOperator_Tm);
        return;
    }
    PrDVec2 t = onLine(s, double(next.e), double(next.f));
    double tx = drawSharedRound(t.x, 4);
    double ty = drawSharedRound(t.y, 4);
    operand(out, tx);
    operand(out, ty);
    operation(out, PrPdfOperator_Td);
    PrAffine2& l = s.line;
    l.e = float(double(l.e) + tx * double(l.a) + ty * double(l.c));
    l.f = float(double(l.f) + tx * double(l.b) + ty * double(l.d));
}

// How far, in the space of a text line, a glyph may lie off the line before it starts a line of its own.
constexpr double kLineTolerance = 1e-3;

// Returns the character spacing (Tc) of the glyphs of the run from `first` that lie on the stream's text line, at the
// font size `size`: the most common gap, in the line's space, between where a glyph lies and where the width of the
// glyph before it leaves the text position, if at least half of the gaps and at least two have it. Letter spacing
// places glyphs so, and a reader that extracts the text counts character spacing as part of each glyph, not as a space
// between words.
double charSpacingOf(PdfWriter& p, const PdfFont& font, const PrFontGlyphRun* run, PrAffine2 toStream,
        uint32_t first, double size) {
    const PdfContentStream& s = current(p);
    p.gaps.clear();
    PrVec2 start = prAffine2MapPoint(toStream, run->glyphs[first].position);
    PrDVec2 before = onLine(s, double(start.x), double(start.y));
    bool spaced = false;
    for (uint32_t i = first + 1; i < run->glyphCount; ++i) {
        PrVec2 origin = prAffine2MapPoint(toStream, run->glyphs[i].position);
        PrDVec2 at = onLine(s, double(origin.x), double(origin.y));
        if (!(prF64Abs(at.y) <= kLineTolerance))
            break;
        uint16_t glyph = run->glyphs[i - 1].id;
        double width = glyph < font.used.count ? font.widths.data[glyph] : 1000;
        double gap = (at.x - before.x - width * size / 1000) * 1000 / size;
        if (prF64IsFinite(gap)) {
            p.gaps.push(int64_t(drawSharedRound(gap, 0)));
            spaced = spaced || p.gaps.last() != 0;
        }
        before = at;
    }
    if (!spaced)
        return 0;
    sortItems(p.gaps.span(), [](int64_t a, int64_t b) { return a < b; });
    int64_t common = 0;
    uint32_t most = 0;
    for (uint32_t i = 0; i < p.gaps.count;) {
        uint32_t end = i + 1;
        while (end < p.gaps.count && p.gaps.data[end] == p.gaps.data[i])
            ++end;
        if (end - i > most) {
            most = end - i;
            common = p.gaps.data[i];
        }
        i = end;
    }
    if (most < 2 || most * 2 < p.gaps.count)
        return 0;
    return drawSharedRound(double(common) * size / 1000, 4);
}

// Adds the glyphs gathered in `p.shown` to the open TJ array as a hexadecimal string, if there are any.
void addShown(PdfWriter& p) {
    if (p.shown.count == 0)
        return;
    PrPdfValue string = prPdfBuilderCopyString(p.values, PrByteView{p.shown.data, p.shown.count});
    string.flags = PrPdfValueFlag_Hex;
    prPdfBuilderAdd(p.values, string);
    p.shown.clear();
}

// Shows the run's glyphs in the stream's text object, opening one if it has none, in the document's font `fontNumber`
// and the rendering mode `mode`, with the run's transform `toStream`. The glyphs of a line are one TJ array, which
// adjusts the text position only where a glyph's place differs from where the font's width leaves it, and a glyph off
// the line starts another line by Td. The run's .notdef glyphs are left out.
void showGlyphs(PdfWriter& p, PdfFont& font, uint32_t fontNumber, const PrFontGlyphRun* run, PrAffine2 toStream, uint8_t mode) {
    PdfContentStream& s = current(p);
    PrTextBuffer& out = s.content;
    if (!s.text) {
        operation(out, PrPdfOperator_BT);
        s.text = true;
        s.line = prAffine2Identity();
    }
    // The font's size is the run's em, which each glyph's text matrix divides out. A run whose em has no size shows
    // each glyph by a matrix of its own, at a size of one.
    float adjust = prFontSizeAdjust(run->font);
    double wanted = prF64Abs(double(run->size) * double(adjust));
    double size = drawSharedRound(wanted, 4);
    bool sized = prF64IsFinite(wanted) && size > 0;
    if (!sized)
        size = 1;
    if (s.state.font != fontNumber || s.state.fontSize != size) {
        resource(out, 'F', fontNumber);
        operand(out, size);
        operation(out, PrPdfOperator_Tf);
        s.state.font = fontNumber;
        s.state.fontSize = size;
    }
    if (s.state.renderMode != mode) {
        operand(out, double(mode));
        operation(out, PrPdfOperator_Tr);
        s.state.renderMode = mode;
    }
    // A glyph's space has y up, and the run's has y down. Size-adjust scales the outlines that the font's file holds.
    PrAffine2 up{float(double(adjust) / size), 0, 0, float(-double(adjust) / size), 0, 0};
    bool each = run->transforms != nullptr || !sized;
    PrPdfBuilder* values = p.values;
    // The line's TJ array is open in the builder while `array` is true, with the glyphs of its last string in
    // `p.shown`.
    bool array = false;
    double x = 0;                       // the text position along the line, in the line's space
    auto close = [&]() {
        if (!array)
            return;
        addShown(p);
        PrPdfValue shown = prPdfBuilderEnd(values);
        prPdfContentWriteValue(&out, &shown);
        prPdfBuilderClear(values);
        operation(out, PrPdfOperator_TJ);
        array = false;
    };
    // Once the line has the run's linear part, which every glyph of a run without transforms of its own shares, a
    // glyph's origin alone finds its place on the line.
    bool linear = false;
    double spacing = 0;                 // the character spacing, which follows each glyph on the line
    for (uint32_t i = 0; i < run->glyphCount; ++i) {
        uint16_t glyph = run->glyphs[i].id;
        if (glyph == kNotdef)
            continue;
        PrDVec2 at{0, 0};
        bool moved = !linear;
        if (linear) {
            PrVec2 origin = prAffine2MapPoint(toStream, run->glyphs[i].position);
            at = onLine(s, double(origin.x), double(origin.y));
            moved = !(prF64Abs(at.y) <= kLineTolerance);
        }
        if (moved) {
            PrAffine2 m = prAffine2Concat(prAffine2Concat(up, prDrawGlyphTransform(run, i)), toStream);
            close();
            moveLine(s, m);
            x = 0;
            linear = !each && continuesLine(s, m);
            spacing = linear ? charSpacingOf(p, font, run, toStream, i, size) : s.state.charSpacing;
            if (s.state.charSpacing != spacing) {
                operand(out, spacing);
                operation(out, PrPdfOperator_Tc);
                s.state.charSpacing = spacing;
            }
        } else {
            // A number in a TJ array moves the text position back by thousandths of the font's size.
            double adjustment = drawSharedRound((x - at.x) * 1000 / size, 0);
            if (adjustment != 0 && prF64IsFinite(adjustment)) {
                addShown(p);
                prPdfBuilderAdd(values, prPdfValueFromNumber(adjustment));
                x -= adjustment * size / 1000;
            }
        }
        if (!array) {
            prPdfBuilderBeginArray(values);
            array = true;
        }
        p.shown.push(uint8_t(glyph >> 8));
        p.shown.push(uint8_t(glyph));
        // A glyph that the font's widths do not list has the default width, 1000.
        double width = glyph < font.used.count ? font.widths.data[glyph] : 1000;
        x += width * size / 1000 + spacing;
    }
    close();
}

void pdfGlyphs(void* PR_NULLABLE context, const PrFontGlyphRun* run, PrAffine2 transform,
        const PrDrawStroke* PR_NULLABLE stroke, const DrawSharedPaint* paint) {
    PdfWriter& p = *static_cast<PdfWriter*>(context);
    bool replaced = run->text.size != 0;
    // A run that shows nothing else than .notdef has no text to show in its font.
    uint32_t notdefs = notdefCount(run);
    if (notdefs == run->glyphCount || prFontSubsetFormat(run->font) == PrFontSubsetFormat_None) {
        save(p);
        beginPainting(p);
        if (replaced)
            beginActualText(p, run->text);
        glyphOutlines(p, run, transform, stroke, paint);
        if (replaced)
            operation(content(p), PrPdfOperator_EMC);
        restore(p);
        return;
    }
    PdfFont& font = fontOf(p, run->font);
    uint32_t fontNumber = uint32_t(&font - p.fonts.data);
    bool same = mapText(p, font, run);
    replaced = replaced && !same;
    if (stroke != nullptr) {
        // A stroke's width is in the space of the run, so the run's transform is the stroke's.
        save(p);
        beginPainting(p);
        if (replaced)
            beginActualText(p, run->text);
        matrix(content(p), transform);
        operation(content(p), PrPdfOperator_cm);
        float alpha = selectPaint(p, *paint, transform, true);
        state(p, 1, alpha, paint->blendMode);
        strokeState(p, content(p), stroke);
        showGlyphs(p, font, fontNumber, run, prAffine2Identity(), 1);
        if (notdefs != 0)
            notdefOutlines(p, run, prAffine2Identity(), PrPdfOperator_S);
        if (replaced)
            operation(content(p), PrPdfOperator_EMC);
        restore(p);
        return;
    }
    beginPainting(p);
    if (replaced)
        beginActualText(p, run->text);
    float alpha = selectPaint(p, *paint, transform, false);
    state(p, alpha, 1, paint->blendMode);
    showGlyphs(p, font, fontNumber, run, transform, 0);
    if (notdefs != 0)
        notdefOutlines(p, run, transform, PrPdfOperator_f);
    if (replaced)
        operation(content(p), PrPdfOperator_EMC);
}

// ---------------------------------------------------------------------------------------------------------------------
// Clips, groups and marks

void pdfPushClip(void* PR_NULLABLE context, const PrPath* path, PrPathFillRule rule, PrAffine2 transform) {
    PdfWriter& p = *static_cast<PdfWriter*>(context);
    save(p);
    PrTextBuffer& out = content(p);
    pathOps(out, path, transform);
    operation(out, rule == PrPathFillRule_EvenOdd ? PrPdfOperator_WStar : PrPdfOperator_W);
    operation(out, PrPdfOperator_n);
}

void pdfPopClip(void* PR_NULLABLE context) {
    PdfWriter& p = *static_cast<PdfWriter*>(context);
    restore(p);
}

PdfContentStream& pushStream(PdfWriter& p) {
    if (p.streamDepth == p.streams.count) {
        PdfContentStream& made = p.streams.emplace();
        made = PdfContentStream{};
    }
    PdfContentStream& s = p.streams.data[p.streamDepth++];
    prTextBufferClear(&s.content);
    s.nextMcid = 0;
    s.form = false;
    s.saved.clear();
    s.text = false;
    s.artifact = false;
    // A form starts in the state of the stream that paints it, and a transparency group starts with the initial alphas
    // and blend mode (ISO 32000-2, 11.6.6). A page starts in the initial state.
    if (p.streamDepth > 1) {
        s.state = p.streams.data[p.streamDepth - 2].state;
    } else {
        s.state = PdfGraphicsState{.font = kHashMissing, .renderMode = 0};
    }
    s.state.extGState = kHashMissing;
    return s;
}

void pdfPushGroup(void* PR_NULLABLE context, const DrawSharedGroup* group) {
    PdfWriter& p = *static_cast<PdfWriter*>(context);
    PdfContentStream& s = pushStream(p);
    s.form = true;
    s.object = prPdfWriterReserve(p.file);
    s.group = *group;
    s.bounds = group->bounds;
    s.structParents = tagged(p) ? p.nextStructParents++ : 0;
}

void pdfPopGroup(void* PR_NULLABLE context) {
    PdfWriter& p = *static_cast<PdfWriter*>(context);
    endArtifact(p);
    content(p);
    PdfContentStream& s = current(p);
    PrPdfBuilder* values = p.values;
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("XObject"));
    prPdfBuilderAddEntry(values, "Subtype", prPdfValueFromName("Form"));
    prPdfBuilderAddEntry(values, "BBox", rect(values, prRectIsEmpty(s.bounds) ? PrRect{0, 0, 1, 1} : s.bounds));
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "S", prPdfValueFromName("Transparency"));
    if (s.group.isolated)
        prPdfBuilderAddEntry(values, "I", prPdfValueFromBoolean(true));
    if (s.group.knockout)
        prPdfBuilderAddEntry(values, "K", prPdfValueFromBoolean(true));
    prPdfBuilderAddEntry(values, "Group", prPdfBuilderEnd(values));
    prPdfBuilderAddEntry(values, "Resources", prPdfValueFromReference(p.resources));
    if (tagged(p))
        prPdfBuilderAddEntry(values, "StructParents", prPdfValueFromInteger(s.structParents));
    writeStream(p, s.object, prStringBytes(prTextBufferView(&s.content)));
    uint32_t form = p.forms.count;
    p.forms.push(s.object);
    DrawSharedGroup group = s.group;
    --p.streamDepth;
    save(p);
    state(p, group.opacity, group.opacity, group.blendMode);
    resource(content(p), 'X', form);
    operation(content(p), PrPdfOperator_Do);
    restore(p);
}

// Returns true if a child of the node is a list, or a quotation that holds one, which is written as a block quotation.
bool holdsList(const PdfWriter& p, PrSemanticNode node) {
    uint32_t count = prSemanticTreeItemCount(p.semantics, node);
    for (uint32_t i = 0; i < count; ++i) {
        PrSemanticItem item = prSemanticTreeItem(p.semantics, node, i);
        if (item.node == kPrSemanticNodeNone)
            continue;
        PrSemanticNodeDesc child = prSemanticTreeNodeDesc(p.semantics, item.node);
        PrSemanticStructure type = prSemanticNodeStructure(&child);
        if (type == PrSemanticStructure_L || (type == PrSemanticStructure_Quote && holdsList(p, item.node)))
            return true;
    }
    return false;
}

// Returns the node as the writer writes it: of its own structure type, except the two that PDF/UA-2 does not allow (ISO
// 14289-2, 8.2.5.12 and 8.2.5.14). H is written as the Hn of the level that its producer gave it, and PDF 1.7's Note as
// PDF 2.0's FENote, which replaced it, both of which readers take for the same roles. An inline quotation that holds a
// list, which ISO/TS 32005 lets block-level structure hold and not a Quote (Table 5), is written as a block quotation.
PrSemanticNodeDesc writtenDesc(const PdfWriter& p, PrSemanticNode node) {
    PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(p.semantics, node);
    PrSemanticStructure type = prSemanticNodeStructure(&desc);
    if (type == PrSemanticStructure_H)
        desc.structure = PrSemanticStructure_Hn;
    else if (type == PrSemanticStructure_Note)
        desc.structure = PrSemanticStructure_FENote;
    else if (type == PrSemanticStructure_Quote && holdsList(p, node))
        desc.structure = PrSemanticStructure_BlockQuote;
    return desc;
}

// Returns the structure's node for `key`, or kPrSemanticNodeNone.
uint32_t nodeOfKey(const PdfWriter& p, uint64_t key) {
    uint32_t found = p.keyIndex.find(key, [&](uint32_t at) { return p.keys.data[at]; });
    return found != kHashMissing ? p.keyNodes.data[found] : kPrSemanticNodeNone;
}

// Opens a marked-content sequence for the mark at `index` of the open marks, with a new id in the current stream.
void openSequence(PdfWriter& p, uint32_t index) {
    PdfOpenMark& open = p.openMarks.data[index];
    uint32_t node = nodeOfKey(p, open.key);
    PdfContentStream& s = current(p);
    uint32_t mark = p.marks.count;
    p.marks.push(PdfMark{
        .key = open.key,
        .page = p.pages.count - 1,
        .stream = s.form ? s.object : kNoObject,
        .mcid = s.nextMcid++,
        .structParents = s.structParents,
        .bounds = PrRect{0, 0, 0, 0},
    });
    open.mark = mark;
    PrSemanticNodeDesc described = writtenDesc(p, node);
    PrTextBuffer& out = content(p);
    PrPdfEntry properties[1] = {{"MCID", prPdfValueFromInteger(p.marks.last().mcid)}};
    PrPdfValue list = prPdfValueFromEntries(properties, 1);
    prPdfContentWriteName(&out, prSemanticNodeStructureName(&described));
    prPdfContentWriteValue(&out, &list);
    operation(out, PrPdfOperator_BDC);
}

void pdfPushMark(void* PR_NULLABLE context, uint64_t key) {
    PdfWriter& p = *static_cast<PdfWriter*>(context);
    if (!tagged(p) || nodeOfKey(p, key) == kPrSemanticNodeNone) {
        p.openMarks.push(PdfOpenMark{key, kHashMissing});
        return;
    }
    endArtifact(p);
    // Marked-content sequences with ids do not nest, so a mark inside a tagged one closes it until its pop.
    for (uint32_t i = p.openMarks.count; i-- > 0;) {
        if (p.openMarks.data[i].mark != kHashMissing) {
            operation(content(p), PrPdfOperator_EMC);
            break;
        }
    }
    p.openMarks.push(PdfOpenMark{key, kHashMissing});
    openSequence(p, p.openMarks.count - 1);
}

void pdfPopMark(void* PR_NULLABLE context, uint64_t key, PrRect bounds) {
    PdfWriter& p = *static_cast<PdfWriter*>(context);
    (void)key;
    PdfOpenMark open = p.openMarks.last();
    p.openMarks.pop();
    if (open.mark == kHashMissing)
        return;
    p.marks.data[open.mark].bounds = bounds;
    endArtifact(p);
    operation(content(p), PrPdfOperator_EMC);
    // The tagged mark around it continues in a sequence of its own.
    for (uint32_t i = p.openMarks.count; i-- > 0;) {
        if (p.openMarks.data[i].mark != kHashMissing) {
            openSequence(p, i);
            break;
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Fonts

// Appends the UTF-16BE code units of `text` in hexadecimal, as a CMap's destination string.
void appendUtf16Hex(PrTextBuffer& out, PrStringView text) {
    for (size_t at = 0; at < text.size;) {
        uint32_t c = 0;
        at += prWtf8DecodeScalar(text, at, &c);
        if (c >= 0x10000) {
            c -= 0x10000;
            drawSharedAppendHex(out, 0xD800 + (c >> 10), 2);
            drawSharedAppendHex(out, 0xDC00 + (c & 0x3ff), 2);
        } else {
            drawSharedAppendHex(out, c, 2);
        }
    }
}

// Writes the font's map back to characters (ISO 32000-2, 9.10.3) as object `object`: a CMap of the glyphs of `glyphs`
// that have characters.
void writeToUnicode(PdfWriter& p, const PdfFont& f, const RawArray<uint16_t>& glyphs, PrPdfReference object) {
    PrTextBuffer cmap{};
    prTextBufferAppend(&cmap, "/CIDInit /ProcSet findresource begin 12 dict begin begincmap\n"
        "/CIDSystemInfo << /Registry (Adobe) /Ordering (UCS) /Supplement 0 >> def\n"
        "/CMapName /Adobe-Identity-UCS def /CMapType 2 def\n1 begincodespacerange <0000> <FFFF> endcodespacerange\n");
    uint32_t pending = 0;
    PrTextBuffer entries{};
    auto flush = [&]() {
        if (pending == 0)
            return;
        prTextBufferAppendU64(&cmap, pending, 10);
        prTextBufferAppend(&cmap, " beginbfchar\n");
        prTextBufferAppend(&cmap, prTextBufferView(&entries));
        prTextBufferAppend(&cmap, "endbfchar\n");
        prTextBufferClear(&entries);
        pending = 0;
    };
    for (uint32_t i = 0; i < glyphs.count; ++i) {
        uint16_t g = glyphs.data[i];
        if (f.unicodeStart.data[g] == 0)
            continue;
        prTextBufferAppendChar(&entries, '<');
        drawSharedAppendHex(entries, g, 2);
        prTextBufferAppend(&entries, "> <");
        appendUtf16Hex(entries, PrStringView{f.unicode.data + f.unicodeStart.data[g], f.unicodeSize.data[g]});
        prTextBufferAppend(&entries, ">\n");
        if (++pending == 100)
            flush();
    }
    flush();
    prTextBufferAppend(&cmap, "endcmap CMapName currentdict /CMap defineresource pop end end\n");
    prPdfWriterWriteStream(p.file, object, nullptr, prStringBytes(prTextBufferView(&cmap)));
    prTextBufferReset(&cmap);
    prTextBufferReset(&entries);
}

void writeFont(PdfWriter& p, PdfFont& f) {
    const PrFont* font = f.font;
    PrFontMetrics metrics = prFontMetrics(font);
    float adjust = prFontSizeAdjust(font);
    // The font's file holds outlines and metrics before size-adjust, in thousandths of an em.
    auto units = [&](float ems) { return double(ems / adjust * 1000); };
    RawArray<uint16_t> glyphs;
    for (uint32_t g = 0; g < f.used.count; ++g) {
        if (f.used.data[g] != 0)
            glyphs.push(uint16_t(g));
    }
    PrPdfBuilder* values = p.values;
    PrPdfReference file = prPdfWriterReserve(p.file);
    RawArray<uint8_t> subset;
    PrFontSubsetFormat format = prFontSubset(font, glyphs.data, glyphs.count, [](void* PR_NULLABLE context, PrByteView bytes) {
        static_cast<RawArray<uint8_t>*>(context)->append(bytes.data, uint32_t(bytes.size));
    }, &subset);
    PR_ASSERT(format == f.format);
    bool cff = format == PrFontSubsetFormat_Cff;
    prPdfBuilderBeginDictionary(values);
    if (cff)
        prPdfBuilderAddEntry(values, "Subtype", prPdfValueFromName("CIDFontType0C"));
    writeStream(p, file, PrByteView{subset.data, subset.count});
    subset.reset();
    // A subset's name starts with a tag of six capitals that is unique in the document (ISO 32000-2, 9.9.2), followed
    // by the font's PostScript name (9.6.3), or its family's name if it has none.
    PrRawString family = prFontPostScriptName(font);
    if (prRawStringIsNull(&family))
        family = prFontFamilyName(font);
    PrTextBuffer base{};
    uint32_t tag = uint32_t(&f - p.fonts.data);
    for (uint32_t i = 0; i < 6; ++i) {
        prTextBufferAppendChar(&base, char('A' + tag % 26));
        tag /= 26;
    }
    prTextBufferAppendChar(&base, '+');
    PrStringView familyView = prRawStringView(&family);
    for (size_t i = 0; i < familyView.size; ++i) {
        char c = familyView.data[i];
        if (c != ' ')
            prTextBufferAppendChar(&base, c);
    }
    if (familyView.size == 0)
        prTextBufferAppend(&base, "Font");
    prRawStringReset(&family);
    PrPdfValue baseName = prPdfValueFromName(prTextBufferView(&base));
    PrPdfReference descriptor = prPdfWriterReserve(p.file);
    PrRect box{0, 0, 0, 0};
    for (uint32_t i = 0; i < glyphs.count; ++i)
        box = prRectUnion(box, prFontGlyphBounds(font, glyphs.data[i]));
    const double bounds[4] = {units(box.left), units(-box.bottom), units(box.right), units(-box.top)};
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("FontDescriptor"));
    prPdfBuilderAddEntry(values, "FontName", baseName);
    prPdfBuilderAddEntry(values, "Flags", prPdfValueFromInteger(4));
    prPdfBuilderAddEntry(values, "FontBBox", numbers(values, bounds));
    prPdfBuilderAddEntry(values, "ItalicAngle", prPdfValueFromInteger(0));
    prPdfBuilderAddEntry(values, "Ascent", number(units(metrics.ascent)));
    prPdfBuilderAddEntry(values, "Descent", number(-units(metrics.descent)));
    prPdfBuilderAddEntry(values, "CapHeight", number(units(metrics.capHeight)));
    prPdfBuilderAddEntry(values, "StemV", prPdfValueFromInteger(80));
    prPdfBuilderAddEntry(values, cff ? "FontFile3" : "FontFile2", prPdfValueFromReference(file));
    writeDictionary(p, descriptor);
    PrPdfReference cidFont = prPdfWriterReserve(p.file);
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("Font"));
    prPdfBuilderAddEntry(values, "Subtype", prPdfValueFromName(cff ? "CIDFontType0" : "CIDFontType2"));
    prPdfBuilderAddEntry(values, "BaseFont", baseName);
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "Registry", prPdfValueFromString(prStringBytes("Adobe")));
    prPdfBuilderAddEntry(values, "Ordering", prPdfValueFromString(prStringBytes("Identity")));
    prPdfBuilderAddEntry(values, "Supplement", prPdfValueFromInteger(0));
    prPdfBuilderAddEntry(values, "CIDSystemInfo", prPdfBuilderEnd(values));
    prPdfBuilderAddEntry(values, "FontDescriptor", prPdfValueFromReference(descriptor));
    if (!cff)
        prPdfBuilderAddEntry(values, "CIDToGIDMap", prPdfValueFromName("Identity"));
    // The widths (ISO 32000-2, 9.7.4.3): each run of consecutive glyphs is its first glyph and an array of their
    // widths.
    prPdfBuilderBeginArray(values);
    for (uint32_t i = 0; i < glyphs.count;) {
        prPdfBuilderAdd(values, prPdfValueFromInteger(glyphs.data[i]));
        prPdfBuilderBeginArray(values);
        uint32_t end = i;
        do {
            prPdfBuilderAdd(values, number(f.widths.data[glyphs.data[end]], 2));
            ++end;
        } while (end < glyphs.count && glyphs.data[end] == glyphs.data[end - 1] + 1);
        prPdfBuilderAdd(values, prPdfBuilderEnd(values));
        i = end;
    }
    prPdfBuilderAddEntry(values, "W", prPdfBuilderEnd(values));
    writeDictionary(p, cidFont);
    PrPdfReference toUnicode = prPdfWriterReserve(p.file);
    writeToUnicode(p, f, glyphs, toUnicode);
    const PrPdfValue descendants[1] = {prPdfValueFromReference(cidFont)};
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("Font"));
    prPdfBuilderAddEntry(values, "Subtype", prPdfValueFromName("Type0"));
    prPdfBuilderAddEntry(values, "BaseFont", baseName);
    prPdfBuilderAddEntry(values, "Encoding", prPdfValueFromName("Identity-H"));
    prPdfBuilderAddEntry(values, "DescendantFonts", prPdfValueFromArray(descendants, 1));
    prPdfBuilderAddEntry(values, "ToUnicode", prPdfValueFromReference(toUnicode));
    writeDictionary(p, f.object);
    prTextBufferReset(&base);
    glyphs.reset();
}

// Maps glyph `g` of the font to the characters at `start` in its `unicode`.
void mapGlyph(PdfFont& f, uint32_t g, uint32_t start, uint32_t size) {
    f.unicodeStart.data[g] = start;
    f.unicodeSize.data[g] = size;
}

// Fills in the map back to characters of the glyphs that no run gave characters of their own, so that every glyph that
// the document shows has characters, which PDF/UA requires (ISO 14289-2, 8.4.5.8): a character that the font's
// character map gives it, else the characters of a cluster that it showed, else U+FFFD, the character of what is not
// known. A run that shows such a glyph reads back through its replacement text (mapText), and a run without text
// through the map. A character of the Private Use Area means nothing to a reader without alternate text (8.4.3), so the
// map gives none: a font that gives such characters to the glyphs of its features, as small capitals, also has them in
// the clusters of the text that they show.
void completeMap(PdfFont& f) {
    bool missing = false;
    for (uint32_t g = 0; g < f.used.count && !missing; ++g)
        missing = f.used.data[g] != 0 && f.unicodeStart.data[g] == 0;
    if (!missing)
        return;
    // The planes that hold nearly every character that text draws: the Basic and Supplementary Multilingual Planes.
    // U+FEFF, the byte order mark, is no character that a map may give (8.4.5.8).
    for (uint32_t c = 0x20; c < 0x20000; ++c) {
        if (c == 0xE000)            // past the Private Use Area
            c = 0xF900;
        uint16_t g = prFontCodePointGlyph(f.font, c);
        if (g == 0 || g >= f.used.count || f.used.data[g] == 0 || f.unicodeStart.data[g] != 0 || c == 0xFEFF)
            continue;
        char encoded[kPrUtf8MaxBytes];
        uint32_t size = prUtf8Encode(c, encoded);
        mapGlyph(f, g, f.unicode.size, size);
        prTextBufferAppend(&f.unicode, PrStringView{encoded, size});
    }
    for (uint32_t g = 0; g < f.used.count; ++g) {
        if (f.used.data[g] == 0 || f.unicodeStart.data[g] != 0)
            continue;
        if (f.clusterStart.data[g] != 0) {
            mapGlyph(f, g, f.clusterStart.data[g], f.clusterSize.data[g]);
            continue;
        }
        mapGlyph(f, g, f.unicode.size, 3);
        prTextBufferAppend(&f.unicode, "\xEF\xBF\xBD");
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Structure

// Returns the alternative text of a node of `type`: its name, for the types whose content a reader replaces with it, a
// figure's, a formula's or a link's, and empty for the others.
PrStringView altOf(const PrSemanticNodeDesc& desc, PrSemanticStructure type) {
    bool replaced = type == PrSemanticStructure_Figure || type == PrSemanticStructure_Formula ||
        type == PrSemanticStructure_Link;
    return replaced ? desc.name : PrStringView{};
}

// A link's annotation, and the page that it is on.
struct LinkAnnotation {
    PrPdfReference object;
    uint32_t page;
};

// The objects that the document's structure becomes, and how each node is written, which planStructure decides before
// any element is written.
struct PdfStructure {
    // By node: the node whose element holds its content, which is the node itself, or the form field that it lies
    // within (planStructure). Only a node that holds itself has an element of its own.
    RawArray<PrSemanticNode> holders;
    RawArray<PrPdfReference> elements;    // by node: the structure element of its holder
    RawArray<uint32_t> firstMark;         // by node: the first mark of its content, by mark, or kHashMissing
    RawArray<PrPdfReference> parents;     // by mark: the element that holds it, or kNoObject
    RawArray<LinkAnnotation> annotations; // the annotations of the links, in order

    // By key in the parent tree: the element of the link whose annotation has the key, or kNoObject for a stream's key.
    // Keys past its end are streams' keys.
    RawArray<PrPdfReference> annotationParents;

    // The marks of each key, chained in the order that they were drawn, so that a walk over a key's marks costs the
    // number of its marks.
    RawArray<uint32_t> keyFirstMark;      // by key: its first mark, or kHashMissing
    RawArray<uint32_t> nextMark;          // by mark: the next mark of its key, or kHashMissing

    RawArray<bool> headed;                // by node: true if it is a header cell that a cell names, which has an ID

    // The grids of the tables (planTable): by node, the rows and columns that a cell spans as written, or zero for a
    // node that is no cell of a table's row, and the empty cells that a row ends with.
    RawArray<uint32_t> rowSpans;
    RawArray<uint32_t> columnSpans;
    RawArray<uint32_t> padding;

    // True if the content gives what PDF/UA requires of it that only its producer knows (planStructure): every figure
    // and formula has alternate or replacement text, and every table at most one caption, at its start or its end.
    bool accessible;
};

// Returns the ID of the element of a header cell (ISO 32000-2, Table 355), which a cell's Headers names: h and its
// node's number, ten digits wide, so that IDs sort as their nodes do, as the ID tree's names must.
PrPdfValue headerId(PrPdfBuilder* values, PrSemanticNode node) {
    uint8_t digits[11] = {'h'};
    for (uint32_t i = 10, n = node; i > 0; --i, n /= 10)
        digits[i] = uint8_t('0' + n % 10);
    return prPdfBuilderCopyString(values, PrByteView{digits, sizeof(digits)});
}

// Chains the marks of each key, in the order that they were drawn. Every mark's key is one of the structure's keys,
// since only those open marked-content sequences.
void chainMarks(const PdfWriter& p, PdfStructure& s) {
    s.keyFirstMark.resize(p.keys.count);
    for (uint32_t k = 0; k < p.keys.count; ++k)
        s.keyFirstMark.data[k] = kHashMissing;
    s.nextMark.resize(p.marks.count);
    for (uint32_t i = p.marks.count; i-- > 0;) {
        uint32_t k = p.keyIndex.find(p.marks.data[i].key, [&](uint32_t at) { return p.keys.data[at]; });
        s.nextMark.data[i] = s.keyFirstMark.data[k];
        s.keyFirstMark.data[k] = i;
    }
}

// Returns the first mark of `key`, or kHashMissing.
uint32_t firstMarkOf(const PdfWriter& p, const PdfStructure& s, uint64_t key) {
    uint32_t k = p.keyIndex.find(key, [&](uint32_t at) { return p.keys.data[at]; });
    return k != kHashMissing ? s.keyFirstMark.data[k] : kHashMissing;
}

// Calls `fn` with each mark of `key`, in the order that they were drawn.
template <typename Fn>
void eachMark(const PdfWriter& p, const PdfStructure& s, uint64_t key, Fn fn) {
    for (uint32_t i = firstMarkOf(p, s, key); i != kHashMissing; i = s.nextMark.data[i])
        fn(i);
}

// Calls `fn` with each mark of the content of `node` and its descendants, in reading order.
template <typename Fn>
void eachContentMark(const PdfWriter& p, const PdfStructure& s, PrSemanticNode node, Fn fn) {
    uint32_t count = prSemanticTreeItemCount(p.semantics, node);
    for (uint32_t i = 0; i < count; ++i) {
        PrSemanticItem item = prSemanticTreeItem(p.semantics, node, i);
        if (item.node != kPrSemanticNodeNone)
            eachContentMark(p, s, item.node, fn);
        else
            eachMark(p, s, item.key, fn);
    }
}

// Returns the first mark of the content of `node` and its descendants, in reading order, or kHashMissing. Finds the
// first marks of the descendants on the way, so that finding every node's first mark visits each node once.
uint32_t findFirstMark(const PdfWriter& p, PdfStructure& s, PrSemanticNode node) {
    uint32_t count = prSemanticTreeItemCount(p.semantics, node);
    uint32_t first = kHashMissing;
    for (uint32_t i = 0; i < count; ++i) {
        PrSemanticItem item = prSemanticTreeItem(p.semantics, node, i);
        uint32_t mark;
        if (item.node != kPrSemanticNodeNone)
            mark = findFirstMark(p, s, item.node);
        else
            mark = firstMarkOf(p, s, item.key);
        if (first == kHashMissing)
            first = mark;
    }
    s.firstMark.data[node] = first;
    return first;
}

bool isCell(PrSemanticStructure type) {
    return type == PrSemanticStructure_TH || type == PrSemanticStructure_TD;
}

bool isRowGroup(PrSemanticStructure type) {
    return type == PrSemanticStructure_THead || type == PrSemanticStructure_TBody || type == PrSemanticStructure_TFoot;
}

// Places the cells of a table on its grid, as a table model of rows and spans does: the rows of each row group in
// order, rows outside any group forming a group of their own, and each cell in the first slot of its row that no cell
// covers, spanning its columns and its rows, which end with its row group. PDF/UA requires a table to be regular (ISO
// 14289-2, 8.2.5.26), so the columns of a cell end before a slot of its row that a cell above it covers, which they
// would otherwise overlap, and each row ends with an empty cell for each slot of the table's columns that it leaves
// free. Writes the spans and the padding to `s`.
void planTable(const PdfWriter& p, PdfStructure& s, PrSemanticNode table) {
    // The rows by group, a group ending where `groupEnds` says.
    RawArray<PrSemanticNode> rows;
    RawArray<uint32_t> groupEnds;
    uint32_t count = prSemanticTreeItemCount(p.semantics, table);
    for (uint32_t i = 0; i < count; ++i) {
        PrSemanticItem item = prSemanticTreeItem(p.semantics, table, i);
        if (item.node == kPrSemanticNodeNone)
            continue;
        PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(p.semantics, item.node);
        PrSemanticStructure type = prSemanticNodeStructure(&desc);
        if (type == PrSemanticStructure_TR) {
            rows.push(item.node);
            continue;
        }
        if (!isRowGroup(type))
            continue;
        if (rows.count != 0 && (groupEnds.count == 0 || groupEnds.data[groupEnds.count - 1] != rows.count))
            groupEnds.push(rows.count);
        uint32_t groupRows = prSemanticTreeItemCount(p.semantics, item.node);
        for (uint32_t k = 0; k < groupRows; ++k) {
            PrSemanticItem row = prSemanticTreeItem(p.semantics, item.node, k);
            if (row.node == kPrSemanticNodeNone)
                continue;
            PrSemanticNodeDesc rowDesc = prSemanticTreeNodeDesc(p.semantics, row.node);
            if (prSemanticNodeStructure(&rowDesc) == PrSemanticStructure_TR)
                rows.push(row.node);
        }
        groupEnds.push(rows.count);
    }
    if (groupEnds.count == 0 || groupEnds.data[groupEnds.count - 1] != rows.count)
        groupEnds.push(rows.count);
    // The grid's slots that cells cover, by row and then by column, `width` columns to a row.
    RawArray<uint8_t> slots;
    uint32_t width = 0;
    uint32_t tableWidth = 0; // the columns that cells cover
    auto covered = [&](uint32_t row, uint32_t column) {
        return column < width && slots.data[row * width + column] != 0;
    };
    auto cover = [&](uint32_t row, uint32_t column) {
        if (column >= width) {
            uint32_t wider = max(column + 1, width * 2);
            RawArray<uint8_t> grown;
            grown.resizeZeroed(rows.count * wider);
            for (uint32_t r = 0; r < rows.count && width != 0; ++r)
                prMemCopy(grown.data + r * wider, slots.data + r * width, width);
            slots.reset();
            slots = grown;
            width = wider;
        }
        slots.data[row * width + column] = 1;
    };
    uint32_t groupStart = 0;
    for (uint32_t group = 0; group < groupEnds.count; ++group) {
        uint32_t groupEnd = groupEnds.data[group];
        for (uint32_t r = groupStart; r < groupEnd; ++r) {
            uint32_t column = 0;
            uint32_t cells = prSemanticTreeItemCount(p.semantics, rows.data[r]);
            for (uint32_t i = 0; i < cells; ++i) {
                PrSemanticItem item = prSemanticTreeItem(p.semantics, rows.data[r], i);
                if (item.node == kPrSemanticNodeNone)
                    continue;
                PrSemanticNodeDesc cell = prSemanticTreeNodeDesc(p.semantics, item.node);
                if (!isCell(prSemanticNodeStructure(&cell)))
                    continue;
                while (covered(r, column))
                    ++column;
                uint32_t columns = 1;
                while (columns < max(cell.columnSpan, 1u) && !covered(r, column + columns))
                    ++columns;
                uint32_t spanned = min(max(cell.rowSpan, 1u), groupEnd - r);
                for (uint32_t k = r; k < r + spanned; ++k) {
                    for (uint32_t x = column; x < column + columns; ++x)
                        cover(k, x);
                }
                tableWidth = max(tableWidth, column + columns);
                s.rowSpans.data[item.node] = spanned;
                s.columnSpans.data[item.node] = columns;
                column += columns;
            }
        }
        groupStart = groupEnd;
    }
    for (uint32_t r = 0; r < rows.count; ++r) {
        uint32_t free = tableWidth;
        for (uint32_t x = 0; x < tableWidth; ++x)
            free -= covered(r, x) ? 1 : 0;
        s.padding.data[rows.data[r]] = free;
    }
    slots.reset();
    rows.reset();
    groupEnds.reset();
}

// Returns true if the list is a description list: its items are terms and definitions, whose labels and bodies a reader
// takes for terms and definitions in a list whose numbering is Description (ISO 32000-2, Table 382).
bool isDescriptionList(const PdfWriter& p, PrSemanticNode list) {
    uint32_t count = prSemanticTreeItemCount(p.semantics, list);
    for (uint32_t i = 0; i < count; ++i) {
        PrSemanticItem item = prSemanticTreeItem(p.semantics, list, i);
        if (item.node == kPrSemanticNodeNone)
            continue;
        PrSemanticRole role = prSemanticTreeNodeDesc(p.semantics, item.node).role;
        if (role == PrSemanticRole_Term || role == PrSemanticRole_Definition)
            return true;
        uint32_t parts = prSemanticTreeItemCount(p.semantics, item.node);
        for (uint32_t k = 0; k < parts; ++k) {
            PrSemanticItem part = prSemanticTreeItem(p.semantics, item.node, k);
            if (part.node == kPrSemanticNodeNone)
                continue;
            PrSemanticRole partRole = prSemanticTreeNodeDesc(p.semantics, part.node).role;
            if (partRole == PrSemanticRole_Term || partRole == PrSemanticRole_Definition)
                return true;
        }
    }
    return false;
}

// Decides how each node below `node` is written, `holder` being the node whose element holds the content of `node`. A
// form field's element holds the content of the nodes within it, since a Form element holds no other structure element
// that its content could be in (ISO/TS 32005, Table 5): a non-interactive field is the content that shows it, with the
// attributes that say what it is (ISO 32000-2, 14.8.5.6). Plans each table's grid, and finds whether the content is
// accessible.
void planNode(const PdfWriter& p, PdfStructure& s, PrSemanticNode node, PrSemanticNode holder) {
    s.holders.data[node] = holder;
    PrSemanticNodeDesc desc = writtenDesc(p, node);
    PrSemanticStructure type = prSemanticNodeStructure(&desc);
    if (holder == node) {
        bool replaced = type == PrSemanticStructure_Figure || type == PrSemanticStructure_Formula;
        if (replaced && desc.name.size == 0 && desc.actualText.size == 0)
            s.accessible = false;
        if (type == PrSemanticStructure_Table)
            planTable(p, s, node);
    }
    PrSemanticNode within = holder != node || type == PrSemanticStructure_Form ? holder : kPrSemanticNodeNone;
    uint32_t count = prSemanticTreeItemCount(p.semantics, node);
    uint32_t captions = 0;
    uint32_t caption = 0;
    uint32_t children = 0;
    for (uint32_t i = 0; i < count; ++i) {
        PrSemanticItem item = prSemanticTreeItem(p.semantics, node, i);
        if (item.node == kPrSemanticNodeNone)
            continue;
        PrSemanticNodeDesc child = prSemanticTreeNodeDesc(p.semantics, item.node);
        if (prSemanticNodeStructure(&child) == PrSemanticStructure_Caption) {
            ++captions;
            caption = children;
        }
        ++children;
        planNode(p, s, item.node, within != kPrSemanticNodeNone ? within : item.node);
    }
    // A caption is the first or the last child of what it captions, and a table has one at most (ISO 14289-2, 8.2.5.27,
    // and ISO/TS 32005, Table 5).
    bool captioned = captions == 0 || (captions == 1 && (caption == 0 || caption + 1 == children));
    if (holder == node && type == PrSemanticStructure_Table && !captioned)
        s.accessible = false;
}

// Returns a destination at the top left of the mark (ISO 32000-2, 12.3.2.2) whose first element is `target`: the mark's
// page, or for a structure destination (12.3.2.3), the structure element that holds the mark.
PrPdfValue destination(PdfWriter& p, uint32_t mark, PrPdfReference target) {
    const PdfMark& m = p.marks.data[mark];
    PrRect r = pageRect(p.pages.data[m.page], m.bounds);
    PrPdfBuilder* values = p.values;
    prPdfBuilderBeginArray(values);
    prPdfBuilderAdd(values, prPdfValueFromReference(target));
    prPdfBuilderAdd(values, prPdfValueFromName("XYZ"));
    prPdfBuilderAdd(values, number(double(r.left)));
    prPdfBuilderAdd(values, number(double(r.bottom)));
    prPdfBuilderAdd(values, prPdfValueNull());
    return prPdfBuilderEnd(values);
}

// Returns a go-to action to the top left of the mark (ISO 32000-2, 12.6.4.2): to the mark's page (D), and to the
// structure element that holds it (SD), as PDF/UA requires of every destination within the document (ISO 14289-2, 8.8).
// A reader that knows no structure destinations goes to the page.
PrPdfValue goToMark(PdfWriter& p, const PdfStructure& s, uint32_t mark) {
    PrPdfBuilder* values = p.values;
    uint32_t node = nodeOfKey(p, p.marks.data[mark].key);
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("Action"));
    prPdfBuilderAddEntry(values, "S", prPdfValueFromName("GoTo"));
    prPdfBuilderAddEntry(values, "D", destination(p, mark, p.pages.data[p.marks.data[mark].page].object));
    prPdfBuilderAddEntry(values, "SD", destination(p, mark, s.elements.data[node]));
    return prPdfBuilderEnd(values);
}

// Returns a destination at `point` of the page `index`, in px from its top left, a coordinate of which is NaN to keep
// the reader's (ISO 32000-2, 12.3.2.2).
PrPdfValue pageDestination(PdfWriter& p, uint32_t index, PrVec2 point) {
    const WrittenPage& page = p.pages.data[index];
    PrPdfBuilder* values = p.values;
    prPdfBuilderBeginArray(values);
    prPdfBuilderAdd(values, prPdfValueFromReference(page.object));
    prPdfBuilderAdd(values, prPdfValueFromName("XYZ"));
    prPdfBuilderAdd(values, prF32IsNan(point.x) ? prPdfValueNull() : number(double(point.x) * kPointsPerPx));
    double top = (double(page.extent.y) - double(point.y)) * kPointsPerPx;
    prPdfBuilderAdd(values, prF32IsNan(point.y) ? prPdfValueNull() : number(top));
    prPdfBuilderAdd(values, prPdfValueNull());
    return prPdfBuilderEnd(values);
}

// Writes the link annotations of a Link node, one for each page that its content falls on, and appends them to
// `s.annotations`.
void writeLinkAnnotations(PdfWriter& p, PdfStructure& s, PrSemanticNode node) {
    PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(p.semantics, node);
    PrSemanticStructure type = prSemanticNodeStructure(&desc);
    PrStringView alt = altOf(desc, type);
    // A destination on a page is on one of the pages written, which a paged tree's pages are, numbered from 1.
    uint32_t target = desc.destination.key != 0 ? firstMarkOf(p, s, desc.destination.key) : kHashMissing;
    uint32_t to = desc.destination.page;
    uint32_t targetPage = to != kPrSemanticPageNone && to <= p.pages.count ? to - 1 : kHashMissing;
    if (desc.uri.size == 0 && target == kHashMissing && targetPage == kHashMissing)
        return;
    // The link's marks with bounds, in reading order. Each annotation takes the marks of one page, the page of the
    // first mark left, so the annotations follow the link's first content on each page.
    RawArray<uint32_t> marks;
    eachContentMark(p, s, node, [&](uint32_t mark) {
        if (!prRectIsEmpty(p.marks.data[mark].bounds))
            marks.push(mark);
    });
    RawArray<PrRect> rects;
    PrPdfBuilder* values = p.values;
    while (marks.count != 0) {
        uint32_t page = p.marks.data[marks.data[0]].page;
        rects.clear();
        uint32_t kept = 0;
        for (uint32_t i = 0; i < marks.count; ++i) {
            const PdfMark& m = p.marks.data[marks.data[i]];
            if (m.page == page)
                rects.push(pageRect(p.pages.data[page], m.bounds));
            else
                marks.data[kept++] = marks.data[i];
        }
        marks.count = kept;
        PrRect all = rects.data[0];
        for (uint32_t i = 1; i < rects.count; ++i)
            all = prRectUnion(all, rects.data[i]);
        PrPdfReference annotation = prPdfWriterReserve(p.file);
        uint32_t key = p.nextStructParents++;
        static const double kNoBorder[3] = {0, 0, 0};
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("Annot"));
        prPdfBuilderAddEntry(values, "Subtype", prPdfValueFromName("Link"));
        prPdfBuilderAddEntry(values, "Rect", rect(values, all));
        prPdfBuilderBeginArray(values);
        for (uint32_t i = 0; i < rects.count; ++i) {
            const PrRect& r = rects.data[i];
            const float quad[8] = {r.left, r.bottom, r.right, r.bottom, r.right, r.top, r.left, r.top};
            for (float v : quad)
                prPdfBuilderAdd(values, number(double(v)));
        }
        prPdfBuilderAddEntry(values, "QuadPoints", prPdfBuilderEnd(values));
        prPdfBuilderAddEntry(values, "Border", numbers(values, kNoBorder));
        prPdfBuilderAddEntry(values, "F", prPdfValueFromInteger(4));
        prPdfBuilderAddEntry(values, "P", prPdfValueFromReference(p.pages.data[page].object));
        prPdfBuilderAddEntry(values, "StructParent", prPdfValueFromInteger(key));
        PrStringView contents = alt.size != 0 ? alt : desc.uri.size != 0 ? desc.uri : desc.title;
        prPdfBuilderAddEntry(values, "Contents", prPdfBuilderEncodeText(values, contents));
        if (desc.uri.size != 0) {
            prPdfBuilderBeginDictionary(values);
            prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("Action"));
            prPdfBuilderAddEntry(values, "S", prPdfValueFromName("URI"));
            prPdfBuilderAddEntry(values, "URI", prPdfBuilderCopyString(values, prStringBytes(desc.uri)));
            prPdfBuilderAddEntry(values, "A", prPdfBuilderEnd(values));
        } else if (target != kHashMissing) {
            prPdfBuilderAddEntry(values, "A", goToMark(p, s, target));
        } else {
            prPdfBuilderAddEntry(values, "Dest", pageDestination(p, targetPage, desc.destination.point));
        }
        writeDictionary(p, annotation);
        p.pages.data[page].annotations.push(annotation);
        s.annotations.push(LinkAnnotation{annotation, page});
        while (s.annotationParents.count <= key)
            s.annotationParents.push(kNoObject);
        s.annotationParents.data[key] = s.elements.data[node];
    }
    rects.reset();
    marks.reset();
}

// Adds the PrintField attributes of a form field (ISO 32000-2, 14.8.5.6) to the dictionary that the builder has open:
// the kind of field that its role is, whether it is checked, and its name, which the field's content need not show.
void addPrintField(PrPdfBuilder* values, const PrSemanticNodeDesc& desc) {
    PrStringView role;
    switch (desc.role) {
        case PrSemanticRole_Radio:
        case PrSemanticRole_MenuItemRadio: role = "rb"; break;
        case PrSemanticRole_Checkbox:
        case PrSemanticRole_MenuItemCheckbox:
        case PrSemanticRole_Switch: role = "cb"; break;
        case PrSemanticRole_Button: role = "pb"; break;
        case PrSemanticRole_Textbox:
        case PrSemanticRole_Searchbox:
        case PrSemanticRole_Combobox:
        case PrSemanticRole_SpinButton: role = "tv"; break;
        case PrSemanticRole_Listbox: role = "lb"; break;
        default: break;
    }
    bool checkable = (desc.states & PrSemanticStateFlag_Checkable) != 0;
    if (role.size == 0 && !checkable && desc.name.size == 0)
        return;
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "O", prPdfValueFromName("PrintField"));
    if (role.size != 0)
        prPdfBuilderAddEntry(values, "Role", prPdfValueFromName(role));
    if (checkable) {
        PrStringView checked = "off";
        if ((desc.states & PrSemanticStateFlag_Mixed) != 0)
            checked = "neutral";
        else if ((desc.states & PrSemanticStateFlag_Checked) != 0)
            checked = "on";
        prPdfBuilderAddEntry(values, "Checked", prPdfValueFromName(checked));
    }
    if (desc.name.size != 0)
        prPdfBuilderAddEntry(values, "Desc", prPdfBuilderEncodeText(values, desc.name));
    prPdfBuilderAddEntry(values, "A", prPdfBuilderEnd(values));
}

// A run of a list's children, [start, end) by index, that are neither items nor its caption, and the item and its body
// that the writer makes to hold them.
struct StrayRun {
    uint32_t start;
    uint32_t end;
    PrPdfReference item;
    PrPdfReference body;
};

// Appends the runs of the list's children that are neither items nor captions, nor lists, whose content shows or that
// are structure, each with the item and body reserved to hold it.
void strayRuns(PdfWriter& p, const PdfStructure& s, PrSemanticNode list, RawArray<StrayRun>& out) {
    uint32_t count = prSemanticTreeItemCount(p.semantics, list);
    uint32_t start = kHashMissing;
    bool shows = false;
    for (uint32_t i = 0; i <= count; ++i) {
        bool strays = false;
        if (i < count) {
            PrSemanticItem item = prSemanticTreeItem(p.semantics, list, i);
            if (item.node == kPrSemanticNodeNone) {
                strays = true;
                shows = shows || firstMarkOf(p, s, item.key) != kHashMissing;
            } else {
                PrSemanticNodeDesc child = writtenDesc(p, item.node);
                PrSemanticStructure type = prSemanticNodeStructure(&child);
                strays = type != PrSemanticStructure_LI && type != PrSemanticStructure_Caption &&
                    type != PrSemanticStructure_L;
                shows = shows || strays;
            }
        }
        if (strays && start == kHashMissing)
            start = i;
        if (!strays && start != kHashMissing) {
            if (shows) {
                out.push(StrayRun{
                    .start = start,
                    .end = i,
                    .item = prPdfWriterReserve(p.file),
                    .body = prPdfWriterReserve(p.file),
                });
            }
            start = kHashMissing;
            shows = false;
        }
    }
}

// Writes the structure element of `node`, and before it the elements of its descendants and the annotations of its
// links. A form field's element holds the content of its descendants, which have no elements (planNode).
void writeElement(PdfWriter& p, PdfStructure& s, PrSemanticNode node, PrPdfReference parent) {
    PrSemanticNodeDesc desc = writtenDesc(p, node);
    PrSemanticStructure type = prSemanticNodeStructure(&desc);
    PrStringView alt = altOf(desc, type);
    bool field = type == PrSemanticStructure_Form;
    uint32_t count = prSemanticTreeItemCount(p.semantics, node);
    PrPdfReference element = s.elements.data[node];
    PrPdfBuilder* values = p.values;
    // A list holds items and a caption (ISO/TS 32005, Table 5). Each run of a list's children that are neither, its own
    // content among them, is written as the body of an item of its own, as a reader that walks the list's items finds
    // it (strayRuns).
    RawArray<StrayRun> stray;
    if (type == PrSemanticStructure_L)
        strayRuns(p, s, node, stray);
    for (uint32_t i = 0, run = 0; i < count && !field; ++i) {
        PrSemanticItem item = prSemanticTreeItem(p.semantics, node, i);
        while (run < stray.count && stray.data[run].end <= i)
            ++run;
        bool held = run < stray.count && stray.data[run].start <= i;
        if (item.node != kPrSemanticNodeNone)
            writeElement(p, s, item.node, held ? stray.data[run].body : element);
    }
    auto addMark = [&](uint32_t mark, PrPdfReference owner, uint32_t ownerPage) {
        const PdfMark& m = p.marks.data[mark];
        s.parents.data[mark] = owner;
        if (m.stream.number == kPrPdfObjectNone && m.page == ownerPage) {
            prPdfBuilderAdd(values, prPdfValueFromInteger(m.mcid));
            return;
        }
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("MCR"));
        prPdfBuilderAddEntry(values, "Pg", prPdfValueFromReference(p.pages.data[m.page].object));
        if (m.stream.number != kPrPdfObjectNone)
            prPdfBuilderAddEntry(values, "Stm", prPdfValueFromReference(m.stream));
        prPdfBuilderAddEntry(values, "MCID", prPdfValueFromInteger(m.mcid));
        prPdfBuilderAdd(values, prPdfBuilderEnd(values));
    };
    for (uint32_t r = 0; r < stray.count; ++r) {
        const StrayRun& run = stray.data[r];
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("StructElem"));
        prPdfBuilderAddEntry(values, "S", prPdfValueFromName("LI"));
        prPdfBuilderAddEntry(values, "NS", prPdfValueFromReference(p.namespaceObject));
        prPdfBuilderAddEntry(values, "P", prPdfValueFromReference(element));
        prPdfBuilderBeginArray(values);
        prPdfBuilderAdd(values, prPdfValueFromReference(run.body));
        prPdfBuilderAddEntry(values, "K", prPdfBuilderEnd(values));
        writeDictionary(p, run.item);
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("StructElem"));
        prPdfBuilderAddEntry(values, "S", prPdfValueFromName("LBody"));
        prPdfBuilderAddEntry(values, "NS", prPdfValueFromReference(p.namespaceObject));
        prPdfBuilderAddEntry(values, "P", prPdfValueFromReference(run.item));
        prPdfBuilderBeginArray(values);
        for (uint32_t i = run.start; i < run.end; ++i) {
            PrSemanticItem item = prSemanticTreeItem(p.semantics, node, i);
            if (item.node != kPrSemanticNodeNone)
                prPdfBuilderAdd(values, prPdfValueFromReference(s.elements.data[item.node]));
            else
                eachMark(p, s, item.key, [&](uint32_t mark) { addMark(mark, run.body, kHashMissing); });
        }
        prPdfBuilderAddEntry(values, "K", prPdfBuilderEnd(values));
        writeDictionary(p, run.body);
    }
    uint32_t firstAnnotation = s.annotations.count;
    if (type == PrSemanticStructure_Link)
        writeLinkAnnotations(p, s, node);
    // The empty cells that end a row of a regular table (planTable).
    RawArray<PrPdfReference> padding;
    if (type == PrSemanticStructure_TR) {
        for (uint32_t i = 0; i < s.padding.data[node]; ++i) {
            PrPdfReference cell = prPdfWriterReserve(p.file);
            prPdfBuilderBeginDictionary(values);
            prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("StructElem"));
            prPdfBuilderAddEntry(values, "S", prPdfValueFromName("TD"));
            prPdfBuilderAddEntry(values, "NS", prPdfValueFromReference(p.namespaceObject));
            prPdfBuilderAddEntry(values, "P", prPdfValueFromReference(element));
            writeDictionary(p, cell);
            padding.push(cell);
        }
    }
    // The page of the element's first content, which /Pg names.
    uint32_t page = s.firstMark.data[node] != kHashMissing ? p.marks.data[s.firstMark.data[node]].page : kHashMissing;
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("StructElem"));
    prPdfBuilderAddEntry(values, "S", prPdfValueFromName(prSemanticNodeStructureName(&desc)));
    if (!prSemanticStructureIsLegacy(type))
        prPdfBuilderAddEntry(values, "NS", prPdfValueFromReference(p.namespaceObject));
    prPdfBuilderAddEntry(values, "P", prPdfValueFromReference(parent));
    if (page != kHashMissing)
        prPdfBuilderAddEntry(values, "Pg", prPdfValueFromReference(p.pages.data[page].object));
    if (alt.size != 0)
        prPdfBuilderAddEntry(values, "Alt", prPdfBuilderEncodeText(values, alt));
    if (desc.actualText.size != 0)
        prPdfBuilderAddEntry(values, "ActualText", prPdfBuilderEncodeText(values, desc.actualText));
    if (desc.expansion.size != 0)
        prPdfBuilderAddEntry(values, "E", prPdfBuilderEncodeText(values, desc.expansion));
    if (desc.language.size != 0)
        prPdfBuilderAddEntry(values, "Lang", prPdfBuilderEncodeText(values, desc.language));
    if (desc.title.size != 0)
        prPdfBuilderAddEntry(values, "T", prPdfBuilderEncodeText(values, desc.title));
    if (s.headed.data[node])
        prPdfBuilderAddEntry(values, "ID", headerId(values, node));
    if (type == PrSemanticStructure_Table && desc.description.size != 0) {
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderAddEntry(values, "O", prPdfValueFromName("Table"));
        prPdfBuilderAddEntry(values, "Summary", prPdfBuilderEncodeText(values, desc.description));
        prPdfBuilderAddEntry(values, "A", prPdfBuilderEnd(values));
    }
    if (type == PrSemanticStructure_L && isDescriptionList(p, node)) {
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderAddEntry(values, "O", prPdfValueFromName("List"));
        prPdfBuilderAddEntry(values, "ListNumbering", prPdfValueFromName("Description"));
        prPdfBuilderAddEntry(values, "A", prPdfBuilderEnd(values));
    }
    if (field)
        addPrintField(values, desc);
    // The header cells that have elements of their own, which a cell's Headers can name.
    uint32_t headerCount = 0;
    const PrSemanticNode* headers = prSemanticTreeNodeHeaders(p.semantics, node, &headerCount);
    uint32_t namedHeaders = 0;
    for (uint32_t i = 0; i < headerCount; ++i)
        namedHeaders += s.headed.data[headers[i]] ? 1 : 0;
    // A cell of a table's row spans what its table's grid gives it, and another cell what its producer gave it.
    bool cell = isCell(type);
    if (cell && s.columnSpans.data[node] != 0) {
        desc.rowSpan = s.rowSpans.data[node];
        desc.columnSpan = s.columnSpans.data[node];
    }
    bool spans = desc.rowSpan > 1 || desc.columnSpan > 1;
    if (cell && (desc.headerScope != PrSemanticScope_None || spans || namedHeaders != 0)) {
        constexpr PrStringView kScopes[] = {"", "Row", "Column", "Both"};
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderAddEntry(values, "O", prPdfValueFromName("Table"));
        if (type == PrSemanticStructure_TH && desc.headerScope != PrSemanticScope_None)
            prPdfBuilderAddEntry(values, "Scope", prPdfValueFromName(kScopes[desc.headerScope]));
        if (desc.rowSpan > 1)
            prPdfBuilderAddEntry(values, "RowSpan", prPdfValueFromInteger(desc.rowSpan));
        if (desc.columnSpan > 1)
            prPdfBuilderAddEntry(values, "ColSpan", prPdfValueFromInteger(desc.columnSpan));
        if (namedHeaders != 0) {
            prPdfBuilderBeginArray(values);
            for (uint32_t i = 0; i < headerCount; ++i) {
                if (s.headed.data[headers[i]])
                    prPdfBuilderAdd(values, headerId(values, headers[i]));
            }
            prPdfBuilderAddEntry(values, "Headers", prPdfBuilderEnd(values));
        }
        prPdfBuilderAddEntry(values, "A", prPdfBuilderEnd(values));
    }
    // The kids: the elements of the node's children, and the marked-content sequences of its keys, in order, each run
    // of a list's stray children as its item, or a field's content in reading order, then the annotations of its links,
    // then the cells that pad a row.
    auto addOwnMark = [&](uint32_t mark) { addMark(mark, element, page); };
    prPdfBuilderBeginArray(values);
    if (field) {
        eachContentMark(p, s, node, addOwnMark);
    } else {
        for (uint32_t i = 0, run = 0; i < count; ++i) {
            if (run < stray.count && stray.data[run].start == i) {
                prPdfBuilderAdd(values, prPdfValueFromReference(stray.data[run].item));
                i = stray.data[run++].end - 1;
                continue;
            }
            PrSemanticItem item = prSemanticTreeItem(p.semantics, node, i);
            if (item.node != kPrSemanticNodeNone)
                prPdfBuilderAdd(values, prPdfValueFromReference(s.elements.data[item.node]));
            else
                eachMark(p, s, item.key, addOwnMark);
        }
    }
    for (uint32_t i = firstAnnotation; i < s.annotations.count; ++i) {
        const LinkAnnotation& annotation = s.annotations.data[i];
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("OBJR"));
        prPdfBuilderAddEntry(values, "Obj", prPdfValueFromReference(annotation.object));
        prPdfBuilderAddEntry(values, "Pg", prPdfValueFromReference(p.pages.data[annotation.page].object));
        prPdfBuilderAdd(values, prPdfBuilderEnd(values));
    }
    for (uint32_t i = 0; i < padding.count; ++i)
        prPdfBuilderAdd(values, prPdfValueFromReference(padding.data[i]));
    prPdfBuilderAddEntry(values, "K", prPdfBuilderEnd(values));
    writeDictionary(p, element);
    padding.reset();
    stray.reset();
}

// Returns the level of a heading, of the H or Hn type, which is 2 for one without a level (wai-aria-1.2/#heading), or
// zero for a node that is no heading.
uint32_t headingLevel(const PrSemanticNodeDesc& desc) {
    PrSemanticStructure type = prSemanticNodeStructure(&desc);
    if (type != PrSemanticStructure_H && type != PrSemanticStructure_Hn)
        return 0;
    return desc.level != 0 ? desc.level : 2;
}

// Writes the outline of the headings, nested by level (ISO 32000-2, 12.3.3). Returns the outline's object, or kNoObject
// if the document has no headings.
PrPdfReference writeOutline(PdfWriter& p, const PdfStructure& s) {
    // The headings in reading order, with their levels.
    RawArray<uint32_t> headings;
    RawArray<uint32_t> levels;
    for (uint32_t node = 0; node < prSemanticTreeNodeCount(p.semantics); ++node) {
        PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(p.semantics, node);
        uint32_t level = headingLevel(desc);
        if (level != 0 && s.firstMark.data[node] != kHashMissing) {
            headings.push(node);
            levels.push(level);
        }
    }
    // Nodes are numbered as their producer appended them, which for a tree built in reading order is reading order.
    if (headings.count == 0) {
        headings.reset();
        levels.reset();
        return kNoObject;
    }
    PrPdfReference root = prPdfWriterReserve(p.file);
    RawArray<PrPdfReference> objects;
    for (uint32_t i = 0; i < headings.count; ++i)
        objects.push(prPdfWriterReserve(p.file));
    // Each item's parent is the nearest earlier heading of a lower level, which is on the stack of open items when the
    // item is reached. Siblings and children are chained as they are found, and the root's are at index `rootItem`.
    uint32_t rootItem = headings.count;
    RawArray<uint32_t> parents;             // by item: its parent item, or kHashMissing for the root
    RawArray<uint32_t> previous;            // by item: its previous sibling, or kHashMissing
    RawArray<uint32_t> next;                // by item: its next sibling, or kHashMissing
    RawArray<uint32_t> firstChild;          // by item: its first child, or kHashMissing
    RawArray<uint32_t> lastChild;           // by item: its last child, or kHashMissing
    RawArray<uint32_t> childCount;          // by item
    RawArray<uint32_t> open;                // the items that a later item may be a child of, deepest last
    for (uint32_t i = 0; i <= headings.count; ++i) {
        firstChild.push(kHashMissing);
        lastChild.push(kHashMissing);
        childCount.push(0);
    }
    for (uint32_t i = 0; i < headings.count; ++i) {
        while (open.count != 0 && levels.data[open.last()] >= levels.data[i])
            open.pop();
        uint32_t parent = open.count != 0 ? open.last() : kHashMissing;
        uint32_t holder = parent != kHashMissing ? parent : rootItem;
        parents.push(parent);
        previous.push(lastChild.data[holder]);
        next.push(kHashMissing);
        if (lastChild.data[holder] != kHashMissing)
            next.data[lastChild.data[holder]] = i;
        else
            firstChild.data[holder] = i;
        lastChild.data[holder] = i;
        childCount.data[holder] += 1;
        open.push(i);
    }
    PrPdfBuilder* values = p.values;
    for (uint32_t i = 0; i < headings.count; ++i) {
        PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(p.semantics, headings.data[i]);
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderAddEntry(values, "Title", prPdfBuilderEncodeText(values, desc.title));
        PrPdfReference parent = parents.data[i] == kHashMissing ? root : objects.data[parents.data[i]];
        prPdfBuilderAddEntry(values, "Parent", prPdfValueFromReference(parent));
        if (previous.data[i] != kHashMissing)
            prPdfBuilderAddEntry(values, "Prev", prPdfValueFromReference(objects.data[previous.data[i]]));
        if (next.data[i] != kHashMissing)
            prPdfBuilderAddEntry(values, "Next", prPdfValueFromReference(objects.data[next.data[i]]));
        if (childCount.data[i] != 0) {
            prPdfBuilderAddEntry(values, "First", prPdfValueFromReference(objects.data[firstChild.data[i]]));
            prPdfBuilderAddEntry(values, "Last", prPdfValueFromReference(objects.data[lastChild.data[i]]));
            prPdfBuilderAddEntry(values, "Count", prPdfValueFromInteger(childCount.data[i]));
        }
        prPdfBuilderAddEntry(values, "A", goToMark(p, s, s.firstMark.data[headings.data[i]]));
        writeDictionary(p, objects.data[i]);
    }
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("Outlines"));
    prPdfBuilderAddEntry(values, "First", prPdfValueFromReference(objects.data[firstChild.data[rootItem]]));
    prPdfBuilderAddEntry(values, "Last", prPdfValueFromReference(objects.data[lastChild.data[rootItem]]));
    prPdfBuilderAddEntry(values, "Count", prPdfValueFromInteger(childCount.data[rootItem]));
    writeDictionary(p, root);
    headings.reset();
    levels.reset();
    objects.reset();
    parents.reset();
    previous.reset();
    next.reset();
    firstChild.reset();
    lastChild.reset();
    childCount.reset();
    open.reset();
    return root;
}

// Writes the namespaces of the structure types (ISO 32000-2, 14.7.4): PDF 2.0's, which every element that is not of PDF
// 1.7's alone names, and PDF 1.7's, which PDF 2.0's types that PDF 1.7 lacks map to.
void writeNamespaces(PdfWriter& p) {
    PrPdfBuilder* values = p.values;
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("Namespace"));
    prPdfBuilderAddEntry(values, "NS", prPdfValueFromString(prStringBytes(kNamespace1)));
    writeDictionary(p, p.legacyNamespace);
    // The types of PDF 2.0 that PDF 1.7 lacks map to the nearest of PDF 1.7's (ISO 32000-2, 14.8.6), for a reader that
    // knows only those.
    struct Mapped {
        PrStringView from;
        PrStringView to;
    };
    static const Mapped kMapped[] = {
        {"DocumentFragment", "Div"}, {"Aside", "Div"}, {"Title", "P"}, {"FENote", "Note"}, {"Sub", "Span"},
        {"Em", "Span"}, {"Strong", "Span"},
    };
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("Namespace"));
    prPdfBuilderAddEntry(values, "NS", prPdfValueFromString(prStringBytes(kNamespace2)));
    prPdfBuilderBeginDictionary(values);
    for (const Mapped& m : kMapped) {
        prPdfBuilderBeginArray(values);
        prPdfBuilderAdd(values, prPdfValueFromName(m.to));
        prPdfBuilderAdd(values, prPdfValueFromReference(p.legacyNamespace));
        prPdfBuilderAddEntry(values, m.from, prPdfBuilderEnd(values));
    }
    prPdfBuilderAddEntry(values, "RoleMapNS", prPdfBuilderEnd(values));
    writeDictionary(p, p.namespaceObject);
}

// Writes the structure tree, its parent tree and the outline. Returns the structure tree root's object, and the
// outline's through `outline`.
PrPdfReference writeStructure(PdfWriter& p, PrPdfReference* outline) {
    PdfStructure s{.accessible = true};
    uint32_t nodes = prSemanticTreeNodeCount(p.semantics);
    PrPdfReference root = prPdfWriterReserve(p.file);
    s.holders.resize(nodes);
    s.rowSpans.resizeZeroed(nodes);
    s.columnSpans.resizeZeroed(nodes);
    s.padding.resizeZeroed(nodes);
    planNode(p, s, kPrSemanticRoot, kPrSemanticRoot);
    p.accessible = s.accessible;
    // Each node that holds its content has an element, and the others share their holders' elements.
    s.elements.resize(nodes);
    for (uint32_t i = 0; i < nodes; ++i)
        s.elements.data[i] = s.holders.data[i] == i ? prPdfWriterReserve(p.file) : kNoObject;
    for (uint32_t i = 0; i < nodes; ++i)
        s.elements.data[i] = s.elements.data[s.holders.data[i]];
    s.parents.resize(p.marks.count);
    for (uint32_t i = 0; i < p.marks.count; ++i)
        s.parents.data[i] = kNoObject;
    chainMarks(p, s);
    s.firstMark.resize(nodes);
    for (uint32_t i = 0; i < nodes; ++i)
        s.firstMark.data[i] = kHashMissing;
    findFirstMark(p, s, kPrSemanticRoot);
    // The header cells that cells name, which have IDs.
    s.headed.resize(nodes);
    for (uint32_t i = 0; i < nodes; ++i)
        s.headed.data[i] = false;
    bool identified = false;
    for (uint32_t node = 0; node < nodes; ++node) {
        uint32_t count = 0;
        const PrSemanticNode* headers = prSemanticTreeNodeHeaders(p.semantics, node, &count);
        if (s.holders.data[node] != node)
            continue;
        for (uint32_t i = 0; i < count; ++i) {
            if (s.holders.data[headers[i]] == headers[i]) {
                s.headed.data[headers[i]] = true;
                identified = true;
            }
        }
    }
    p.namespaceObject = prPdfWriterReserve(p.file);
    p.legacyNamespace = prPdfWriterReserve(p.file);
    writeNamespaces(p);
    writeElement(p, s, kPrSemanticRoot, root);
    // The parent tree: for each stream, its elements by marked-content id, and for each annotation, its element.
    PrPdfBuilder* values = p.values;
    const PrPdfValue namespaces[2] = {
        prPdfValueFromReference(p.namespaceObject),
        prPdfValueFromReference(p.legacyNamespace),
    };
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("StructTreeRoot"));
    prPdfBuilderAddEntry(values, "K", prPdfValueFromReference(s.elements.data[kPrSemanticRoot]));
    prPdfBuilderAddEntry(values, "Namespaces", prPdfValueFromArray(namespaces, 2));
    // The ID tree (ISO 32000-2, 14.7.2), a name tree of one node whose names sort as their nodes do.
    if (identified) {
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderBeginArray(values);
        for (uint32_t node = 0; node < nodes; ++node) {
            if (!s.headed.data[node])
                continue;
            prPdfBuilderAdd(values, headerId(values, node));
            prPdfBuilderAdd(values, prPdfValueFromReference(s.elements.data[node]));
        }
        prPdfBuilderAddEntry(values, "Names", prPdfBuilderEnd(values));
        prPdfBuilderAddEntry(values, "IDTree", prPdfBuilderEnd(values));
    }
    // The marks by their key in the parent tree, in the order that they were drawn.
    RawArray<uint32_t> keyStart;
    RawArray<uint32_t> byKey;
    keyStart.resize(p.nextStructParents + 1);
    for (uint32_t key = 0; key <= p.nextStructParents; ++key)
        keyStart.data[key] = 0;
    for (uint32_t m = 0; m < p.marks.count; ++m)
        keyStart.data[p.marks.data[m].structParents + 1] += 1;
    for (uint32_t key = 0; key < p.nextStructParents; ++key)
        keyStart.data[key + 1] += keyStart.data[key];
    byKey.resize(p.marks.count);
    for (uint32_t m = 0; m < p.marks.count; ++m)
        byKey.data[keyStart.data[p.marks.data[m].structParents]++] = m;
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderBeginArray(values);
    for (uint32_t key = 0; key < p.nextStructParents; ++key) {
        prPdfBuilderAdd(values, prPdfValueFromInteger(key));
        PrPdfReference link = key < s.annotationParents.count ? s.annotationParents.data[key] : kNoObject;
        if (link.number != kPrPdfObjectNone) {
            prPdfBuilderAdd(values, prPdfValueFromReference(link));
            continue;
        }
        prPdfBuilderBeginArray(values);
        uint32_t next = 0;
        // The counting above left each key's start at the start of the next key's marks.
        for (uint32_t at = key != 0 ? keyStart.data[key - 1] : 0; at < keyStart.data[key]; ++at) {
            uint32_t m = byKey.data[at];
            const PdfMark& mark = p.marks.data[m];
            for (; next < mark.mcid; ++next)
                prPdfBuilderAdd(values, prPdfValueNull());
            PrPdfReference parent = s.parents.data[m];
            prPdfBuilderAdd(values,
                parent.number != kPrPdfObjectNone ? prPdfValueFromReference(parent) : prPdfValueNull());
            ++next;
        }
        prPdfBuilderAdd(values, prPdfBuilderEnd(values));
    }
    prPdfBuilderAddEntry(values, "Nums", prPdfBuilderEnd(values));
    prPdfBuilderAddEntry(values, "ParentTree", prPdfBuilderEnd(values));
    prPdfBuilderAddEntry(values, "ParentTreeNextKey", prPdfValueFromInteger(p.nextStructParents));
    writeDictionary(p, root);
    *outline = writeOutline(p, s);
    s.holders.reset();
    s.elements.reset();
    s.firstMark.reset();
    s.headed.reset();
    s.rowSpans.reset();
    s.columnSpans.reset();
    s.padding.reset();
    s.parents.reset();
    s.annotations.reset();
    s.annotationParents.reset();
    s.keyFirstMark.reset();
    s.nextMark.reset();
    keyStart.reset();
    byKey.reset();
    return root;
}

// Collects the keys that the structure names, and the node of each.
void indexKeys(PdfWriter& p) {
    p.keys.clear();
    p.keyNodes.clear();
    p.keyIndex.clear();
    if (p.semantics == nullptr)
        return;
    for (uint32_t node = 0; node < prSemanticTreeNodeCount(p.semantics); ++node) {
        uint32_t count = prSemanticTreeItemCount(p.semantics, node);
        for (uint32_t i = 0; i < count; ++i) {
            PrSemanticItem item = prSemanticTreeItem(p.semantics, node, i);
            uint64_t key = item.key;
            if (item.node != kPrSemanticNodeNone ||
                    p.keyIndex.find(key, [&](uint32_t at) { return p.keys.data[at]; }) != kHashMissing)
                continue;
            p.keyIndex.insert(key, p.keys.count);
            p.keys.push(key);
            p.keyNodes.push(node);
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// The document

// Appends `text` as the content of an XML element, escaping the characters that markup would read.
void xmlText(PrTextBuffer& out, PrStringView text) {
    for (size_t i = 0; i < text.size; ++i) {
        char c = text.data[i];
        if (c == '&')
            prTextBufferAppend(&out, "&amp;");
        else if (c == '<')
            prTextBufferAppend(&out, "&lt;");
        else if (c == '>')
            prTextBufferAppend(&out, "&gt;");
        else
            prTextBufferAppendChar(&out, c);
    }
}

// Writes the document's metadata as an XMP packet (ISO 32000-2, 14.3.2), and returns its object. The packet gives the
// title, the format, its claim of PDF/UA-2 if it makes it (ISO 14289-2, 5), and its claim of PDF/A-4 if it is archival
// (ISO 19005-4, 6.7.3), which is of no level, as the writer embeds no files. It is written as it is, not compressed, so
// that a reader that scans the file for XMP finds it.
PrPdfReference writeMetadata(PdfWriter& p) {
    PrTextBuffer xmp{};
    prTextBufferAppend(&xmp, "<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>\n"
        "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">\n"
        "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n"
        "<rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
        "xmlns:pdf=\"http://ns.adobe.com/pdf/1.3/\" xmlns:pdfuaid=\"http://www.aiim.org/pdfua/ns/id/\" "
        "xmlns:pdfaid=\"http://www.aiim.org/pdfa/ns/id/\">\n"
        "<dc:format>application/pdf</dc:format>\n");
    if (p.document.title.size != 0) {
        prTextBufferAppend(&xmp, "<dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">");
        xmlText(xmp, p.document.title);
        prTextBufferAppend(&xmp, "</rdf:li></rdf:Alt></dc:title>\n");
    }
    if (p.document.language.size != 0) {
        prTextBufferAppend(&xmp, "<dc:language><rdf:Bag><rdf:li>");
        xmlText(xmp, p.document.language);
        prTextBufferAppend(&xmp, "</rdf:li></rdf:Bag></dc:language>\n");
    }
    prTextBufferAppend(&xmp, "<pdf:Producer>Prax</pdf:Producer>\n");
    if (universallyAccessible(p))
        prTextBufferAppend(&xmp, "<pdfuaid:part>2</pdfuaid:part>\n<pdfuaid:rev>2024</pdfuaid:rev>\n");
    if (p.options.archival)
        prTextBufferAppend(&xmp, "<pdfaid:part>4</pdfaid:part>\n<pdfaid:rev>2020</pdfaid:rev>\n");
    prTextBufferAppend(&xmp, "</rdf:Description>\n</rdf:RDF>\n</x:xmpmeta>\n<?xpacket end=\"w\"?>");
    PrPdfReference object = prPdfWriterReserve(p.file);
    const PrPdfEntry entries[2] = {{"Type", prPdfValueFromName("Metadata")}, {"Subtype", prPdfValueFromName("XML")}};
    // A stream value's data is written as it is, already encoded by the filters that its dictionary names: none.
    PrPdfStream stream{
        .dictionary = prPdfValueFromEntries(entries, 2),
        .data = prStringBytes(prTextBufferView(&xmp)),
        .offset = kPrPdfOffsetNone,
    };
    PrPdfValue value = prPdfValueFromStream(&stream);
    prPdfWriterWriteObject(p.file, object, &value);
    prTextBufferReset(&xmp);
    return object;
}

// Adds resources to the dictionary that the builder has open: the object that `objectAt` gives for each index below
// `count`, named as resourceName names it, unless it is kNoObject.
template <typename Fn>
void addResources(PrPdfBuilder* values, char prefix, uint32_t count, Fn objectAt) {
    for (uint32_t i = 0; i < count; ++i) {
        PrPdfReference object = objectAt(i);
        if (object.number == kPrPdfObjectNone)
            continue;
        char buffer[kResourceNameMaxBytes];
        prPdfBuilderAddEntry(values, resourceName(buffer, prefix, i), prPdfValueFromReference(object));
    }
}

// Closes the dictionary of resources that the builder has open, and adds it to the one around it as `key` unless it is
// empty.
void endResources(PrPdfBuilder* values, PrStringView key) {
    PrPdfValue resources = prPdfBuilderEnd(values);
    if (resources.count != 0)
        prPdfBuilderAddEntry(values, key, resources);
}

// Writes the resources that every page and form shares. A font without a subset draws its glyphs as outlines, and is no
// resource.
void writeResources(PdfWriter& p) {
    PrPdfBuilder* values = p.values;
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderBeginDictionary(values);
    addResources(values, 'F', p.fonts.count, [&](uint32_t i) { return p.fonts.data[i].object; });
    endResources(values, "Font");
    prPdfBuilderBeginDictionary(values);
    addResources(values, 'I', p.images.count, [&](uint32_t i) { return p.images.data[i].object; });
    addResources(values, 'X', p.forms.count, [&](uint32_t i) { return p.forms.data[i]; });
    endResources(values, "XObject");
    prPdfBuilderBeginDictionary(values);
    addResources(values, 'G', p.states.count, [&](uint32_t i) { return p.states.data[i].object; });
    endResources(values, "ExtGState");
    prPdfBuilderBeginDictionary(values);
    addResources(values, 'P', p.patterns.count, [&](uint32_t i) { return p.patterns.data[i]; });
    endResources(values, "Pattern");
    writeDictionary(p, p.resources);
}

// Writes the pages, each with its annotations, and the page tree.
void writePages(PdfWriter& p) {
    PrPdfBuilder* values = p.values;
    for (uint32_t i = 0; i < p.pages.count; ++i) {
        const WrittenPage& page = p.pages.data[i];
        const double mediaBox[4] = {0, 0, double(page.extent.x) * kPointsPerPx, double(page.extent.y) * kPointsPerPx};
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("Page"));
        prPdfBuilderAddEntry(values, "Parent", prPdfValueFromReference(p.pageTree));
        prPdfBuilderAddEntry(values, "MediaBox", numbers(values, mediaBox));
        addBox(p, "BleedBox", page, page.bleed);
        addBox(p, "TrimBox", page, page.trim);
        prPdfBuilderAddEntry(values, "Resources", prPdfValueFromReference(p.resources));
        prPdfBuilderAddEntry(values, "Contents", prPdfValueFromReference(page.content));
        if (tagged(p)) {
            prPdfBuilderAddEntry(values, "StructParents", prPdfValueFromInteger(page.structParents));
            prPdfBuilderAddEntry(values, "Tabs", prPdfValueFromName("S"));
        }
        if (page.annotations.count != 0) {
            prPdfBuilderBeginArray(values);
            for (uint32_t k = 0; k < page.annotations.count; ++k)
                prPdfBuilderAdd(values, prPdfValueFromReference(page.annotations.data[k]));
            prPdfBuilderAddEntry(values, "Annots", prPdfBuilderEnd(values));
        }
        writeDictionary(p, page.object);
    }
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("Pages"));
    prPdfBuilderBeginArray(values);
    for (uint32_t i = 0; i < p.pages.count; ++i)
        prPdfBuilderAdd(values, prPdfValueFromReference(p.pages.data[i].object));
    prPdfBuilderAddEntry(values, "Kids", prPdfBuilderEnd(values));
    prPdfBuilderAddEntry(values, "Count", prPdfValueFromInteger(p.pages.count));
    writeDictionary(p, p.pageTree);
}

void resetDocument(PdfWriter& p) {
    for (uint32_t i = 0; i < p.fonts.count; ++i) {
        PdfFont& f = p.fonts.data[i];
        prFontRelease(f.font);
        f.used.reset();
        f.widths.reset();
        f.unicodeStart.reset();
        f.unicodeSize.reset();
        f.clusterStart.reset();
        f.clusterSize.reset();
        prTextBufferReset(&f.unicode);
    }
    for (uint32_t i = 0; i < p.pages.count; ++i)
        p.pages.data[i].annotations.reset();
    p.fonts.clear();
    p.fontIndex.clear();
    p.images.clear();
    p.imageIndex.clear();
    p.states.clear();
    p.patterns.clear();
    p.forms.clear();
    p.pages.clear();
    p.marks.clear();
    p.openMarks.clear();
    prPdfWriterDestroy(p.file);
    p.file = nullptr;
}

void destroyWriter(PrDrawWriter* writer) {
    PdfWriter* p = static_cast<PdfWriter*>(writer);
    resetDocument(*p);
    drawSharedWalkerReset(p->walker);
    for (uint32_t i = 0; i < p->streams.count; ++i) {
        prTextBufferReset(&p->streams.data[i].content);
        p->streams.data[i].saved.reset();
    }
    p->streams.reset();
    prPdfBuilderDestroy(p->values);
    p->pages.reset();
    p->fonts.reset();
    p->fontIndex.reset();
    p->images.reset();
    p->imageIndex.reset();
    p->states.reset();
    p->patterns.reset();
    p->forms.reset();
    p->keys.reset();
    p->keyNodes.reset();
    p->keyIndex.reset();
    p->marks.reset();
    p->openMarks.reset();
    p->glyphStarts.reset();
    p->glyphSizes.reset();
    p->clusterSizes.reset();
    p->clusterOrder.reset();
    p->gaps.reset();
    p->shown.reset();
    p->alpha.reset();
    p->stops.reset();
    prPathDestroy(p->path);
    prMemoryFree(p);
}

void begin(PrDrawWriter* writer, const PrDrawDocumentDesc* desc) {
    PdfWriter& p = *static_cast<PdfWriter*>(writer);
    resetDocument(p);
    p.document = *desc;
    p.semantics = desc->semantics;
    p.nextStructParents = 0;
    // A writer with a codec compresses the objects that are not streams in object streams, which a cross-reference
    // stream finds (ISO 32000-2, 7.5.7 and 7.5.8).
    PrPdfWriterOptions options = prPdfWriterOptionsDefault();
    options.compress = p.options.compress;
    options.tasks = p.options.tasks;
    if (options.compress != nullptr) {
        options.xref = PrPdfXrefForm_Stream;
        options.objectStreamCapacity = kObjectStreamCapacity;
    }
    p.file = prPdfWriterCreate([](void* PR_NULLABLE context, PrByteView bytes) {
        PdfWriter& w = *static_cast<PdfWriter*>(context);
        w.document.write(w.document.context, 0, bytes);
    }, &p, &options);
    // The catalog, the page tree and the resources are numbered first.
    p.catalog = prPdfWriterReserve(p.file);
    p.pageTree = prPdfWriterReserve(p.file);
    p.resources = prPdfWriterReserve(p.file);
    indexKeys(p);
}

void addPage(PrDrawWriter* writer, const PrDrawPage* drawn) {
    PdfWriter& p = *static_cast<PdfWriter*>(writer);
    WrittenPage& page = p.pages.emplace();
    page = WrittenPage{};
    page.object = prPdfWriterReserve(p.file);
    page.content = prPdfWriterReserve(p.file);
    PrVec2 extent = drawn->extent;
    page.extent = extent;
    page.bleed = drawn->bleed;
    page.trim = drawn->trim;
    page.structParents = tagged(p) ? p.nextStructParents++ : 0;
    p.streamDepth = 0;
    PdfContentStream& s = pushStream(p);
    s.object = page.object;
    s.structParents = page.structParents;
    // The page's content is in px with y down, from its top left.
    matrix(s.content,
        PrAffine2{float(kPointsPerPx), 0, 0, -float(kPointsPerPx), 0, float(double(extent.y) * kPointsPerPx)});
    operation(s.content, PrPdfOperator_cm);
    p.openMarks.clear();
    drawSharedWalk(p.walker, drawn->list, extent);
    endArtifact(p);
    content(p);
    PdfContentStream& done = p.streams.data[0];
    prPdfWriterWriteStream(p.file, page.content, nullptr, prStringBytes(prTextBufferView(&done.content)));
    p.streamDepth = 0;
}

// Writes the output intent of an archival document (ISO 19005-4, 6.2.3), and returns it: sRGB, the space of the
// writer's device colors, as a profile that gives their meaning to a reader of the document.
PrPdfReference writeOutputIntent(PdfWriter& p) {
    uint8_t profile[1024];
    size_t size = prColorProfileWrite(PrColorSpace_Srgb, profile, sizeof(profile));
    PR_ASSERT(size != 0 && size <= sizeof(profile));
    PrPdfReference stream = prPdfWriterReserve(p.file);
    PrPdfBuilder* values = p.values;
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "N", prPdfValueFromInteger(3));
    writeStream(p, stream, PrByteView{profile, size});
    PrPdfReference intent = prPdfWriterReserve(p.file);
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("OutputIntent"));
    prPdfBuilderAddEntry(values, "S", prPdfValueFromName("GTS_PDFA1"));
    prPdfBuilderAddEntry(values, "OutputConditionIdentifier", prPdfBuilderEncodeText(values, "sRGB"));
    prPdfBuilderAddEntry(values, "Info", prPdfBuilderEncodeText(values, "sRGB"));
    prPdfBuilderAddEntry(values, "DestOutputProfile", prPdfValueFromReference(stream));
    writeDictionary(p, intent);
    return intent;
}

void end(PrDrawWriter* writer) {
    PdfWriter& p = *static_cast<PdfWriter*>(writer);
    for (uint32_t i = 0; i < p.fonts.count; ++i) {
        completeMap(p.fonts.data[i]);
        if (p.fonts.data[i].format != PrFontSubsetFormat_None)
            writeFont(p, p.fonts.data[i]);
    }
    PrPdfReference structTree = kNoObject;
    PrPdfReference outline = kNoObject;
    if (tagged(p))
        structTree = writeStructure(p, &outline);
    writePages(p);
    writeResources(p);
    // The catalog. The title is in the metadata, since PDF 2.0 deprecates the document information dictionary's /Title
    // (ISO 32000-2, 14.3.3, Table 349).
    PrPdfReference metadata = writeMetadata(p);
    PrPdfReference outputIntent = p.options.archival ? writeOutputIntent(p) : kNoObject;
    PrPdfBuilder* values = p.values;
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("Catalog"));
    prPdfBuilderAddEntry(values, "Pages", prPdfValueFromReference(p.pageTree));
    prPdfBuilderAddEntry(values, "Metadata", prPdfValueFromReference(metadata));
    if (outputIntent.number != kPrPdfObjectNone) {
        prPdfBuilderBeginArray(values);
        prPdfBuilderAdd(values, prPdfValueFromReference(outputIntent));
        prPdfBuilderAddEntry(values, "OutputIntents", prPdfBuilderEnd(values));
    }
    if (p.document.language.size != 0)
        prPdfBuilderAddEntry(values, "Lang", prPdfBuilderEncodeText(values, p.document.language));
    if (p.document.title.size != 0) {
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderAddEntry(values, "DisplayDocTitle", prPdfValueFromBoolean(true));
        prPdfBuilderAddEntry(values, "ViewerPreferences", prPdfBuilderEnd(values));
    }
    if (tagged(p)) {
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderAddEntry(values, "Marked", prPdfValueFromBoolean(true));
        prPdfBuilderAddEntry(values, "MarkInfo", prPdfBuilderEnd(values));
        prPdfBuilderAddEntry(values, "StructTreeRoot", prPdfValueFromReference(structTree));
    }
    if (outline.number != kPrPdfObjectNone) {
        prPdfBuilderAddEntry(values, "Outlines", prPdfValueFromReference(outline));
        prPdfBuilderAddEntry(values, "PageMode", prPdfValueFromName("UseOutlines"));
    }
    writeDictionary(p, p.catalog);
    // The file's identifier, which a document of PDF 2.0 has (ISO 32000-2, 14.4), is the one that the file's writer
    // makes from what precedes it.
    const PrPdfEntry trailer[1] = {{"Root", prPdfValueFromReference(p.catalog)}};
    PrPdfValue trailerValue = prPdfValueFromEntries(trailer, 1);
    prPdfWriterFinish(p.file, &trailerValue);
    prPdfWriterDestroy(p.file);
    p.file = nullptr;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrDrawWriter* prDrawPdfCreate(const PrDrawWriterOptions* PR_NULLABLE options) {
    PdfWriter* p = allocZeroed<PdfWriter>();
    p->destroyFn = destroyWriter;
    p->beginFn = begin;
    p->addPageFn = addPage;
    p->endFn = end;
    p->options = options != nullptr ? *options : prDrawWriterOptionsDefault();
    p->values = prPdfBuilderCreate();
    p->path = prPathCreate();
    DrawSharedWriterOps ops{
        .context = p,
        .knockout = true,
        .gradient = pdfGradient,
        .blendMode = pdfBlendMode,
        .fill = pdfFill,
        .stroke = pdfStroke,
        .image = pdfImage,
        .glyphs = pdfGlyphs,
        .pushClip = pdfPushClip,
        .popClip = pdfPopClip,
        .pushGroup = pdfPushGroup,
        .popGroup = pdfPopGroup,
        .pushMark = pdfPushMark,
        .popMark = pdfPopMark,
    };
    drawSharedWalkerInit(p->walker, ops, p->options.rasterizer, p->options.rasterScale);
    return p;
}
