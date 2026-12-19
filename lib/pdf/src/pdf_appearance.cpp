// The appearances made for annotations that have none (pdf/src/pdf_appearance.h).
//
// Each is a content stream, written with the operators of pr/pdf_content.h, in a form XObject whose resources hold the
// font of its text and the graphics state of its opacity and blend mode. Where the specification leaves an appearance
// open, the choices are those of pdf.js and PDFium, from which no code is taken:
//
// - A color that an annotation does not give (C) strokes black, and highlights yellow; an empty array is no color.
// - A markup annotation's border is 1 wide unless BS or Border says otherwise.
// - Ink draws each of its paths as lines through their points, with round caps and joins.
// - A highlight fills each quadrilateral of QuadPoints in the multiply blend mode, so that the text beneath shows
//   through it. An underline and a strikeout are lines 1 wide along the bottom of the quadrilateral and through its
//   middle, and a squiggly line rises and falls along its bottom every 2 units. QuadPoints are read in the order that
//   writers write them, the top edge's points first.
// - Free text draws the lines of its Contents from the top of its rectangle, in the font of its DA.
// - Variable text (12.7.4.3) is padded by 2 across and its lines are 1.35 of its size apart. A size of zero fits a
//   single line to the field, and is 12 for a field of several lines. A list box shows its options from its top index,
//   with its selected options highlighted.

#include "pdf/src/pdf_appearance.h"

#include "pr/float.h"
#include "pr/mem.h"
#include "pr/pdf_content.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/sort.h"
#include "pr/text_buffer.h"
#include "pr/utf8.h"

#include "pdf/src/pdf_document.h"
#include "pdf/src/pdf_font.h"

namespace pr_impl {

namespace {

// The distance between the lines of variable text in its size, the part of that distance below a line's baseline, and
// the padding of text in units.
constexpr double kLineFactor = 1.35;
constexpr double kLineDescent = 0.35;
constexpr double kTextPadding = 2;

// The size of text whose default appearance gives none, and of a field of several lines whose size is automatic.
constexpr double kDefaultFontSize = 12;

// The most points of a path of ink, a polygon or a polyline that are drawn.
constexpr uint32_t kMaxPoints = 1u << 16;

// The size of a line ending (Table 179) in the width of its line.
constexpr double kEndingSize = 6;

// The distance of the control points of a cubic Bézier curve that draws a quarter circle from its ends, in its radius.
constexpr double kCircleControl = 0.5522847498307936;

// The color that a list box's selected options are highlighted in, as viewers highlight them.
constexpr double kSelectedColor[3] = {0.6, 0.757, 0.855};

// The deepest that a walk up a field's parents goes.
constexpr uint32_t kMaxFieldDepth = 32;

// A color of an annotation (C and IC, and the BC and BG of a widget's MK): one component is gray, three RGB and four
// CMYK.
struct Paint {
    uint32_t count;
    double components[4];
};

// A border (12.5.4): its width, and its dash pattern, of no dashes for a solid border, or an underline.
struct Border {
    double width;
    double dashes[8];
    uint32_t dashCount;
    bool underline;
};

// A character that a font encodes: its code point, the bytes of its code, and its width at a size of one.
struct Encoded {
    uint32_t codePoint;
    uint8_t bytes[4];
    uint32_t size;
    float width;
};

// A font that text is set in: its name in the content's resources, what the resources hold for it, the font that the
// document reads, the characters that it encodes, by code point, and its ascent and descent in the em.
struct TextFont {
    PrStringView name;
    PrPdfValue value;
    const PdfFont* PR_NULLABLE font;
    RawArray<Encoded> encoded;
    double ascent;
    double descent;
};

// A default appearance (12.7.4.3): the name of its font, its size, and the color of its text.
struct DefaultAppearance {
    PrStringView font;
    double size;
    bool hasColor;
    Paint color;
};

// What an appearance is made of: its content, and the resources that it names: the font of its text, and the graphics
// state of its opacity and blend mode.
struct Maker {
    const PdfDocument& document;
    PrPdfFile* file;
    const PrPdfAnnotation& annotation;
    PrPdfBuilder* builder;
    Arena& arena;
    PrPdfDiagnostics* PR_NULLABLE diagnostics;
    PrTextBuffer content;
    TextFont text;                      // the font of the text, if `text.font` is not null
    bool hasState;
    double opacity;
    bool multiply;
};

PrPdfValue get(const Maker& m, const PrPdfValue& dictionary, PrStringView key) {
    return pdfDocumentGet(m.file, dictionary, key);
}

double numberOr(const Maker& m, const PrPdfValue& value, double fallback) {
    double number = fallback;
    return pdfDocumentNumber(m.file, value, &number) && prF64IsFinite(number) ? number : fallback;
}

// Returns the catalog's interactive form dictionary (12.7.3), or null.
PrPdfValue acroForm(const PdfDocument& document) {
    return pdfDocumentGet(document.file, document.catalog, "AcroForm");
}

// Returns the value of `key` of the field of the widget `widget`, its own or its nearest parent's (12.7.4.1).
PrPdfValue inherited(const Maker& m, const PrPdfValue& widget, PrStringView key) {
    PrPdfValue holder = widget;
    for (uint32_t depth = 0; depth < kMaxFieldDepth && holder.kind == PrPdfKind_Dictionary; ++depth) {
        PrPdfValue value = get(m, holder, key);
        if (value.kind != PrPdfKind_Null)
            return value;
        holder = get(m, holder, "Parent");
    }
    return prPdfValueNull();
}

// ---------------------------------------------------------------------------------------------------------------------
// Content

template <typename... Numbers>
void write(Maker& m, PrPdfOperator op, Numbers... numbers) {
    (prPdfContentWriteNumber(&m.content, double(numbers)), ...);
    prPdfContentWriteOperator(&m.content, op);
}

void moveTo(Maker& m, PrDVec2 p) {
    write(m, PrPdfOperator_m, p.x, p.y);
}

void lineTo(Maker& m, PrDVec2 p) {
    write(m, PrPdfOperator_l, p.x, p.y);
}

void rectangle(Maker& m, double x, double y, double width, double height) {
    write(m, PrPdfOperator_re, x, y, width, height);
}

// Reads the color of `value`, an array of 1, 3 or 4 numbers, and returns true; or returns false for any other value, an
// empty array, which is no color, among them.
bool colorOf(const Maker& m, const PrPdfValue& value, Paint* out) {
    *out = Paint{};
    if (value.kind != PrPdfKind_Array || !(value.count == 1 || value.count == 3 || value.count == 4))
        return false;
    for (uint32_t i = 0; i < value.count; ++i) {
        if (!pdfDocumentNumber(m.file, pdfDocumentItem(m.file, value, i), &out->components[i]))
            return false;
        out->components[i] = prF64Clamp(out->components[i], 0, 1);
    }
    out->count = value.count;
    return true;
}

// Reads the annotation's color C into `out`, which is `fallback` if it gives none. Returns false if it is no color: an
// empty array, or a color of no components where it gives none.
bool strokeColorOf(const Maker& m, const Paint& fallback, Paint* out) {
    PrPdfValue value = get(m, m.annotation.dictionary, "C");
    if (value.kind == PrPdfKind_Null) {
        *out = fallback;
        return fallback.count != 0;
    }
    return colorOf(m, value, out);
}

void setColor(Maker& m, const Paint& color, bool stroke) {
    const double* c = color.components;
    if (color.count == 1)
        write(m, stroke ? PrPdfOperator_G : PrPdfOperator_g, c[0]);
    else if (color.count == 3)
        write(m, stroke ? PrPdfOperator_RG : PrPdfOperator_rg, c[0], c[1], c[2]);
    else if (color.count == 4)
        write(m, stroke ? PrPdfOperator_K : PrPdfOperator_k, c[0], c[1], c[2], c[3]);
}

// Reads the border of `dictionary` (12.5.4): its BS, or else its Border.
Border borderOf(const Maker& m, const PrPdfValue& dictionary) {
    Border out{.width = 1, .dashes = {}, .dashCount = 0, .underline = false};
    PrPdfValue style = get(m, dictionary, "BS");
    PrPdfValue dashes = prPdfValueNull();
    if (style.kind == PrPdfKind_Dictionary) {
        out.width = numberOr(m, get(m, style, "W"), 1);
        PrPdfValue kind = get(m, style, "S");
        if (prPdfValueIsName(&kind, "D")) {
            dashes = get(m, style, "D");
            out.dashes[0] = 3;
            out.dashCount = 1;
        }
        out.underline = prPdfValueIsName(&kind, "U");
    } else {
        PrPdfValue border = get(m, dictionary, "Border");
        if (border.kind == PrPdfKind_Array && border.count >= 3) {
            out.width = numberOr(m, pdfDocumentItem(m.file, border, 2), 1);
            dashes = pdfDocumentItem(m.file, border, 3);
        }
    }
    if (dashes.kind == PrPdfKind_Array) {
        float read[8] = {};
        uint32_t count = pdfDocumentNumbers(m.file, dashes, read, 8);
        double total = 0;
        for (uint32_t i = 0; i < count; ++i) {
            out.dashes[i] = read[i] < 0 ? 0 : double(read[i]);
            total += out.dashes[i];
        }
        out.dashCount = total > 0 ? count : 0;
    }
    if (!(out.width > 0))
        out.width = 0;
    return out;
}

void setDashes(Maker& m, const double* dashes, uint32_t count) {
    PrPdfValue items[8];
    for (uint32_t i = 0; i < count; ++i)
        items[i] = prPdfValueFromNumber(dashes[i]);
    PrPdfValue array = prPdfValueFromArray(items, count);
    prPdfContentWriteValue(&m.content, &array);
    write(m, PrPdfOperator_d, 0);
}

void setBorder(Maker& m, const Border& border) {
    write(m, PrPdfOperator_w, border.width);
    if (border.dashCount != 0)
        setDashes(m, border.dashes, border.dashCount);
}

// Sets the graphics state of the annotation's opacity (CA), which its strokes and fills take alike, and of the multiply
// blend mode if `multiply`.
void setOpacity(Maker& m, bool multiply) {
    m.opacity = prF64Clamp(numberOr(m, get(m, m.annotation.dictionary, "CA"), 1), 0, 1);
    m.multiply = multiply;
    if (m.opacity >= 1 && !multiply)
        return;
    m.hasState = true;
    prPdfContentWriteName(&m.content, "GS");
    prPdfContentWriteOperator(&m.content, PrPdfOperator_gs);
}

// A rectangle of default user space, its bottom below its top.
struct Box {
    double left;
    double bottom;
    double right;
    double top;
};

// Returns the box of a normalized rectangle, whose top is its least y.
Box boxOf(PrRect r) {
    return Box{double(r.left), double(r.top), double(r.right), double(r.bottom)};
}

// The bounds of what an appearance draws.
struct Bounds {
    double left;
    double bottom;
    double right;
    double top;
    bool any;

    void add(PrDVec2 p, double margin) {
        left = any ? prF64Min(left, p.x - margin) : p.x - margin;
        bottom = any ? prF64Min(bottom, p.y - margin) : p.y - margin;
        right = any ? prF64Max(right, p.x + margin) : p.x + margin;
        top = any ? prF64Max(top, p.y + margin) : p.y + margin;
        any = true;
    }
};

// Reads the points of `array`, numbers x and y in turn, up to kMaxPoints, into `out`.
void pointsOf(const Maker& m, const PrPdfValue& array, RawArray<PrDVec2>& out) {
    out.count = 0;
    for (uint32_t i = 0; array.kind == PrPdfKind_Array && i + 1 < array.count && out.count < kMaxPoints; i += 2) {
        double x = 0;
        double y = 0;
        if (pdfDocumentNumber(m.file, pdfDocumentItem(m.file, array, i), &x) &&
                pdfDocumentNumber(m.file, pdfDocumentItem(m.file, array, i + 1), &y) && prF64IsFinite(x) &&
                prF64IsFinite(y))
            out.push(PrDVec2{x, y});
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Forms

PrPdfValue numberArray(Maker& m, const double* values, uint32_t count) {
    prPdfBuilderBeginArray(m.builder);
    for (uint32_t i = 0; i < count; ++i)
        prPdfBuilderAdd(m.builder, prPdfValueFromNumber(values[i]));
    return prPdfBuilderEnd(m.builder);
}

// Returns the form XObject of the content, with `bbox` and `matrix`, and the resources that the content names.
PrPdfValue form(Maker& m, const Box& bbox, const double (&matrix)[6]) {
    double box[4] = {bbox.left, bbox.bottom, bbox.right, bbox.top};
    PrPdfValue boxValue = numberArray(m, box, 4);
    PrPdfValue matrixValue = numberArray(m, matrix, 6);
    PrPdfValue fonts = prPdfValueNull();
    if (m.text.font != nullptr) {
        prPdfBuilderBeginDictionary(m.builder);
        prPdfBuilderAddEntry(m.builder, m.text.name, m.text.value);
        fonts = prPdfBuilderEnd(m.builder);
    }
    PrPdfValue states = prPdfValueNull();
    if (m.hasState) {
        prPdfBuilderBeginDictionary(m.builder);
        prPdfBuilderAddEntry(m.builder, "CA", prPdfValueFromNumber(m.opacity));
        prPdfBuilderAddEntry(m.builder, "ca", prPdfValueFromNumber(m.opacity));
        if (m.multiply)
            prPdfBuilderAddEntry(m.builder, "BM", prPdfValueFromName("Multiply"));
        PrPdfValue state = prPdfBuilderEnd(m.builder);
        prPdfBuilderBeginDictionary(m.builder);
        prPdfBuilderAddEntry(m.builder, "GS", state);
        states = prPdfBuilderEnd(m.builder);
    }
    prPdfBuilderBeginDictionary(m.builder);
    if (fonts.kind != PrPdfKind_Null)
        prPdfBuilderAddEntry(m.builder, "Font", fonts);
    if (states.kind != PrPdfKind_Null)
        prPdfBuilderAddEntry(m.builder, "ExtGState", states);
    PrPdfValue resources = prPdfBuilderEnd(m.builder);
    prPdfBuilderBeginDictionary(m.builder);
    prPdfBuilderAddEntry(m.builder, "Type", prPdfValueFromName("XObject"));
    prPdfBuilderAddEntry(m.builder, "Subtype", prPdfValueFromName("Form"));
    prPdfBuilderAddEntry(m.builder, "BBox", boxValue);
    prPdfBuilderAddEntry(m.builder, "Matrix", matrixValue);
    prPdfBuilderAddEntry(m.builder, "Resources", resources);
    PrPdfValue dictionary = prPdfBuilderEnd(m.builder);
    PrStringView text = prTextBufferView(&m.content);
    uint8_t* data = m.arena.alloc<uint8_t>(uint32_t(text.size));
    if (text.size != 0)
        prMemCopy(data, text.data, text.size);
    PrPdfStream* stream = m.arena.alloc<PrPdfStream>();
    *stream = PrPdfStream{.dictionary = dictionary, .data = PrByteView{data, text.size}, .offset = kPrPdfOffsetNone};
    return prPdfValueFromStream(stream);
}

// Returns the form of content drawn in the page's default user space within `bounds`, or null if they hold nothing.
PrPdfValue placedForm(Maker& m, const Bounds& bounds) {
    if (!bounds.any || !(bounds.right > bounds.left) || !(bounds.top > bounds.bottom))
        return prPdfValueNull();
    return form(m, Box{bounds.left, bounds.bottom, bounds.right, bounds.top}, {1, 0, 0, 1, 0, 0});
}

// ---------------------------------------------------------------------------------------------------------------------
// Shapes

// Writes the path of the ellipse inscribed in `r`.
void ellipse(Maker& m, const Box& r) {
    double cx = (r.left + r.right) / 2;
    double cy = (r.bottom + r.top) / 2;
    double rx = (r.right - r.left) / 2;
    double ry = (r.top - r.bottom) / 2;
    double kx = rx * kCircleControl;
    double ky = ry * kCircleControl;
    write(m, PrPdfOperator_m, cx + rx, cy);
    write(m, PrPdfOperator_c, cx + rx, cy + ky, cx + kx, cy + ry, cx, cy + ry);
    write(m, PrPdfOperator_c, cx - kx, cy + ry, cx - rx, cy + ky, cx - rx, cy);
    write(m, PrPdfOperator_c, cx - rx, cy - ky, cx - kx, cy - ry, cx, cy - ry);
    write(m, PrPdfOperator_c, cx + kx, cy - ry, cx + rx, cy - ky, cx + rx, cy);
    write(m, PrPdfOperator_h);
}

// Paints the path: filled if `fill` and it is `closed`, and stroked if `stroke`.
void paint(Maker& m, bool fill, bool stroke, bool closed) {
    bool filled = fill && closed;
    if (filled && stroke)
        write(m, PrPdfOperator_B);
    else if (filled)
        write(m, PrPdfOperator_f);
    else if (stroke)
        write(m, PrPdfOperator_S);
    else
        write(m, PrPdfOperator_n);
}

// How a markup annotation paints its shape: its colors, C stroking it and IC filling it, and its border.
struct Style {
    Paint stroke;
    Paint fill;
    bool stroked;
    bool filled;
    Border border;
};

Style styleOf(Maker& m) {
    Style s{};
    s.stroked = strokeColorOf(m, Paint{.count = 1, .components = {0}}, &s.stroke);
    s.filled = colorOf(m, get(m, m.annotation.dictionary, "IC"), &s.fill);
    s.border = borderOf(m, m.annotation.dictionary);
    s.stroked = s.stroked && s.border.width > 0;
    return s;
}

void setStyle(Maker& m, const Style& s) {
    setOpacity(m, false);
    setBorder(m, s.border);
    if (s.stroked)
        setColor(m, s.stroke, true);
    if (s.filled)
        setColor(m, s.fill, false);
}

// Makes a square or circle annotation's appearance (12.5.6.8): its rectangle, inside RD, and then inside half of its
// border, which strokes within the rectangle.
PrPdfValue makeShape(Maker& m, bool circle) {
    Style s = styleOf(m);
    if (!s.stroked && !s.filled)
        return prPdfValueNull();
    Box r = boxOf(m.annotation.rect);
    float differences[4] = {};
    if (pdfDocumentNumbers(m.file, get(m, m.annotation.dictionary, "RD"), differences, 4) == 4) {
        r.left += double(differences[0]);
        r.top -= double(differences[1]);
        r.right -= double(differences[2]);
        r.bottom += double(differences[3]);
    }
    double inset = s.stroked ? s.border.width / 2 : 0;
    r = Box{r.left + inset, r.bottom + inset, r.right - inset, r.top - inset};
    if (!(r.right > r.left) || !(r.top > r.bottom))
        return prPdfValueNull();
    setStyle(m, s);
    if (circle)
        ellipse(m, r);
    else
        rectangle(m, r.left, r.bottom, r.right - r.left, r.top - r.bottom);
    paint(m, s.filled, s.stroked, true);
    Bounds bounds{};
    bounds.add(PrDVec2{r.left, r.bottom}, s.border.width);
    bounds.add(PrDVec2{r.right, r.top}, s.border.width);
    return placedForm(m, bounds);
}

PrDVec2 along(PrDVec2 p, PrDVec2 direction, double distance) {
    return PrDVec2{(p.x + direction.x * distance), (p.y + direction.y * distance)};
}

PrDVec2 rotated(PrDVec2 v, double radians) {
    double c = prF64Cos(radians);
    double s = prF64Sin(radians);
    return PrDVec2{(v.x * c - v.y * s), (v.x * s + v.y * c)};
}

// Returns the unit vector from `a` to `b`, or along x if they are one point.
PrDVec2 directionOf(PrDVec2 a, PrDVec2 b) {
    double dx = double(b.x) - a.x;
    double dy = double(b.y) - a.y;
    double length = prF64Sqrt(dx * dx + dy * dy);
    if (!(length > 0))
        return PrDVec2{1, 0};
    return PrDVec2{(dx / length), (dy / length)};
}

// Draws the line ending `ending` (Table 179) at `p`, the end of a line whose direction toward `p` is `direction`,
// solid, and filled with IC where it is closed.
void lineEnding(Maker& m, const PrPdfValue& ending, PrDVec2 p, PrDVec2 direction, const Style& s, Bounds& bounds) {
    double size = kEndingSize * prF64Max(s.border.width, 1);
    double half = size / 2;
    PrDVec2 normal{-direction.y, direction.x};
    bool closed = false;
    if (prPdfValueIsName(&ending, "Square")) {
        moveTo(m, along(along(p, direction, half), normal, half));
        lineTo(m, along(along(p, direction, -half), normal, half));
        lineTo(m, along(along(p, direction, -half), normal, -half));
        lineTo(m, along(along(p, direction, half), normal, -half));
        write(m, PrPdfOperator_h);
        closed = true;
    } else if (prPdfValueIsName(&ending, "Circle")) {
        ellipse(m, Box{p.x - half, p.y - half, p.x + half, p.y + half});
        closed = true;
    } else if (prPdfValueIsName(&ending, "Diamond")) {
        moveTo(m, along(p, direction, half));
        lineTo(m, along(p, normal, half));
        lineTo(m, along(p, direction, -half));
        lineTo(m, along(p, normal, -half));
        write(m, PrPdfOperator_h);
        closed = true;
    } else if (prPdfValueIsName(&ending, "OpenArrow") || prPdfValueIsName(&ending, "ClosedArrow") ||
            prPdfValueIsName(&ending, "ROpenArrow") || prPdfValueIsName(&ending, "RClosedArrow")) {
        // Two short lines at 30 degrees to the line, back from its end, or for a reversed arrow, on past it.
        bool reversed = prPdfValueIsName(&ending, "ROpenArrow") || prPdfValueIsName(&ending, "RClosedArrow");
        closed = prPdfValueIsName(&ending, "ClosedArrow") || prPdfValueIsName(&ending, "RClosedArrow");
        PrDVec2 back = reversed ? direction : PrDVec2{-direction.x, -direction.y};
        moveTo(m, along(p, rotated(back, kPrF64Pi / 6), size));
        lineTo(m, p);
        lineTo(m, along(p, rotated(back, -kPrF64Pi / 6), size));
        if (closed)
            write(m, PrPdfOperator_h);
    } else if (prPdfValueIsName(&ending, "Butt")) {
        moveTo(m, along(p, normal, half));
        lineTo(m, along(p, normal, -half));
    } else if (prPdfValueIsName(&ending, "Slash")) {
        // A short line 30 degrees clockwise from the perpendicular.
        PrDVec2 slash = rotated(normal, -kPrF64Pi / 6);
        moveTo(m, along(p, slash, half));
        lineTo(m, along(p, slash, -half));
    } else {
        return;
    }
    paint(m, s.filled, true, closed);
    bounds.add(p, size + s.border.width);
}

// Draws the path through `points`, closed or open, in the annotation's style, and an open one's line endings (LE).
// Returns false if it draws nothing.
bool drawPath(Maker& m, const RawArray<PrDVec2>& points, bool closed, const Style& s, Bounds& bounds) {
    if (points.count < 2 || (!s.stroked && !(closed && s.filled)))
        return false;
    setStyle(m, s);
    moveTo(m, points.data[0]);
    bounds.add(points.data[0], s.border.width);
    for (uint32_t i = 1; i < points.count; ++i) {
        lineTo(m, points.data[i]);
        bounds.add(points.data[i], s.border.width);
    }
    if (closed)
        write(m, PrPdfOperator_h);
    paint(m, s.filled, s.stroked, closed);
    PrPdfValue endings = get(m, m.annotation.dictionary, "LE");
    if (closed || !s.stroked || endings.kind != PrPdfKind_Array)
        return true;
    if (s.border.dashCount != 0)
        setDashes(m, nullptr, 0);
    lineEnding(m, pdfDocumentItem(m.file, endings, 0), points.data[0], directionOf(points.data[1], points.data[0]), s, bounds);
    lineEnding(m, pdfDocumentItem(m.file, endings, 1), points.last(),
        directionOf(points.data[points.count - 2], points.last()), s, bounds);
    return true;
}

// Makes a line annotation's appearance (12.5.6.7): the line of L, with its line endings, moved along its perpendicular
// by its leader lines' length (LL) and offset (LLO), with leader lines from past the points of L by the offset to past
// the line by their extension (LLE). A positive length moves the line counterclockwise of its direction.
PrPdfValue makeLine(Maker& m) {
    RawArray<PrDVec2> points;
    pointsOf(m, get(m, m.annotation.dictionary, "L"), points);
    Style s = styleOf(m);
    Bounds bounds{};
    PrPdfValue made = prPdfValueNull();
    if (points.count == 2) {
        double leader = numberOr(m, get(m, m.annotation.dictionary, "LL"), 0);
        double extension = prF64Abs(numberOr(m, get(m, m.annotation.dictionary, "LLE"), 0));
        double offset = prF64Abs(numberOr(m, get(m, m.annotation.dictionary, "LLO"), 0));
        PrDVec2 a = points.data[0];
        PrDVec2 b = points.data[1];
        PrDVec2 direction = directionOf(a, b);
        PrDVec2 normal{-direction.y, direction.x};
        double sign = leader < 0 ? -1 : 1;
        double moved = (offset + prF64Abs(leader)) * sign;
        points.data[0] = along(a, normal, moved);
        points.data[1] = along(b, normal, moved);
        bool drawn = drawPath(m, points, false, s, bounds);
        if (drawn && leader != 0 && s.stroked) {
            PrDVec2 ends[2] = {a, b};
            for (PrDVec2 end : ends) {
                PrDVec2 from = along(end, normal, offset * sign);
                PrDVec2 to = along(end, normal, moved + extension * sign);
                moveTo(m, from);
                lineTo(m, to);
                bounds.add(from, s.border.width);
                bounds.add(to, s.border.width);
            }
            write(m, PrPdfOperator_S);
        }
        if (drawn)
            made = placedForm(m, bounds);
    }
    points.reset();
    return made;
}

// Makes a polygon's or a polyline's appearance (12.5.6.9): the path through Vertices, closed for a polygon.
PrPdfValue makePoly(Maker& m, bool closed) {
    RawArray<PrDVec2> points;
    pointsOf(m, get(m, m.annotation.dictionary, "Vertices"), points);
    Style s = styleOf(m);
    Bounds bounds{};
    PrPdfValue made = drawPath(m, points, closed, s, bounds) ? placedForm(m, bounds) : prPdfValueNull();
    points.reset();
    return made;
}

// Makes an ink annotation's appearance (12.5.6.13): each path of InkList, stroked through its points.
PrPdfValue makeInk(Maker& m) {
    Paint color{};
    Border border = borderOf(m, m.annotation.dictionary);
    if (!strokeColorOf(m, Paint{.count = 1, .components = {0}}, &color) || border.width <= 0)
        return prPdfValueNull();
    PrPdfValue paths = get(m, m.annotation.dictionary, "InkList");
    if (paths.kind != PrPdfKind_Array)
        return prPdfValueNull();
    setOpacity(m, false);
    setBorder(m, border);
    write(m, PrPdfOperator_J, 1);
    write(m, PrPdfOperator_j, 1);
    setColor(m, color, true);
    Bounds bounds{};
    RawArray<PrDVec2> points;
    for (uint32_t i = 0; i < paths.count; ++i) {
        pointsOf(m, pdfDocumentItem(m.file, paths, i), points);
        if (points.count == 0)
            continue;
        // A path of one point is a dot, which the round cap draws.
        moveTo(m, points.data[0]);
        bounds.add(points.data[0], border.width);
        for (uint32_t j = points.count == 1 ? 0 : 1; j < points.count; ++j) {
            lineTo(m, points.data[j]);
            bounds.add(points.data[j], border.width);
        }
        write(m, PrPdfOperator_S);
    }
    points.reset();
    return placedForm(m, bounds);
}

// The kinds of text markup (12.5.6.10).
enum {
    Markup_Highlight,
    Markup_Underline,
    Markup_StrikeOut,
    Markup_Squiggly,
};
typedef uint8_t Markup;

// Makes a text markup annotation's appearance from its QuadPoints, each quadrilateral its top left, top right, bottom
// left and bottom right points.
PrPdfValue makeMarkup(Maker& m, Markup markup) {
    Paint color{};
    Paint fallback{.count = 1, .components = {0}};
    if (markup == Markup_Highlight)
        fallback = Paint{.count = 3, .components = {1, 1, 0}};
    if (!strokeColorOf(m, fallback, &color))
        return prPdfValueNull();
    RawArray<PrDVec2> points;
    pointsOf(m, get(m, m.annotation.dictionary, "QuadPoints"), points);
    points.count -= points.count % 4;
    if (points.count == 0) {
        points.reset();
        return prPdfValueNull();
    }
    setOpacity(m, markup == Markup_Highlight);
    bool fill = markup == Markup_Highlight;
    setColor(m, color, !fill);
    if (!fill)
        write(m, PrPdfOperator_w, 1);
    Bounds bounds{};
    for (uint32_t i = 0; i < points.count; i += 4) {
        const PrDVec2* q = points.data + i;
        for (uint32_t j = 0; j < 4; ++j)
            bounds.add(q[j], 1);
        if (markup == Markup_Highlight) {
            // The quadrilateral, whatever the order of its points: about its center, by angle.
            PrDVec2 center{(q[0].x + q[1].x + q[2].x + q[3].x) / 4, (q[0].y + q[1].y + q[2].y + q[3].y) / 4};
            PrDVec2 sorted[4] = {q[0], q[1], q[2], q[3]};
            sortItems(Span<PrDVec2>(sorted, 4), [&](PrDVec2 a, PrDVec2 b) {
                return prF64Atan2(a.y - center.y, a.x - center.x) < prF64Atan2(b.y - center.y, b.x - center.x);
            });
            moveTo(m, sorted[0]);
            for (uint32_t j = 1; j < 4; ++j)
                lineTo(m, sorted[j]);
            write(m, PrPdfOperator_h);
            write(m, PrPdfOperator_f);
        } else if (markup == Markup_Underline) {
            PrDVec2 up = directionOf(q[2], q[0]);
            moveTo(m, along(q[2], up, 1.3));
            lineTo(m, along(q[3], up, 1.3));
            write(m, PrPdfOperator_S);
        } else if (markup == Markup_StrikeOut) {
            moveTo(m, PrDVec2{(q[0].x + q[2].x) / 2, (q[0].y + q[2].y) / 2});
            lineTo(m, PrDVec2{(q[1].x + q[3].x) / 2, (q[1].y + q[3].y) / 2});
            write(m, PrPdfOperator_S);
        } else {
            // A line that rises and falls by a sixth of the height every 2 units along the bottom.
            PrDVec2 across = directionOf(q[2], q[3]);
            PrDVec2 up = directionOf(q[2], q[0]);
            double height = prF64Sqrt(double(q[0].x - q[2].x) * (q[0].x - q[2].x) + double(q[0].y - q[2].y) * (q[0].y - q[2].y));
            double length = prF64Sqrt(double(q[3].x - q[2].x) * (q[3].x - q[2].x) + double(q[3].y - q[2].y) * (q[3].y - q[2].y));
            double rise = height / 6;
            moveTo(m, along(q[2], up, rise));
            bool high = true;
            for (double x = 2; x < length + 2 && x < 2 * kMaxPoints; x += 2) {
                high = !high;
                lineTo(m, along(along(q[2], across, prF64Min(x, length)), up, high ? rise : 0));
            }
            write(m, PrPdfOperator_S);
        }
    }
    points.reset();
    return placedForm(m, bounds);
}

// ---------------------------------------------------------------------------------------------------------------------
// Text

// Reads the default appearance `value` (12.7.4.3): the font and size of its Tf, and the color of its last nonstroking
// color operator.
DefaultAppearance readAppearance(Maker& m, const PrPdfValue& value) {
    DefaultAppearance out{.font = {}, .size = 0, .hasColor = false, .color = {}};
    if (value.kind != PrPdfKind_String)
        return out;
    PrPdfContentReader* reader = prPdfContentReaderCreate(prPdfValueString(&value));
    PrPdfOperation op{};
    while (prPdfContentReaderNext(reader, &op)) {
        const PrPdfValue* operands = op.operands;
        uint32_t count = op.operandCount;
        if (op.op == PrPdfOperator_Tf && count >= 2 && operands[count - 2].kind == PrPdfKind_Name &&
                prPdfValueIsNumber(&operands[count - 1])) {
            PrPdfValue copied = prPdfBuilderCopyName(m.builder, prPdfValueName(&operands[count - 2]));
            out.font = prPdfValueName(&copied);
            out.size = prF64Max(prPdfValueNumber(&operands[count - 1]), 0);
        }
        uint32_t components = op.op == PrPdfOperator_g ? 1 : op.op == PrPdfOperator_rg ? 3 : op.op == PrPdfOperator_k ? 4 : 0;
        if (components != 0 && count >= components) {
            out.hasColor = true;
            out.color.count = components;
            for (uint32_t i = 0; i < components; ++i)
                out.color.components[i] = prF64Clamp(prPdfValueNumber(&operands[count - components + i]), 0, 1);
        }
    }
    prPdfContentReaderDestroy(reader);
    return out;
}

// Returns the font that variable text set in Helvetica uses where the default appearance names no font that the
// resources hold: a standard font, which the document keeps, so that each appearance that uses it shares it.
PrPdfValue helvetica(Maker& m) {
    if (m.document.appearanceFont.kind == PrPdfKind_Null) {
        prPdfBuilderBeginDictionary(m.builder);
        prPdfBuilderAddEntry(m.builder, "Type", prPdfValueFromName("Font"));
        prPdfBuilderAddEntry(m.builder, "Subtype", prPdfValueFromName("Type1"));
        prPdfBuilderAddEntry(m.builder, "BaseFont", prPdfValueFromName("Helvetica"));
        prPdfBuilderAddEntry(m.builder, "Encoding", prPdfValueFromName("WinAnsiEncoding"));
        m.document.appearanceFont = prPdfBuilderEnd(m.builder);
    }
    return m.document.appearanceFont;
}

// Sets the font of the text: the font named `name`, which outlives the appearance, of the form's default resources
// (DR), or of `local`, the resources of the annotation's own appearance, or else Helvetica. Returns false if no font
// reads.
bool setFont(Maker& m, PrStringView name, const PrPdfValue& local) {
    TextFont& t = m.text;
    t.name = name.size != 0 ? name : PrStringView{"Helv"};
    t.value = prPdfValueNull();
    const PrPdfValue* found = nullptr;
    PrPdfValue sources[2] = {get(m, get(m, acroForm(m.document), "DR"), "Font"), get(m, local, "Font")};
    for (const PrPdfValue& fonts : sources) {
        if (found == nullptr && name.size != 0 && fonts.kind == PrPdfKind_Dictionary)
            found = prPdfDictionaryFind(&fonts, name);
    }
    PrPdfValue dictionary = found != nullptr ? prPdfFileResolve(m.file, found) : prPdfValueNull();
    uint32_t object =
        found != nullptr && found->kind == PrPdfKind_Reference ? found->reference.number : kPrPdfObjectNone;
    if (dictionary.kind == PrPdfKind_Dictionary) {
        t.value = *found;
        t.font = pdfDocumentFont(m.document, dictionary, object, m.diagnostics);
    }
    if (t.font == nullptr) {
        t.value = helvetica(m);
        t.font = pdfDocumentFont(m.document, t.value, kPrPdfObjectNone, m.diagnostics);
    }
    if (t.font == nullptr || t.font->kind == PdfFontKind_Type3) {
        t.font = nullptr;
        return false;
    }
    t.ascent = 0.8;
    t.descent = 0.2;
    if (t.font->program != nullptr) {
        PrFontMetrics metrics = prFontMetrics(t.font->program);
        if (metrics.ascent + metrics.descent > 0) {
            t.ascent = double(metrics.ascent);
            t.descent = double(metrics.descent);
        }
    }
    // Each code of the font that is one character, the first code of a character that several codes are.
    auto add = [&](const uint8_t* bytes, uint32_t size) {
        PdfFontChar c{};
        if (pdfFontNext(*t.font, bytes, size, &c) != size || c.textCount != 1)
            return;
        Encoded e{.codePoint = c.text[0], .bytes = {}, .size = size, .width = c.displacement.x};
        prMemCopy(e.bytes, bytes, size);
        t.encoded.push(e);
    };
    for (uint32_t code = 0; code < 256; ++code) {
        uint8_t byte = uint8_t(code);
        add(&byte, 1);
    }
    if (t.font->kind == PdfFontKind_Composite) {
        for (uint32_t code = 0; code < 65536; ++code) {
            uint8_t bytes[2] = {uint8_t(code >> 8), uint8_t(code)};
            add(bytes, 2);
        }
    }
    stableSortItems(t.encoded.span(), [](const Encoded& a, const Encoded& b) { return a.codePoint < b.codePoint; });
    return true;
}

// Returns the character that the font encodes for `codePoint`, or null if it encodes none.
const Encoded* PR_NULLABLE encodedOf(const TextFont& t, uint32_t codePoint) {
    uint32_t low = 0;
    uint32_t high = t.encoded.count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2;
        if (t.encoded.data[middle].codePoint < codePoint)
            low = middle + 1;
        else
            high = middle;
    }
    return low < t.encoded.count && t.encoded.data[low].codePoint == codePoint ? &t.encoded.data[low] : nullptr;
}

// Returns the width of `text` in the font at a size of one, of the characters that it encodes.
double widthOf(const TextFont& t, PrStringView text) {
    double width = 0;
    for (size_t at = 0; at < text.size;) {
        uint32_t codePoint = 0;
        at += prUtf8Decode(text, at, &codePoint);
        const Encoded* e = encodedOf(t, codePoint);
        width += e != nullptr ? double(e->width) : 0;
    }
    return width;
}

// Shows `text` at (x, y), in the text object that is open: the characters that the font encodes.
void show(Maker& m, PrStringView text, double x, double y) {
    RawArray<uint8_t> bytes;
    for (size_t at = 0; at < text.size;) {
        uint32_t codePoint = 0;
        at += prUtf8Decode(text, at, &codePoint);
        const Encoded* e = encodedOf(m.text, codePoint);
        if (e != nullptr)
            bytes.append(e->bytes, e->size);
    }
    write(m, PrPdfOperator_Tm, 1, 0, 0, 1, x, y);
    PrPdfValue string = prPdfValueFromString(PrByteView{bytes.data, bytes.count});
    string.flags = PrPdfValueFlag_Hex;
    prPdfContentWriteValue(&m.content, &string);
    prPdfContentWriteOperator(&m.content, PrPdfOperator_Tj);
    bytes.reset();
}

// Begins a text object in the font at `size`, in the color of `appearance`, black if it gives none.
void beginText(Maker& m, const DefaultAppearance& appearance, double size) {
    write(m, PrPdfOperator_BT);
    setColor(m, appearance.hasColor ? appearance.color : Paint{.count = 1, .components = {0}}, false);
    prPdfContentWriteName(&m.content, m.text.name);
    write(m, PrPdfOperator_Tf, size);
}

// Returns where a line of `width` starts in a box from `left` to `right`, by the quadding `q` (12.7.4.3): left,
// centered or right.
double startOf(int64_t q, double left, double right, double width) {
    if (q == 1)
        return (left + right - width) / 2;
    if (q == 2)
        return right - width;
    return left;
}

// A line of text: bytes [start, end) of the text it is from.
struct Line {
    uint32_t start;
    uint32_t end;
};

// Appends the lines of `text` to `out`: its paragraphs, which line breaks end, each broken at the spaces before the
// words that would pass `width`, or within a word that is wider on its own, if `width` is not zero.
void breakLines(const TextFont& t, PrStringView text, double size, double width, RawArray<Line>& out) {
    uint32_t start = 0;
    auto measure = [&](uint32_t from, uint32_t to) {
        return widthOf(t, PrStringView{text.data + from, to - from}) * size;
    };
    for (uint32_t at = 0; at <= text.size;) {
        bool end = at == text.size || text.data[at] == '\r' || text.data[at] == '\n';
        if (!end) {
            ++at;
            continue;
        }
        // The paragraph [start, at).
        uint32_t lineStart = start;
        while (width > 0 && measure(lineStart, at) > width) {
            // The last space before the width is passed, or else the last character that fits, of one at least.
            uint32_t fit = lineStart;
            uint32_t space = ~0u;
            for (uint32_t i = lineStart; i < at; ++i) {
                if (measure(lineStart, i + 1) > width)
                    break;
                fit = i + 1;
                if (text.data[i] == ' ')
                    space = i;
            }
            uint32_t breakAt = space != ~0u && space > lineStart ? space : (fit > lineStart ? fit : lineStart + 1);
            out.push(Line{lineStart, breakAt});
            lineStart = breakAt;
            while (lineStart < at && text.data[lineStart] == ' ')
                ++lineStart;
        }
        out.push(Line{lineStart, at});
        if (at == text.size)
            break;
        at += text.data[at] == '\r' && at + 1 < text.size && text.data[at + 1] == '\n' ? 2 : 1;
        start = at;
    }
}

// Makes a free text annotation's appearance (12.5.6.6): the lines of its Contents in the font, size and color of its
// DA, from the top of its rectangle, aligned by its Q.
PrPdfValue makeFreeText(Maker& m) {
    PrPdfValue dictionary = m.annotation.dictionary;
    PrPdfValue da = get(m, dictionary, "DA");
    if (da.kind != PrPdfKind_String)
        da = get(m, acroForm(m.document), "DA");
    DefaultAppearance appearance = readAppearance(m, da);
    Box r = boxOf(m.annotation.rect);
    PrStringView text = m.annotation.contents;
    if (text.size == 0 || !(r.right > r.left) || !(r.top > r.bottom) ||
            !setFont(m, appearance.font, get(m, get(m, get(m, dictionary, "AP"), "N"), "Resources")))
        return prPdfValueNull();
    double size = appearance.size > 0 ? appearance.size : kDefaultFontSize;
    PrPdfValue quadding = get(m, dictionary, "Q");
    int64_t q = quadding.kind == PrPdfKind_Integer ? quadding.integer : 0;
    setOpacity(m, false);
    rectangle(m, r.left, r.bottom, r.right - r.left, r.top - r.bottom);
    write(m, PrPdfOperator_W);
    write(m, PrPdfOperator_n);
    beginText(m, appearance, size);
    RawArray<Line> lines;
    breakLines(m.text, text, size, 0, lines);
    double y = r.top - kTextPadding - m.text.ascent * size;
    for (const Line& line : lines) {
        PrStringView part{text.data + line.start, line.end - line.start};
        double x = startOf(q, r.left + kTextPadding, r.right - kTextPadding, widthOf(m.text, part) * size);
        show(m, part, x, y);
        y -= size * kLineFactor;
    }
    write(m, PrPdfOperator_ET);
    lines.reset();
    Bounds bounds{};
    bounds.add(PrDVec2{r.left, r.bottom}, 0);
    bounds.add(PrDVec2{r.right, r.top}, 0);
    return placedForm(m, bounds);
}

// ---------------------------------------------------------------------------------------------------------------------
// Widgets

// Returns the options of a choice field (Opt) as the text that each shows.
void optionsOf(Maker& m, const PrPdfValue& widget, RawArray<PrStringView>& out, PrRawString& storage) {
    PrPdfValue options = inherited(m, widget, "Opt");
    RawArray<uint32_t> ends;
    prRawStringClear(&storage);
    for (uint32_t i = 0; options.kind == PrPdfKind_Array && i < options.count; ++i) {
        PrPdfValue option = pdfDocumentItem(m.file, options, i);
        if (option.kind == PrPdfKind_Array)
            option = pdfDocumentItem(m.file, option, option.count >= 2 ? 1 : 0);
        if (option.kind == PrPdfKind_String) {
            PrRawString decoded = prRawStringEmpty();
            prRawStringAppend(&storage, prPdfTextDecode(prPdfValueString(&option), &decoded));
            prRawStringReset(&decoded);
        }
        ends.push(uint32_t(prRawStringView(&storage).size));
    }
    PrStringView all = prRawStringView(&storage);
    uint32_t start = 0;
    for (uint32_t end : ends) {
        out.push(PrStringView{all.data + start, end - start});
        start = end;
    }
    ends.reset();
}

// Returns true if the option at `index` of a choice field is selected: its I lists it, or else its value is its text or
// its export value.
bool optionSelected(Maker& m, const PrPdfValue& widget, uint32_t index, PrStringView shown) {
    PrPdfValue indexes = inherited(m, widget, "I");
    if (indexes.kind == PrPdfKind_Array) {
        for (uint32_t i = 0; i < indexes.count; ++i) {
            PrPdfValue item = pdfDocumentItem(m.file, indexes, i);
            if (item.kind == PrPdfKind_Integer && item.integer == int64_t(index))
                return true;
        }
        return false;
    }
    PrPdfValue value = inherited(m, widget, "V");
    PrPdfValue options = inherited(m, widget, "Opt");
    PrPdfValue option = pdfDocumentItem(m.file, options, index);
    PrPdfValue exported = option.kind == PrPdfKind_Array ? pdfDocumentItem(m.file, option, 0) : option;
    for (uint32_t i = 0; i < (value.kind == PrPdfKind_Array ? value.count : 1); ++i) {
        PrPdfValue selected = value.kind == PrPdfKind_Array ? pdfDocumentItem(m.file, value, i) : value;
        if (selected.kind != PrPdfKind_String)
            continue;
        if (exported.kind == PrPdfKind_String && prPdfValueEquals(&selected, &exported))
            return true;
        PrRawString decoded = prRawStringEmpty();
        bool same = prPdfTextDecode(prPdfValueString(&selected), &decoded) == shown;
        prRawStringReset(&decoded);
        if (same)
            return true;
    }
    return false;
}

// Makes a text or choice field's widget's appearance (12.7.4.3): its MK's background and border, and its field's value
// set as variable text, between the marked-content operators Tx BMC and EMC, clipped to inside its border. A password
// field shows nothing of its value, and a widget of a field of another type has no appearance made.
PrPdfValue makeWidget(Maker& m) {
    const PrPdfField& field = m.annotation.field;
    PrPdfValue widget = m.annotation.dictionary;
    if (!(field.type == PrPdfFieldType_Text || field.type == PrPdfFieldType_Choice) ||
            (field.flags & PrPdfFieldFlag_Password) != 0)
        return prPdfValueNull();
    Box r = boxOf(m.annotation.rect);
    double rectWidth = r.right - r.left;
    double rectHeight = r.top - r.bottom;
    if (!(rectWidth > 0) || !(rectHeight > 0))
        return prPdfValueNull();
    PrPdfValue acro = acroForm(m.document);
    PrPdfValue da = inherited(m, widget, "DA");
    if (da.kind != PrPdfKind_String)
        da = get(m, acro, "DA");
    DefaultAppearance appearance = readAppearance(m, da);
    PrPdfValue quadding = inherited(m, widget, "Q");
    if (quadding.kind != PrPdfKind_Integer)
        quadding = get(m, acro, "Q");
    int64_t q = quadding.kind == PrPdfKind_Integer ? quadding.integer : 0;

    // The widget's rotation (MK's R) turns its box counterclockwise within its rectangle.
    PrPdfValue mk = get(m, widget, "MK");
    int64_t rotation = 0;
    PrPdfValue turn = get(m, mk, "R");
    if (turn.kind == PrPdfKind_Integer)
        rotation = ((turn.integer % 360) + 360) % 360;
    bool quarter = rotation == 90 || rotation == 270;
    double width = quarter ? rectHeight : rectWidth;
    double height = quarter ? rectWidth : rectHeight;
    double matrix[6] = {1, 0, 0, 1, r.left, r.bottom};
    if (rotation == 90) {
        double turned[6] = {0, 1, -1, 0, r.left + rectWidth, r.bottom};
        prMemCopy(matrix, turned, sizeof(matrix));
    } else if (rotation == 180) {
        double turned[6] = {-1, 0, 0, -1, r.left + rectWidth, r.bottom + rectHeight};
        prMemCopy(matrix, turned, sizeof(matrix));
    } else if (rotation == 270) {
        double turned[6] = {0, -1, 1, 0, r.left, r.bottom + rectHeight};
        prMemCopy(matrix, turned, sizeof(matrix));
    }

    Paint background{};
    Paint borderColor{};
    bool hasBackground = colorOf(m, get(m, mk, "BG"), &background);
    bool hasBorder = colorOf(m, get(m, mk, "BC"), &borderColor);
    Border border = borderOf(m, widget);
    if (!hasBorder)
        border.width = 0;
    if (hasBackground) {
        setColor(m, background, false);
        rectangle(m, 0, 0, width, height);
        write(m, PrPdfOperator_f);
    }
    if (border.width > 0) {
        setBorder(m, border);
        setColor(m, borderColor, true);
        double half = border.width / 2;
        if (border.underline) {
            moveTo(m, PrDVec2{0, half});
            lineTo(m, PrDVec2{(width), (half)});
        } else {
            rectangle(m, half, half, width - border.width, height - border.width);
        }
        write(m, PrPdfOperator_S);
        if (border.dashCount != 0)
            setDashes(m, nullptr, 0);
    }

    PrPdfValue local = get(m, get(m, get(m, widget, "AP"), "N"), "Resources");
    bool list = field.type == PrPdfFieldType_Choice && (field.flags & PrPdfFieldFlag_Combo) == 0;
    bool multiline = field.type == PrPdfFieldType_Text && (field.flags & PrPdfFieldFlag_Multiline) != 0;
    bool comb = field.type == PrPdfFieldType_Text && !multiline && (field.flags & PrPdfFieldFlag_Comb) != 0 &&
        (field.flags & PrPdfFieldFlag_FileSelect) == 0 && field.maxLength != 0;
    RawArray<PrStringView> options;
    PrRawString optionText = prRawStringEmpty();
    if (list)
        optionsOf(m, widget, options, optionText);
    bool shows = list ? options.count != 0 : field.value.size != 0;
    if (shows && setFont(m, appearance.font, local)) {
        // Inside the border, by its width on each side, or by 1 where there is none.
        double inset = border.width > 0 ? border.width : 1;
        double innerWidth = width - 2 * inset;
        double innerHeight = height - 2 * inset;
        prPdfContentWriteName(&m.content, "Tx");
        write(m, PrPdfOperator_BMC);
        write(m, PrPdfOperator_q);
        rectangle(m, inset, inset, innerWidth, innerHeight);
        write(m, PrPdfOperator_W);
        write(m, PrPdfOperator_n);
        // A text field shows no more of its value than its MaxLen holds.
        PrStringView value = field.value;
        if (field.type == PrPdfFieldType_Text && field.maxLength != 0) {
            size_t at = 0;
            for (uint32_t i = 0; i < field.maxLength && at < value.size; ++i) {
                uint32_t codePoint = 0;
                at += prUtf8Decode(value, at, &codePoint);
            }
            value.size = at;
        }
        double textWidth = widthOf(m.text, value);
        double size = appearance.size;
        if (!(size > 0)) {
            size = kDefaultFontSize;
            if (!multiline && !list) {
                size = innerHeight / kLineFactor;
                if (textWidth > 0)
                    size = prF64Min(size, (innerWidth - 2 * kTextPadding) / textWidth);
                size = prF64Max(prF64Floor(size * 100) / 100, 1);
            }
        }
        double lineHeight = size * kLineFactor;
        // A single line's height is centered across the field's, or where it is taller, as far above the field's bottom
        // as it would be below it, as pdf.js places it.
        double baseline = prF64Abs(height - lineHeight) / 2 + kLineDescent * size;
        if (list) {
            PrPdfValue topValue = inherited(m, widget, "TI");
            uint32_t top = 0;
            if (topValue.kind == PrPdfKind_Integer && topValue.integer > 0 && topValue.integer < int64_t(options.count))
                top = uint32_t(topValue.integer);
            double y = height - inset;
            for (uint32_t i = top; i < options.count && y > inset; ++i) {
                if (optionSelected(m, widget, i, options.data[i])) {
                    write(m, PrPdfOperator_rg, kSelectedColor[0], kSelectedColor[1], kSelectedColor[2]);
                    rectangle(m, inset, y - lineHeight, innerWidth, lineHeight);
                    write(m, PrPdfOperator_f);
                }
                y -= lineHeight;
            }
            beginText(m, appearance, size);
            y = height - inset;
            for (uint32_t i = top; i < options.count && y > inset; ++i) {
                double lineWidth = widthOf(m.text, options.data[i]) * size;
                double x = startOf(q, inset + kTextPadding, width - inset - kTextPadding, lineWidth);
                show(m, options.data[i], x, y - lineHeight + (lineHeight - (m.text.ascent + m.text.descent) * size) / 2 +
                    m.text.descent * size);
                y -= lineHeight;
            }
        } else if (multiline) {
            beginText(m, appearance, size);
            RawArray<Line> lines;
            breakLines(m.text, value, size, innerWidth - 2 * kTextPadding, lines);
            double y = height - inset - kTextPadding - m.text.ascent * size;
            for (const Line& line : lines) {
                PrStringView part{value.data + line.start, line.end - line.start};
                double x = startOf(q, inset + kTextPadding, width - inset - kTextPadding, widthOf(m.text, part) * size);
                show(m, part, x, y);
                y -= lineHeight;
            }
            lines.reset();
        } else if (comb) {
            // Each character in its cell of MaxLen across the field, centered.
            beginText(m, appearance, size);
            double cell = width / field.maxLength;
            uint32_t index = 0;
            for (size_t at = 0; at < value.size && index < field.maxLength; ++index) {
                uint32_t codePoint = 0;
                size_t from = at;
                at += prUtf8Decode(value, at, &codePoint);
                PrStringView character{value.data + from, at - from};
                double characterWidth = widthOf(m.text, character) * size;
                show(m, character, index * cell + (cell - characterWidth) / 2, baseline);
            }
        } else {
            beginText(m, appearance, size);
            show(m, value, startOf(q, inset + kTextPadding, width - inset - kTextPadding, textWidth * size), baseline);
        }
        write(m, PrPdfOperator_ET);
        write(m, PrPdfOperator_Q);
        write(m, PrPdfOperator_EMC);
    }
    options.reset();
    prRawStringReset(&optionText);
    return form(m, Box{0, 0, width, height}, matrix);
}

} // namespace

bool pdfAppearanceReplaced(const PdfDocument& document, const PrPdfAnnotation& annotation) {
    if (annotation.type != PrPdfAnnotationType_Widget ||
            !(annotation.field.type == PrPdfFieldType_Text || annotation.field.type == PrPdfFieldType_Choice))
        return false;
    PrPdfValue need = pdfDocumentGet(document.file, acroForm(document), "NeedAppearances");
    return need.kind == PrPdfKind_Boolean && need.boolean;
}

PrPdfValue pdfAppearanceMake(const PdfDocument& document, const PrPdfAnnotation& annotation, PrPdfBuilder* builder,
        Arena& arena, PrPdfDiagnostics* PR_NULLABLE diagnostics) {
    Maker m{
        .document = document,
        .file = document.file,
        .annotation = annotation,
        .builder = builder,
        .arena = arena,
        .diagnostics = diagnostics,
        .content = {},
        .text = {},
        .hasState = false,
        .opacity = 1,
        .multiply = false,
    };
    PrPdfValue made = prPdfValueNull();
    switch (annotation.type) {
        case PrPdfAnnotationType_Square: made = makeShape(m, false); break;
        case PrPdfAnnotationType_Circle: made = makeShape(m, true); break;
        case PrPdfAnnotationType_Line: made = makeLine(m); break;
        case PrPdfAnnotationType_Polygon: made = makePoly(m, true); break;
        case PrPdfAnnotationType_PolyLine: made = makePoly(m, false); break;
        case PrPdfAnnotationType_Ink: made = makeInk(m); break;
        case PrPdfAnnotationType_Highlight: made = makeMarkup(m, Markup_Highlight); break;
        case PrPdfAnnotationType_Underline: made = makeMarkup(m, Markup_Underline); break;
        case PrPdfAnnotationType_StrikeOut: made = makeMarkup(m, Markup_StrikeOut); break;
        case PrPdfAnnotationType_Squiggly: made = makeMarkup(m, Markup_Squiggly); break;
        case PrPdfAnnotationType_FreeText: made = makeFreeText(m); break;
        case PrPdfAnnotationType_Widget: made = makeWidget(m); break;
        default: break;
    }
    prTextBufferReset(&m.content);
    m.text.encoded.reset();
    return made;
}

} // namespace pr_impl
