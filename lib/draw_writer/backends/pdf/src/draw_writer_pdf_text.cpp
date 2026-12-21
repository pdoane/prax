// The PDF writer's text: glyph runs shown in subsets of their fonts, compact text objects, and the maps of glyphs back
// to characters.

#include "draw_writer/backends/pdf/src/draw_writer_pdf_text.h"

#include "pr/draw_glyph.h"
#include "pr/float.h"
#include "pr/sort.h"
#include "pr/string_ops.h"
#include "pr/utf8.h"

#include "draw_writer/backends/pdf/src/draw_writer_pdf_content.h"
#include "draw_writer/backends/pdf/src/draw_writer_pdf_output.h"

namespace pr_impl {

namespace {

// How far, in the space of a text line, a glyph may lie off the line before it starts a line of its own.
constexpr double kLineTolerance = 1e-3;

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
        made.object = made.format != PrFontSubsetFormat_None ? prPdfWriterReserve(p.file) : kPdfNoObject;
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
    return drawWriterRound(double(prFontGlyphAdvance(font, glyph, 0) / adjust * 1000), 2);
}

// Marks the run's glyphs as used, and records their characters in the font's map back to characters, each glyph's first
// characters winning. Returns true if the map gives the run's text back, so that the run needs no replacement text. A
// glyph that shows no characters of its own, as the second glyph of a cluster does, reads back only through replacement
// text, since the map gives every glyph characters (completeMap).
bool mapText(PdfWriter& p, PdfFont& font, const PrFontGlyphRun* run) {
    bool hasText = run->clusters != nullptr && run->text.size != 0;
    if (hasText)
        glyphTexts(p, run);
    bool same = hasText;
    uint32_t previous = 0;
    for (uint32_t i = 0; i < run->glyphCount; ++i) {
        uint16_t glyph = run->glyphs[i].id;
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
                prTextBufferAppend(&font.unicode, text);
            }
            continue;
        }
        PrStringView mapped{font.unicode.data + font.unicodeStart.data[glyph], font.unicodeSize.data[glyph]};
        if (!(mapped == text))
            same = false;
    }
    return same;
}

// Returns true if the text matrix `next`, as written, has the linear part of the stream's text line matrix, and that
// part can be inverted, so that a move by Td from the line reaches the origin of `next`.
bool continuesLine(const PdfContentStream& s, PrAffine2 next) {
    PrAffine2 written = pdfWrittenMatrix(next);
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
        s.line = pdfWrittenMatrix(next);
        pdfMatrix(out, s.line);
        pdfOperation(out, PrPdfOperator_Tm);
        return;
    }
    PrDVec2 t = onLine(s, double(next.e), double(next.f));
    double tx = drawWriterRound(t.x, 4);
    double ty = drawWriterRound(t.y, 4);
    pdfOperand(out, tx);
    pdfOperand(out, ty);
    pdfOperation(out, PrPdfOperator_Td);
    PrAffine2& l = s.line;
    l.e = float(double(l.e) + tx * double(l.a) + ty * double(l.c));
    l.f = float(double(l.f) + tx * double(l.b) + ty * double(l.d));
}

// Returns the character spacing (Tc) of the glyphs of the run from `first` that lie on the stream's text line, at the
// font size `size`: the most common gap, in the line's space, between where a glyph lies and where the width of the
// glyph before it leaves the text position, if at least half of the gaps and at least two have it. Letter spacing
// places glyphs so, and a reader that extracts the text counts character spacing as part of each glyph, not as a space
// between words.
double charSpacingOf(PdfWriter& p, const PdfFont& font, const PrFontGlyphRun* run, PrAffine2 toStream,
        uint32_t first, double size) {
    const PdfContentStream& s = pdfCurrent(p);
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
            p.gaps.push(int64_t(drawWriterRound(gap, 0)));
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
    return drawWriterRound(double(common) * size / 1000, 4);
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
// the line starts another line by Td.
void showGlyphs(PdfWriter& p, PdfFont& font, uint32_t fontNumber, const PrFontGlyphRun* run, PrAffine2 toStream, uint8_t mode) {
    PdfContentStream& s = pdfCurrent(p);
    PrTextBuffer& out = s.content;
    if (!s.text) {
        pdfOperation(out, PrPdfOperator_BT);
        s.text = true;
        s.line = prAffine2Identity();
    }
    // The font's size is the run's em, which each glyph's text matrix divides out. A run whose em has no size shows
    // each glyph by a matrix of its own, at a size of one.
    float adjust = prFontSizeAdjust(run->font);
    double wanted = prF64Abs(double(run->size) * double(adjust));
    double size = drawWriterRound(wanted, 4);
    bool sized = prF64IsFinite(wanted) && size > 0;
    if (!sized)
        size = 1;
    if (s.state.font != fontNumber || s.state.fontSize != size) {
        pdfResource(out, 'F', fontNumber);
        pdfOperand(out, size);
        pdfOperation(out, PrPdfOperator_Tf);
        s.state.font = fontNumber;
        s.state.fontSize = size;
    }
    if (s.state.renderMode != mode) {
        pdfOperand(out, double(mode));
        pdfOperation(out, PrPdfOperator_Tr);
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
        pdfOperation(out, PrPdfOperator_TJ);
        array = false;
    };
    // Once the line has the run's linear part, which every glyph of a run without transforms of its own shares, a
    // glyph's origin alone finds its place on the line.
    bool linear = false;
    double spacing = 0;                 // the character spacing, which follows each glyph on the line
    for (uint32_t i = 0; i < run->glyphCount; ++i) {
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
                pdfOperand(out, spacing);
                pdfOperation(out, PrPdfOperator_Tc);
                s.state.charSpacing = spacing;
            }
        } else {
            // A number in a TJ array moves the text position back by thousandths of the font's size.
            double adjustment = drawWriterRound((x - at.x) * 1000 / size, 0);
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
        uint16_t glyph = run->glyphs[i].id;
        p.shown.push(uint8_t(glyph >> 8));
        p.shown.push(uint8_t(glyph));
        // A glyph that the font's widths do not list has the default width, 1000.
        double width = glyph < font.used.count ? font.widths.data[glyph] : 1000;
        x += width * size / 1000 + spacing;
    }
    close();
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

// Appends the UTF-16BE code units of `text` in hexadecimal, as a CMap's destination string.
void appendUtf16Hex(PrTextBuffer& out, PrStringView text) {
    for (size_t at = 0; at < text.size;) {
        uint32_t c = 0;
        at += prWtf8DecodeScalar(text, at, &c);
        if (c >= 0x10000) {
            c -= 0x10000;
            drawWriterAppendHex(out, 0xD800 + (c >> 10), 2);
            drawWriterAppendHex(out, 0xDC00 + (c & 0x3ff), 2);
        } else {
            drawWriterAppendHex(out, c, 2);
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
        drawWriterAppendHex(entries, g, 2);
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
    pdfWriteStream(p, file, PrByteView{subset.data, subset.count});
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
    prPdfBuilderAddEntry(values, "FontBBox", pdfNumbers(values, bounds));
    prPdfBuilderAddEntry(values, "ItalicAngle", prPdfValueFromInteger(0));
    prPdfBuilderAddEntry(values, "Ascent", pdfNumber(units(metrics.ascent)));
    prPdfBuilderAddEntry(values, "Descent", pdfNumber(-units(metrics.descent)));
    prPdfBuilderAddEntry(values, "CapHeight", pdfNumber(units(metrics.capHeight)));
    prPdfBuilderAddEntry(values, "StemV", prPdfValueFromInteger(80));
    prPdfBuilderAddEntry(values, cff ? "FontFile3" : "FontFile2", prPdfValueFromReference(file));
    pdfWriteDictionary(p, descriptor);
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
            prPdfBuilderAdd(values, pdfNumber(f.widths.data[glyphs.data[end]], 2));
            ++end;
        } while (end < glyphs.count && glyphs.data[end] == glyphs.data[end - 1] + 1);
        prPdfBuilderAdd(values, prPdfBuilderEnd(values));
        i = end;
    }
    prPdfBuilderAddEntry(values, "W", prPdfBuilderEnd(values));
    pdfWriteDictionary(p, cidFont);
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
    pdfWriteDictionary(p, f.object);
    prTextBufferReset(&base);
    glyphs.reset();
}

} // namespace

void pdfGlyphs(void* PR_NULLABLE context, const PrFontGlyphRun* run, PrAffine2 transform,
        const PrDrawStroke* PR_NULLABLE stroke, const PrDrawTranslatePaint* paint) {
    PdfWriter& p = *static_cast<PdfWriter*>(context);
    PdfFont& font = fontOf(p, run->font);
    // A font with no subset holds bitmaps alone, whose glyphs the walk rasterizes with their text: what reaches the
    // format draws nothing.
    if (font.format == PrFontSubsetFormat_None)
        return;
    pdfBeginPainting(p);
    uint32_t fontNumber = uint32_t(&font - p.fonts.data);
    bool same = mapText(p, font, run);
    bool replaced = run->text.size != 0 && !same;
    if (replaced)
        pdfBeginActualText(p, run->text);
    if (stroke != nullptr) {
        // A stroke's width is in the space of the run, so the run's transform is the stroke's.
        pdfSave(p);
        pdfMatrix(pdfContent(p), transform);
        pdfOperation(pdfContent(p), PrPdfOperator_cm);
        float alpha = pdfSelectPaint(p, *paint, transform, true);
        pdfSelectState(p, 1, alpha, paint->blendMode);
        pdfStrokeState(p, pdfContent(p), stroke);
        showGlyphs(p, font, fontNumber, run, prAffine2Identity(), 1);
        pdfRestore(p);
    } else {
        float alpha = pdfSelectPaint(p, *paint, transform, false);
        pdfSelectState(p, alpha, 1, paint->blendMode);
        showGlyphs(p, font, fontNumber, run, transform, 0);
    }
    if (replaced)
        pdfEndActualText(p);
}

void pdfWriteFonts(PdfWriter& p) {
    for (PdfFont& font : p.fonts) {
        if (font.format == PrFontSubsetFormat_None)
            continue;
        completeMap(font);
        writeFont(p, font);
    }
}

void pdfResetFonts(PdfWriter& p) {
    for (PdfFont& f : p.fonts) {
        prFontRelease(f.font);
        f.used.reset();
        f.widths.reset();
        f.unicodeStart.reset();
        f.unicodeSize.reset();
        f.clusterStart.reset();
        f.clusterSize.reset();
        prTextBufferReset(&f.unicode);
    }
    p.fonts.clear();
    p.fontIndex.clear();
}

} // namespace pr_impl
