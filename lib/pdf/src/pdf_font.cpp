// Fonts (ISO 32000-2, 9.5 to 9.10).

#include "pdf/src/pdf_font.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/blob.h"
#include "pr/float.h"
#include "pr/font_glyph_name.h"
#include "pr/format.h"
#include "pr/mem.h"
#include "pr/sort.h"
#include "pr/string_ops.h"

#include "pdf/src/pdf_document.h"
#include "pdf/src/pdf_encoding.h"
#include "pdf/src/pdf_font_substitute.h"
#include "pdf/src/pdf_standard_fonts.h"

namespace pr_impl {

namespace {

// The most glyphs of a CIDToGIDMap that are read: every CID of two bytes.
constexpr uint32_t kMaxCids = 65536;

// The Mac OS Roman codes of the glyph names that Table 113 adds to MacRomanEncoding, and Euro, which replaces currency,
// by which a nonsymbolic TrueType font selects glyphs through its (1, 0) subtable (9.6.5.4).
struct MacAddition {
    const char* name;
    uint8_t code;
};
constexpr MacAddition kMacAdditions[] = {
    {"notequal", 0xad}, {"infinity", 0xb0}, {"lessequal", 0xb2}, {"greaterequal", 0xb3}, {"partialdiff", 0xb6},
    {"summation", 0xb7}, {"product", 0xb8}, {"pi", 0xb9}, {"integral", 0xba}, {"Omega", 0xbd}, {"radical", 0xc3},
    {"approxequal", 0xc5}, {"Delta", 0xc6}, {"lozenge", 0xd7}, {"Euro", 0xdb}, {"apple", 0xf0},
};

void diagnose(PrPdfDiagnostics* PR_NULLABLE diagnostics, PrPdfDiagnosticKind kind, uint32_t object, PrStringView detail) {
    pdfDocumentDiagnose(diagnostics, kind, PrPdfReference{.number = object}, detail);
}

// Returns the name without a subset's tag: six uppercase letters and a plus sign (9.9.2).
PrStringView withoutSubsetTag(PrStringView name) {
    if (name.size > 7 && name.data[6] == '+') {
        bool tag = true;
        for (uint32_t i = 0; i < 6; ++i)
            tag = tag && name.data[i] >= 'A' && name.data[i] <= 'Z';
        if (tag)
            return PrStringView{name.data + 7, name.size - 7};
    }
    return name;
}

// Returns the program that a font descriptor embeds, created from its stream, or null. Diagnoses one that does not
// load.
const PrFont* PR_NULLABLE embeddedProgram(PrPdfFile* file, const PrPdfValue& descriptor, uint32_t object,
        PrPdfDiagnostics* PR_NULLABLE diagnostics) {
    const char* keys[] = {"FontFile", "FontFile2", "FontFile3"};
    for (const char* key : keys) {
        PrPdfValue stream = pdfDocumentGet(file, descriptor, key);
        if (stream.kind != PrPdfKind_Stream)
            continue;
        PrPdfStreamData data{};
        PrStatus status = prPdfStreamDecode(file, &stream, &data);
        if (data.data == nullptr || data.filter != PrPdfFilter_None) {
            prBlobRelease(data.data);
            diagnose(diagnostics, PrPdfDiagnosticKind_ResourceDamaged, object,
                "a font's program does not decode, and a substitute draws its glyphs");
            return nullptr;
        }
        (void)status;
        const PrFont* font = nullptr;
        PrStatus created = prFontCreate(data.data, 0, nullptr, &font);
        prBlobRelease(data.data);
        if (created != PrStatus_Ok) {
            diagnose(diagnostics, PrPdfDiagnosticKind_ResourceDamaged, object,
                "a font's program is not a font that loads, and a substitute draws its glyphs");
            return nullptr;
        }
        return font;
    }
    return nullptr;
}

// Returns the script of the ideographs of a CJK character collection, as a CMap to Unicode that
// pdfCMapCollectionToUnicode read names it, or Zzzz for another.
PrScript collectionScript(const PdfCMap& collection) {
    PrStringView ordering{collection.ordering};
    if (ordering == "GB1")
        return PrScript_Hans;
    if (ordering == "CNS1")
        return PrScript_Hant;
    if (ordering == "Japan1")
        return PrScript_Jpan;
    if (ordering == "Korea1" || ordering == "KR")
        return PrScript_Kore;
    return PrScript_Zzzz;
}

// Returns the value of a font descriptor's FontStretch as a percent of the normal width (Table 120), or 0.
float stretchOf(const PrPdfValue& value) {
    struct Stretch {
        const char* name;
        float width;
    };
    static constexpr Stretch kStretches[] = {
        {"UltraCondensed", 50}, {"ExtraCondensed", 62.5f}, {"Condensed", 75}, {"SemiCondensed", 87.5f},
        {"Normal", 100}, {"SemiExpanded", 112.5f}, {"Expanded", 125}, {"ExtraExpanded", 150},
        {"UltraExpanded", 200},
    };
    for (const Stretch& stretch : kStretches) {
        if (prPdfValueIsName(&value, stretch.name))
            return stretch.width;
    }
    return 0;
}

// Returns the name of a BaseFont without its subset's tag, or the empty view if it is no name.
PrStringView baseFontName(const PrPdfValue& value) {
    if (value.kind != PrPdfKind_Name)
        return PrStringView{};
    return withoutSubsetTag(prPdfValueName(&value));
}

// Returns the number of the value, or `fallback`.
double numberOr(PrPdfFile* file, const PrPdfValue& value, double fallback) {
    double out = fallback;
    pdfDocumentNumber(file, value, &out);
    return out;
}

// Returns what a font's name and descriptor say of its design, for a substitute.
PdfFontRequest requestOf(PrPdfFile* file, PrStringView baseFont, const PrPdfValue& descriptor) {
    PrPdfValue family = pdfDocumentGet(file, descriptor, "FontFamily");
    PrStringView familyName{};
    if (family.kind == PrPdfKind_String)
        familyName = PrStringView{reinterpret_cast<const char*>(family.string), family.count};
    return PdfFontRequest{
        .name = baseFont,
        .family = familyName,
        .flags = uint32_t(numberOr(file, pdfDocumentGet(file, descriptor, "Flags"), 0)),
        .weight = float(numberOr(file, pdfDocumentGet(file, descriptor, "FontWeight"), 0)),
        .stemV = float(numberOr(file, pdfDocumentGet(file, descriptor, "StemV"), 0)),
        .italicAngle = float(numberOr(file, pdfDocumentGet(file, descriptor, "ItalicAngle"), 0)),
        .width = stretchOf(pdfDocumentGet(file, descriptor, "FontStretch")),
    };
}

// Returns the glyph of the Unicode code point that a glyph name stands for, in the program's Unicode cmap.
uint16_t glyphByUnicode(const PrFont* program, PrStringView name, PrFontGlyphNames list) {
    uint32_t codePoints[4];
    if (prFontGlyphNameCodePoints(name, list, codePoints, 4) != 1)
        return 0;
    return prFontCodePointGlyph(program, codePoints[0]);
}

// Returns the Mac OS Roman code of a glyph name (9.6.5.4): MacRomanEncoding's with Table 113's additions, or -1.
int32_t macOsRomanCode(PrStringView name) {
    for (const MacAddition& addition : kMacAdditions) {
        if (name == PrStringView{addition.name})
            return addition.code;
    }
    for (uint32_t code = 0; code < 256; ++code) {
        if (pdfEncodingGlyphName(PdfEncoding_MacRoman, code) == name)
            return int32_t(code);
    }
    return -1;
}

// Reads a CMap: a predefined one by name, or an embedded stream with the CMaps that it uses. Returns false if it is
// neither.
bool readCMap(PrPdfFile* file, const PrPdfValue& value, PdfCMap& out, uint32_t depth);

void useCMap(PrPdfFile* file, PrStringView name, PdfCMap& out, uint32_t depth) {
    if (depth > 4)
        return;
    PrPdfValue named = prPdfValueFromName(name);
    PdfCMap parent{};
    if (readCMap(file, named, parent, depth + 1)) {
        for (const PdfCMapCodespace& range : parent.codespaces)
            out.codespaces.push(range);
        for (const PdfCMapRange& range : parent.cids)
            out.cids.push(range);
        for (const PdfCMapRange& range : parent.notdefs)
            out.notdefs.push(range);
    }
    pdfCMapReset(parent);
}

bool readCMap(PrPdfFile* file, const PrPdfValue& value, PdfCMap& out, uint32_t depth) {
    if (value.kind == PrPdfKind_Name)
        return pdfCMapPredefined(prPdfValueName(&value), out);
    if (value.kind != PrPdfKind_Stream)
        return false;
    PrPdfStreamData data{};
    prPdfStreamDecode(file, &value, &data);
    if (data.data == nullptr)
        return false;
    // A stream's UseCMap entry names the CMap that it uses, as usecmap in its program does.
    PrPdfValue use = pdfDocumentGet(file, value, "UseCMap");
    if (use.kind == PrPdfKind_Name || use.kind == PrPdfKind_Stream) {
        PdfCMap parent{};
        if (readCMap(file, use, parent, depth + 1)) {
            out.codespaces.append(parent.codespaces.data, parent.codespaces.count);
            out.cids.append(parent.cids.data, parent.cids.count);
            out.notdefs.append(parent.notdefs.data, parent.notdefs.count);
        }
        pdfCMapReset(parent);
    }
    bool ok = pdfCMapParse(prBlobBytes(data.data), out, [&](PrStringView name, PdfCMap& cmap) {
        useCMap(file, name, cmap, depth);
    });
    prBlobRelease(data.data);
    PrPdfValue wmode = pdfDocumentGet(file, value, "WMode");
    if (wmode.kind == PrPdfKind_Integer)
        out.vertical = wmode.integer == 1;
    return ok;
}

// Reads the CMap from the CIDs of the character collection of a CIDSystemInfo dictionary to Unicode into `out`, which
// is empty. Returns false if the dictionary names no collection that has one.
bool readCollection(PrPdfFile* file, const PrPdfValue& info, PdfCMap& out) {
    PrPdfValue registry = pdfDocumentGet(file, info, "Registry");
    PrPdfValue ordering = pdfDocumentGet(file, info, "Ordering");
    if (registry.kind != PrPdfKind_String || ordering.kind != PrPdfKind_String)
        return false;
    return pdfCMapCollectionToUnicode(PrStringView{reinterpret_cast<const char*>(registry.string), registry.count},
        PrStringView{reinterpret_cast<const char*>(ordering.string), ordering.count}, out);
}

// Reads the font's ToUnicode CMap.
void readToUnicode(PrPdfFile* file, const PrPdfValue& dictionary, PdfFont& font) {
    PrPdfValue toUnicode = pdfDocumentGet(file, dictionary, "ToUnicode");
    if (toUnicode.kind != PrPdfKind_Stream)
        return;
    PrPdfStreamData data{};
    prPdfStreamDecode(file, &toUnicode, &data);
    if (data.data == nullptr)
        return;
    font.hasToUnicode = pdfCMapParse(prBlobBytes(data.data), font.toUnicode, [](PrStringView, PdfCMap&) {});
    prBlobRelease(data.data);
}

// Reads the encoding of a simple font (9.6.5): the base encoding's names, then /Differences over them. Returns whether
// the font gives an encoding.
bool readEncoding(PrPdfFile* file, const PrPdfValue& dictionary, PdfFont& font, PdfEncoding base) {
    PrPdfValue encoding = pdfDocumentGet(file, dictionary, "Encoding");
    PdfEncoding chosen = base;
    bool given = false;
    if (encoding.kind == PrPdfKind_Name) {
        PdfEncoding named = pdfEncodingFromName(prPdfValueName(&encoding));
        if (named != PdfEncoding_Count) {
            chosen = named;
            given = true;
        }
    } else if (encoding.kind == PrPdfKind_Dictionary) {
        given = true;
        PrPdfValue baseEncoding = pdfDocumentGet(file, encoding, "BaseEncoding");
        if (baseEncoding.kind == PrPdfKind_Name) {
            PdfEncoding named = pdfEncodingFromName(prPdfValueName(&baseEncoding));
            if (named != PdfEncoding_Count)
                chosen = named;
        }
    }
    if (chosen != PdfEncoding_Count) {
        for (uint32_t code = 0; code < 256; ++code)
            font.names[code] = pdfEncodingGlyphName(chosen, code);
    }
    if (encoding.kind == PrPdfKind_Dictionary) {
        PrPdfValue differences = pdfDocumentGet(file, encoding, "Differences");
        int64_t code = -1;
        for (uint32_t i = 0; differences.kind == PrPdfKind_Array && i < differences.count; ++i) {
            PrPdfValue item = prPdfFileResolve(file, &differences.items[i]);
            if (item.kind == PrPdfKind_Integer) {
                code = item.integer;
            } else if (item.kind == PrPdfKind_Name && code >= 0) {
                if (code < 256)
                    font.names[code] = prPdfValueName(&item);
                ++code;
            }
        }
    }
    return given;
}

// Selects the glyphs of a simple font by its program's kind (9.6.5.2 to 9.6.5.4).
void selectGlyphs(PdfFont& font, uint32_t flags, bool encodingGiven, bool trueType) {
    const PrFont* program = font.program;
    if (program == nullptr)
        return;
    PrFontGlyphNames list = font.zapfDingbats ? PrFontGlyphNames_ZapfDingbats : PrFontGlyphNames_Agl;
    bool symbolic = (flags & kPdfFontSymbolic) != 0;
    bool has31 = false;
    bool has30 = false;
    bool has10 = false;
    prFontCmapGlyph(program, 3, 1, 0, &has31);
    prFontCmapGlyph(program, 3, 0, 0, &has30);
    prFontCmapGlyph(program, 1, 0, 0, &has10);
    bool named = prFontGlyphName(program, 1).size != 0 && !trueType;
    for (uint32_t code = 0; code < 256; ++code) {
        PrStringView name = font.names[code];
        uint16_t glyph = 0;
        if (trueType && !font.substituted) {
            if (!symbolic && has31 && name.size != 0) {
                glyph = glyphByUnicode(program, name, list);
            } else if (!symbolic && has10 && name.size != 0) {
                int32_t mac = macOsRomanCode(name);
                if (mac >= 0)
                    glyph = prFontCmapGlyph(program, 1, 0, uint32_t(mac), nullptr);
            }
            if (glyph == 0 && (symbolic || !has31) && has30) {
                const uint32_t prefixes[] = {0, 0xf000, 0xf100, 0xf200};
                for (uint32_t prefix : prefixes) {
                    if (glyph == 0)
                        glyph = prFontCmapGlyph(program, 3, 0, prefix + code, nullptr);
                }
            }
            if (glyph == 0 && (symbolic || !has31) && has10)
                glyph = prFontCmapGlyph(program, 1, 0, code, nullptr);
            if (glyph == 0 && name.size != 0)
                glyph = prFontNamedGlyph(program, name);
            // A font that is marked symbolic yet maps only Unicode is read as its codes, as writers intend.
            if (glyph == 0 && has31 && (symbolic || name.size == 0))
                glyph = prFontCmapGlyph(program, 3, 1, code, nullptr);
        } else if (!font.substituted) {
            // A Type 1 or CFF program: the encoding's name, or the program's own encoding for a code that the font's
            // encoding leaves undefined or that a symbolic font does not encode.
            if (name.size != 0)
                glyph = prFontNamedGlyph(program, name);
            if (glyph == 0 && name.size != 0 && !named)
                glyph = glyphByUnicode(program, name, list);
            if (glyph == 0 && (!encodingGiven || name.size == 0 || symbolic))
                glyph = prFontEncodingGlyph(program, code);
        } else {
            // A substitute: the Unicode of the name, or the name itself.
            if (name.size != 0)
                glyph = glyphByUnicode(program, name, list);
            if (glyph == 0 && name.size != 0)
                glyph = prFontNamedGlyph(program, name);
            if (glyph == 0 && name.size == 0 && symbolic)
                glyph = prFontCmapGlyph(program, 3, 0, 0xf000 + code, nullptr);
        }
        font.glyphs[code] = glyph;
    }
}

// Fits a substitute's glyph of advance `programWidth` to `width`, the font's, as PdfFontChar::scaleX and offsetX do. A
// glyph is never stretched: a wider one would change the substitute's design more than the room around it does.
void fitGlyph(float width, float programWidth, float* scale, float* offset) {
    *scale = 1;
    *offset = 0;
    if (programWidth <= 0 || width <= 0)
        return;
    if (programWidth > width)
        *scale = prF32Max(width / programWidth, 0.25f);
    else
        *offset = (width - programWidth) / 2;
}

// Reads the widths of a simple font (9.6.2): /Widths from /FirstChar, MissingWidth outside them, or with none, the
// standard font's or the program's. `scale` takes a width of glyph space to text space.
void readSimpleWidths(PrPdfFile* file, const PrPdfValue& dictionary, const PrPdfValue& descriptor, PdfFont& font,
        const PdfStandardFont* PR_NULLABLE standard, float scale) {
    PrPdfValue widths = pdfDocumentGet(file, dictionary, "Widths");
    double first = numberOr(file, pdfDocumentGet(file, dictionary, "FirstChar"), 0);
    float missing = float(numberOr(file, pdfDocumentGet(file, descriptor, "MissingWidth"), 0)) * scale;
    bool given = widths.kind == PrPdfKind_Array && widths.count != 0;
    for (uint32_t code = 0; code < 256; ++code) {
        float width = -1;
        if (given) {
            int64_t at = int64_t(code) - int64_t(first);
            double w = 0;
            if (at >= 0 && at < int64_t(widths.count) && pdfDocumentNumber(file, widths.items[at], &w))
                width = float(w) * scale;
            else
                width = missing;
        } else if (standard != nullptr) {
            PrStringView name = font.names[code].size != 0 ? font.names[code] : pdfStandardFontCodeName(*standard, code);
            int32_t w = name.size != 0 ? pdfStandardFontWidth(*standard, name) : -1;
            width = w >= 0 ? float(w) / 1000 : missing;
        }
        float programWidth = 0;
        if (font.program != nullptr && font.glyphs[code] != 0)
            programWidth = prFontGlyphAdvance(font.program, font.glyphs[code], 0);
        if (width < 0)
            width = programWidth;
        font.widths[code] = width;
        font.scales[code] = 1;
        font.offsets[code] = 0;
        if (font.substituted)
            fitGlyph(width, programWidth, &font.scales[code], &font.offsets[code]);
    }
}

// Reads a simple font: Type1, MMType1 or TrueType.
void readSimple(PrPdfFile* file, const PrPdfValue& dictionary, uint32_t object, PrFontSet* PR_NULLABLE fonts,
        PrPdfDiagnostics* PR_NULLABLE diagnostics, PdfFont& font, bool trueType) {
    PrPdfValue descriptor = pdfDocumentGet(file, dictionary, "FontDescriptor");
    PrPdfValue baseFontValue = pdfDocumentGet(file, dictionary, "BaseFont");
    PrStringView baseFont = baseFontName(baseFontValue);
    PdfFontRequest request = requestOf(file, baseFont, descriptor);
    PdfFontDesign design = pdfFontDesign(request);
    uint32_t flags = request.flags;
    font.program = embeddedProgram(file, descriptor, object, diagnostics);
    const PdfStandardFont* standard = design.standard;
    if (descriptor.kind != PrPdfKind_Dictionary && standard != nullptr)
        flags = standard->flags;
    font.zapfDingbats = standard != nullptr && PrStringView{standard->name} == "ZapfDingbats";
    // A program from the font file is drawn; a font without one is drawn in a substitute.
    if (font.program == nullptr) {
        font.substituted = true;
        if (fonts != nullptr)
            font.program = pdfFontSubstitute(fonts, request, design, PrScript_Zzzz);
        if (font.program == nullptr)
            diagnose(diagnostics, PrPdfDiagnosticKind_ResourceUnsupported, object,
                "a font is not embedded and has no substitute, and its text draws nothing");
    }
    // The base encoding: the program's own for a Type 1 font and a symbolic standard font, and otherwise Standard.
    PdfEncoding base = PdfEncoding_Standard;
    bool symbolicStandard = standard != nullptr && (standard->flags & kPdfFontSymbolic) != 0;
    if (symbolicStandard)
        base = PrStringView{standard->name} == "Symbol" ? PdfEncoding_Symbol : PdfEncoding_ZapfDingbats;
    else if (!trueType && !font.substituted)
        base = PdfEncoding_Count;
    if (trueType && (flags & kPdfFontSymbolic) != 0 && !font.substituted)
        base = PdfEncoding_Count;
    bool given = readEncoding(file, dictionary, font, base);
    if (symbolicStandard && font.substituted)
        flags |= kPdfFontSymbolic;
    selectGlyphs(font, flags, given, trueType);
    readSimpleWidths(file, dictionary, descriptor, font, standard, 0.001f);
}

// Reads a Type 3 font (9.6.4).
void readType3(PrPdfFile* file, const PrPdfValue& dictionary, PdfFont& font) {
    font.matrix = PrAffine2{0.001f, 0, 0, 0.001f, 0, 0};
    pdfDocumentMatrix(file, pdfDocumentGet(file, dictionary, "FontMatrix"), &font.matrix);
    font.charProcs = pdfDocumentGet(file, dictionary, "CharProcs");
    font.resources = pdfDocumentGet(file, dictionary, "Resources");
    readEncoding(file, dictionary, font, PdfEncoding_Count);
    PrPdfValue descriptor = pdfDocumentGet(file, dictionary, "FontDescriptor");
    // Widths are in glyph space, which the font matrix maps to text space.
    readSimpleWidths(file, dictionary, descriptor, font, nullptr, 1);
    for (uint32_t code = 0; code < 256; ++code)
        font.widths[code] *= font.matrix.a;
}

// Reads W or W2 (9.7.4.3): `c [values...]` and `first last values`, each entry `group` numbers.
void readCidWidths(PrPdfFile* file, const PrPdfValue& array, uint32_t group, RawArray<PdfFont::Widths>& out) {
    if (array.kind != PrPdfKind_Array)
        return;
    uint32_t i = 0;
    while (i < array.count) {
        double first = 0;
        if (!pdfDocumentNumber(file, array.items[i], &first) || i + 1 >= array.count)
            break;
        PrPdfValue next = prPdfFileResolve(file, &array.items[i + 1]);
        if (next.kind == PrPdfKind_Array) {
            for (uint32_t k = 0; k + group <= next.count; k += group) {
                PdfFont::Widths entry{};
                entry.first = uint32_t(first) + k / group;
                entry.last = entry.first;
                for (uint32_t g = 0; g < group; ++g) {
                    double value = 0;
                    pdfDocumentNumber(file, next.items[k + g], &value);
                    entry.value[g] = float(value) / 1000;
                }
                out.push(entry);
            }
            i += 2;
        } else {
            double last = 0;
            if (!pdfDocumentNumber(file, next, &last) || i + 1 + group >= array.count + 1)
                break;
            PdfFont::Widths entry{.first = uint32_t(first), .last = uint32_t(last)};
            for (uint32_t g = 0; g < group; ++g) {
                double value = 0;
                if (i + 2 + g < array.count)
                    pdfDocumentNumber(file, array.items[i + 2 + g], &value);
                entry.value[g] = float(value) / 1000;
            }
            out.push(entry);
            i += 2 + group;
        }
    }
    stableSortItems(Span<PdfFont::Widths>(out.data, out.count),
        [](const PdfFont::Widths& a, const PdfFont::Widths& b) { return a.first < b.first; });
}

// Returns the entry of the widths that holds the CID, or null.
const PdfFont::Widths* PR_NULLABLE findWidths(const RawArray<PdfFont::Widths>& widths, uint32_t cid) {
    uint32_t low = 0;
    uint32_t high = widths.count;
    while (low < high) {
        uint32_t middle = (low + high) / 2;
        if (widths.data[middle].first <= cid)
            low = middle + 1;
        else
            high = middle;
    }
    for (uint32_t i = low; i-- > 0 && low - i <= 4;) {
        if (cid >= widths.data[i].first && cid <= widths.data[i].last)
            return &widths.data[i];
    }
    return nullptr;
}

// Reads a composite font (9.7).
void readComposite(PrPdfFile* file, const PrPdfValue& dictionary, uint32_t object, PrFontSet* PR_NULLABLE fonts,
        PrPdfDiagnostics* PR_NULLABLE diagnostics, PdfFont& font) {
    PrPdfValue encoding = pdfDocumentGet(file, dictionary, "Encoding");
    if (!readCMap(file, encoding, font.encoding, 0)) {
        diagnose(diagnostics, PrPdfDiagnosticKind_ResourceUnsupported, object,
            "a composite font's CMap is not one that is read, and Identity-H stands for it");
        pdfCMapReset(font.encoding);
        font.encoding = PdfCMap{};
        pdfCMapIdentity(font.encoding, false);
    }
    font.vertical = font.encoding.vertical;
    PrPdfValue descendants = pdfDocumentGet(file, dictionary, "DescendantFonts");
    PrPdfValue cidFont = pdfDocumentItem(file, descendants, 0);
    // The text of a CID (9.10.2), which ToUnicode gives first: by the collection of the CMap, as it declares it or its
    // stream does, or else of the CIDFont. Identity-H and Identity-V are of no collection that has text.
    font.hasCollection =
        pdfCMapCollectionToUnicode(PrStringView{font.encoding.registry}, PrStringView{font.encoding.ordering},
            font.collection) ||
        (encoding.kind == PrPdfKind_Stream &&
            readCollection(file, pdfDocumentGet(file, encoding, "CIDSystemInfo"), font.collection)) ||
        readCollection(file, pdfDocumentGet(file, cidFont, "CIDSystemInfo"), font.collection);
    PrPdfValue subtype = pdfDocumentGet(file, cidFont, "Subtype");
    bool trueType = prPdfValueIsName(&subtype, "CIDFontType2");
    PrPdfValue descriptor = pdfDocumentGet(file, cidFont, "FontDescriptor");
    PrPdfValue baseFontValue = pdfDocumentGet(file, cidFont, "BaseFont");
    if (baseFontValue.kind != PrPdfKind_Name)
        baseFontValue = pdfDocumentGet(file, dictionary, "BaseFont");
    PrStringView baseFont = baseFontName(baseFontValue);
    font.program = embeddedProgram(file, descriptor, object, diagnostics);
    if (font.program == nullptr) {
        PdfFontRequest request = requestOf(file, baseFont, descriptor);
        PdfFontDesign design = pdfFontDesign(request);
        // The CIDs of a TrueType CIDFont of no collection are glyph indices (9.7.4.2), which the font that BaseFont
        // names draws as the writer's did. Without it, they are read as the standard Macintosh order, which a
        // substitute draws by their text.
        if (trueType && !font.hasCollection && fonts != nullptr)
            font.program = pdfFontNamed(fonts, request, design);
        if (font.program == nullptr) {
            font.substituted = true;
            font.macGlyphOrder = trueType && !font.hasCollection;
            if (fonts != nullptr)
                font.program = pdfFontSubstitute(fonts, request, design,
                    font.hasCollection ? collectionScript(font.collection) : PrScript_Zzzz);
            if (font.program == nullptr)
                diagnose(diagnostics, PrPdfDiagnosticKind_ResourceUnsupported, object,
                    "a font is not embedded and has no substitute, and its text draws nothing");
        }
    }
    font.cidIdentity = true;
    if (trueType) {
        PrPdfValue map = pdfDocumentGet(file, cidFont, "CIDToGIDMap");
        if (map.kind == PrPdfKind_Stream) {
            PrPdfStreamData data{};
            prPdfStreamDecode(file, &map, &data);
            if (data.data != nullptr) {
                PrByteView bytes = prBlobBytes(data.data);
                for (size_t i = 0; i + 1 < bytes.size && i / 2 < kMaxCids; i += 2)
                    font.cidToGid.push(uint16_t(bytes.data[i] << 8 | bytes.data[i + 1]));
                font.cidIdentity = false;
                prBlobRelease(data.data);
            }
        }
    }
    font.defaultWidth = float(numberOr(file, pdfDocumentGet(file, cidFont, "DW"), 1000)) / 1000;
    readCidWidths(file, pdfDocumentGet(file, cidFont, "W"), 1, font.horizontal);
    float dw2[2] = {880, -1000};
    pdfDocumentNumbers(file, pdfDocumentGet(file, cidFont, "DW2"), dw2, 2);
    font.defaultVertical[0] = dw2[0] / 1000;
    font.defaultVertical[1] = dw2[1] / 1000;
    readCidWidths(file, pdfDocumentGet(file, cidFont, "W2"), 3, font.verticalWidths);
}

} // namespace

PdfFont* PR_NULLABLE pdfFontCreate(PrPdfFile* file, const PrPdfValue& dictionary, uint32_t object,
        PrFontSet* PR_NULLABLE fonts, PrPdfDiagnostics* PR_NULLABLE diagnostics) {
    if (dictionary.kind != PrPdfKind_Dictionary)
        return nullptr;
    PrPdfValue subtype = pdfDocumentGet(file, dictionary, "Subtype");
    PdfFont* font = allocZeroed<PdfFont>();
    if (prPdfValueIsName(&subtype, "Type0")) {
        font->kind = PdfFontKind_Composite;
        readComposite(file, dictionary, object, fonts, diagnostics, *font);
    } else if (prPdfValueIsName(&subtype, "Type3")) {
        font->kind = PdfFontKind_Type3;
        readType3(file, dictionary, *font);
    } else {
        // Type1 and MMType1, and a font of no known subtype, which is read as Type 1 is.
        font->kind = PdfFontKind_Simple;
        bool trueType = prPdfValueIsName(&subtype, "TrueType");
        if (!trueType && !prPdfValueIsName(&subtype, "Type1") && !prPdfValueIsName(&subtype, "MMType1"))
            diagnose(diagnostics, PrPdfDiagnosticKind_ResourceDamaged, object,
                "a font is of no known subtype, and is read as a Type 1 font");
        readSimple(file, dictionary, object, fonts, diagnostics, *font, trueType);
    }
    readToUnicode(file, dictionary, *font);
    return font;
}

void pdfFontDestroy(PdfFont* PR_NULLABLE font) {
    if (font == nullptr)
        return;
    prFontRelease(font->program);
    pdfCMapReset(font->encoding);
    pdfCMapReset(font->toUnicode);
    pdfCMapReset(font->collection);
    font->cidToGid.reset();
    font->horizontal.reset();
    font->verticalWidths.reset();
    prMemoryFree(font);
}

uint32_t pdfFontNext(const PdfFont& font, const uint8_t* data, size_t size, PdfFontChar* out) {
    *out = PdfFontChar{.scaleX = 1};
    if (size == 0)
        return 0;
    if (font.kind != PdfFontKind_Composite) {
        uint32_t code = data[0];
        out->code = code;
        out->bytes = 1;
        out->glyph = font.glyphs[code];
        out->displacement = PrVec2{font.widths[code], 0};
        out->scaleX = font.scales[code] != 0 ? font.scales[code] : 1;
        out->offsetX = font.offsets[code];
        out->wordSpace = code == 32;
        if (font.hasToUnicode)
            out->textCount = pdfCMapUnicode(font.toUnicode, code, 1, out->text);
        PrStringView name = font.names[code];
        if (out->textCount == 0 && name.size == 0 && font.program != nullptr && out->glyph != 0 && !font.substituted)
            name = prFontGlyphName(font.program, out->glyph);
        if (out->textCount == 0 && name.size != 0)
            out->textCount = prFontGlyphNameCodePoints(name,
                font.zapfDingbats ? PrFontGlyphNames_ZapfDingbats : PrFontGlyphNames_Agl, out->text,
                kPdfCMapMaxCodePoints);
        out->textCount = out->textCount < kPdfCMapMaxCodePoints ? out->textCount : kPdfCMapMaxCodePoints;
        return 1;
    }
    uint32_t code = 0;
    uint32_t bytes = pdfCMapNextCode(font.encoding, data, size, &code);
    uint32_t cid = pdfCMapCid(font.encoding, code, bytes);
    out->code = code;
    out->bytes = bytes;
    out->cid = cid;
    out->wordSpace = bytes == 1 && code == 32;
    if (font.hasToUnicode)
        out->textCount = pdfCMapUnicode(font.toUnicode, code, bytes, out->text);
    if (out->textCount == 0 && font.hasCollection)
        out->textCount = pdfCMapUnicode(font.collection, cid, 2, out->text);
    if (out->textCount == 0 && font.macGlyphOrder) {
        uint32_t glyph = font.cidIdentity ? cid : cid < font.cidToGid.count ? font.cidToGid.data[cid] : 0;
        out->textCount = prFontGlyphNameCodePoints(prFontMacGlyphName(glyph), PrFontGlyphNames_Agl, out->text,
            kPdfCMapMaxCodePoints);
        out->textCount = out->textCount < kPdfCMapMaxCodePoints ? out->textCount : kPdfCMapMaxCodePoints;
    }
    if (font.program != nullptr) {
        if (font.substituted) {
            // A substitute has none of the font's CIDs, and draws the glyph of the character's text: its vertical form
            // (the vert feature) if the CID is the character's vertical form in its collection.
            if (out->textCount != 0)
                out->glyph = prFontCodePointGlyph(font.program, out->text[0]);
            if (out->glyph != 0 && font.hasCollection && pdfCMapVerticalForm(font.collection, cid))
                out->glyph = prFontFeatureGlyph(font.program, PR_FONT_TAG('v', 'e', 'r', 't'), out->glyph);
        } else if (!font.cidIdentity) {
            out->glyph = cid < font.cidToGid.count ? font.cidToGid.data[cid] : 0;
        } else {
            out->glyph = prFontCidGlyph(font.program, cid);
        }
        // Else the text of a font's own glyph is that of its name.
        if (out->textCount == 0 && !font.substituted && out->glyph != 0) {
            out->textCount = prFontGlyphNameCodePoints(prFontGlyphName(font.program, out->glyph),
                PrFontGlyphNames_Agl, out->text, kPdfCMapMaxCodePoints);
            out->textCount = out->textCount < kPdfCMapMaxCodePoints ? out->textCount : kPdfCMapMaxCodePoints;
        }
    }
    const PdfFont::Widths* w = findWidths(font.horizontal, cid);
    float width = w != nullptr ? w->value[0] : font.defaultWidth;
    if (font.substituted && out->glyph != 0) {
        float programWidth = prFontGlyphAdvance(font.program, out->glyph, 0);
        if (!font.vertical)
            fitGlyph(width, programWidth, &out->scaleX, &out->offsetX);
    }
    if (!font.vertical) {
        out->displacement = PrVec2{width, 0};
        return bytes;
    }
    const PdfFont::Widths* v = findWidths(font.verticalWidths, cid);
    if (v != nullptr) {
        out->displacement = PrVec2{0, v->value[0]};
        out->origin = PrVec2{v->value[1], v->value[2]};
    } else {
        out->displacement = PrVec2{0, font.defaultVertical[1]};
        out->origin = PrVec2{width / 2, font.defaultVertical[0]};
    }
    return bytes;
}

PrPdfValue pdfFontCharProc(PrPdfFile* file, const PdfFont& font, uint32_t code, uint32_t* object) {
    *object = kPrPdfObjectNone;
    if (code > 255 || font.names[code].size == 0 || font.charProcs.kind != PrPdfKind_Dictionary)
        return prPdfValueNull();
    const PrPdfValue* entry = prPdfDictionaryFind(&font.charProcs, font.names[code]);
    if (entry == nullptr)
        return prPdfValueNull();
    if (entry->kind == PrPdfKind_Reference)
        *object = entry->reference.number;
    return prPdfFileResolve(file, entry);
}

} // namespace pr_impl
