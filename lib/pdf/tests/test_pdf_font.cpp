#include "pr/font.h"
#include "pr/font_bundle.h"
#include "pr/font_glyph_name.h"
#include "pr/font_set.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "pdf/src/pdf_cmap.h"
#include "pdf/src/pdf_font_substitute.h"
#include "pdf/src/pdf_standard_fonts.h"
#include "tools/harness/harness_resources.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

constexpr const char* kStandard[] = {
    "Courier", "Courier-Bold", "Courier-BoldOblique", "Courier-Oblique", "Helvetica",
    "Helvetica-Bold", "Helvetica-BoldOblique", "Helvetica-Oblique", "Symbol", "Times-Bold", "Times-BoldItalic",
    "Times-Italic", "Times-Roman", "ZapfDingbats",
};

// Glyphs of a family, by name.
struct Glyphs {
    const char* family;
    const char* names[14];
};

// The glyphs whose widths in PrFontBundle_Standard14 are not those of Adobe's AFM files, in at least one face of the
// family. Tinos and Arimo have the metrics of Times New Roman and Arial, which are Times's and Helvetica's for the
// character set that those fonts first had, and not for the glyphs that Adobe's fonts added in 1997: the Central
// European letters with a caron beside them, and the math symbols. Their plus-minus, divide, mu and macron are of their
// own designs. LeviSymbol's euro and Apple logo are its own.
constexpr Glyphs kOtherWidths[] = {
    {
        "Times", {
            "Delta", "Lcaron", "dcaron", "divide", "lcaron", "lozenge", "macron", "mu", "partialdiff", "plusminus",
            "radical", "summation", "tcaron",
        },
    },
    {
        "Helvetica", {
            "Delta", "commaaccent", "dcaron", "divide", "imacron", "lcaron", "lozenge", "mu", "partialdiff",
            "plusminus", "radical", "summation", "tcaron",
        },
    },
    {"Symbol", {"Euro", "apple"}},
};

// The glyphs that PrFontBundle_Standard14 lacks: the comma accent, which Adobe's fonts have as a glyph of its own and
// Unicode only in its private use area, and ZapfDingbats's ornamental brackets, which Levibats lacks.
constexpr Glyphs kLacking[] = {
    {"Times", {"commaaccent"}},
    {"Courier", {"commaaccent"}},
    {
        "ZapfDingbats", {
            "a85", "a86", "a87", "a88", "a89", "a90", "a91", "a92", "a93", "a94", "a95", "a96", "a205",
            "a206",
        },
    },
};

template <size_t N>
bool listed(const Glyphs (&list)[N], PrStringView family, PrStringView glyph) {
    for (const Glyphs& glyphs : list) {
        for (const char* name : glyphs.names) {
            if (name != nullptr && PrStringView{glyphs.family} == family && PrStringView{name} == glyph)
                return true;
        }
    }
    return false;
}

// The design of a font named `name`, with the descriptor's values of `request` but its name.
PdfFontDesign designOf(PrStringView name, PdfFontRequest request = {}) {
    request.name = name;
    return pdfFontDesign(request);
}

// The name of the standard font that the design stands for, or empty.
PrStringView standardName(const PdfFontDesign& design) {
    return design.standard != nullptr ? PrStringView{design.standard->name} : PrStringView{};
}

// The family name of the font.
String familyOf(const PrFont* font) {
    PrRawString name = prFontFamilyName(font);
    String out(prRawStringView(&name));
    prRawStringReset(&name);
    return out;
}

// A predefined CMap, read when it is made and freed when it goes out of scope.
struct Predefined {
    PdfCMap cmap{};
    bool found;

    explicit Predefined(PrStringView name) : found(pdfCMapPredefined(name, cmap)) {}
    ~Predefined() { pdfCMapReset(cmap); }

    // The CID of the code of the bytes, which the codespace reads as one code.
    template <size_t N>
    uint32_t cid(const uint8_t (&bytes)[N]) const {
        uint32_t code = 0;
        uint32_t read = pdfCMapNextCode(cmap, bytes, N, &code);
        CHECK(read == N);
        return pdfCMapCid(cmap, code, read);
    }
};

} // namespace

} // namespace pr_impl

using namespace harness;
using namespace pr_impl;

// lib/pdf lays out a font that does not embed its program by the widths of Adobe's AFM files, whatever fonts the host
// draws it in. The bundle that substitutes for the standard 14 fonts has those widths, glyph by glyph, but for the
// glyphs that it is known to differ in or lack.
TEST_CASE("pdf font: PrFontBundle_Standard14 has the widths of the standard 14 fonts' AFM files") {
    PrFontSet* fonts = prFontSetCreate(nullptr);
    PrFontBundle bundle = PrFontBundle_Standard14;
    REQUIRE(prFontBundleInstall(fonts, programResources(), &bundle, 1) == prFontBundleFileCount(&bundle, 1));
    uint32_t same = 0;
    for (const char* name : kStandard) {
        const PdfStandardFont* standard = pdfStandardFont(name);
        REQUIRE(standard != nullptr);
        PrStringView family{standard->family};
        PrFontStyle style = prFontStyleDefault();
        style.weight = standard->weight >= 600 ? 700 : 400;
        style.slope = standard->italicAngle != 0 ? PrFontSlope_Italic : PrFontSlope_Normal;
        PrFontMatch* match = prFontMatchCreate();
        prFontSetMatch(fonts, prFontFamilyFromName(family), &style, match);
        REQUIRE(prFontMatchFaceCount(match) != 0);
        const PrFont* font = prFontMatchFace(match, 0).font;
        REQUIRE(font != nullptr);
        PrFontGlyphNames list = family == "ZapfDingbats" ? PrFontGlyphNames_ZapfDingbats : PrFontGlyphNames_Agl;
        for (uint32_t i = 0; i < standard->metricCount; ++i) {
            PrStringView glyphName = pdfStandardFontGlyphName(*standard, i);
            INFO(name, " ", String(glyphName));
            uint16_t glyph = prFontNamedGlyph(font, glyphName);
            uint32_t points[4];
            if (glyph == 0 && prFontGlyphNameCodePoints(glyphName, list, points, 4) == 1)
                glyph = prFontCodePointGlyph(font, points[0]);
            if (glyph == 0) {
                CHECK(listed(kLacking, family, glyphName));
                continue;
            }
            // Within a thousandth of an em, as the bundle's units per em round the AFM's.
            float afm = float(pdfStandardFontWidth(*standard, glyphName));
            float advance = prFontGlyphAdvance(font, glyph, 0) * 1000;
            if (advance >= afm - 1 && advance <= afm + 1)
                ++same;
            else
                CHECK(listed(kOtherWidths, family, glyphName));
        }
        prFontMatchDestroy(match);
    }
    CHECK(same > 3900);
    prFontSetDestroy(fonts);
}

TEST_CASE("pdf cmap: the predefined CMaps of each registry map codes to the CIDs of their collections") {
    // Adobe-GB1: GB 2312 in EUC-CN with its ASCII of one byte, GBK's codes past GB 2312, and GB 18030's of four bytes.
    Predefined gb("GB-EUC-H");
    REQUIRE(gb.found);
    CHECK(PrStringView{gb.cmap.ordering} == "GB1");
    CHECK(gb.cid({0x41}) == 846);
    CHECK(gb.cid({0xb0, 0xa1}) == 940);
    Predefined gbk("GBK-EUC-H");
    CHECK(gbk.cid({0xb0, 0xa1}) == 940);
    CHECK(gbk.cid({0x81, 0x40}) == 10072);
    Predefined gb18030("GBK2K-H");
    CHECK(gb18030.cid({0x81, 0x30, 0x84, 0x36}) == 22354);
    // Adobe-CNS1: Big Five, and Unicode.
    Predefined big5("ETen-B5-H");
    CHECK(PrStringView{big5.cmap.ordering} == "CNS1");
    CHECK(big5.cid({0xa4, 0x40}) == 595);
    Predefined cns("UniCNS-UTF16-H");
    CHECK(cns.cid({0x4e, 0x00}) == 595);
    // Adobe-Japan1: Shift-JIS, ISO-2022-JP's codes, and Unicode, with UTF-16's surrogate pairs.
    Predefined sjis("90ms-RKSJ-H");
    CHECK(PrStringView{sjis.cmap.ordering} == "Japan1");
    CHECK(sjis.cid({0x88, 0x9f}) == 1125);
    CHECK(sjis.cid({0x82, 0xa0}) == 843);
    Predefined jis("H");
    CHECK(jis.cid({0x30, 0x21}) == 1125);
    Predefined uniJis("UniJIS-UCS2-H");
    CHECK(uniJis.cid({0x4e, 0x9c}) == 1125);
    CHECK(uniJis.cid({0x30, 0x42}) == 843);
    Predefined utf16("UniJIS-UTF16-H");
    CHECK(utf16.cid({0x4e, 0x9c}) == 1125);
    CHECK(utf16.cid({0xd8, 0x40, 0xdc, 0x0b}) == 13839);
    // Adobe-Korea1: EUC-KR, and Unicode.
    Predefined ksc("KSC-EUC-H");
    CHECK(PrStringView{ksc.cmap.ordering} == "Korea1");
    CHECK(ksc.cid({0xb0, 0xa1}) == 1086);
    Predefined uniKs("UniKS-UTF16-H");
    CHECK(uniKs.cid({0xac, 0x00}) == 1086);
    // Identity-H is a rule, and a name that Table 116 does not list reads nothing.
    Predefined identity("Identity-H");
    CHECK(identity.cid({0x12, 0x34}) == 0x1234);
    Predefined none("78-EUC-H");
    CHECK(!none.found);
}

TEST_CASE("pdf cmap: a vertical CMap is its horizontal CMap with the vertical forms of some codes") {
    Predefined horizontal("90ms-RKSJ-H");
    Predefined vertical("90ms-RKSJ-V");
    REQUIRE(vertical.found);
    CHECK(!horizontal.cmap.vertical);
    CHECK(vertical.cmap.vertical);
    // The ideographic comma and the long vowel mark have vertical forms.
    CHECK(horizontal.cid({0x81, 0x41}) == 634);
    CHECK(vertical.cid({0x81, 0x41}) == 7887);
    CHECK(horizontal.cid({0x81, 0x5b}) == 660);
    CHECK(vertical.cid({0x81, 0x5b}) == 7891);
    // A code without one maps as it does horizontally, through the codespace that the vertical CMap's file takes from
    // the horizontal one's (usecmap).
    CHECK(vertical.cid({0x88, 0x9f}) == 1125);
    CHECK(vertical.cid({0x41}) == 264);
    // The CMap of proportional Latin uses its own horizontal CMap, which differs from 90ms-RKSJ-H in its Latin.
    Predefined proportional("90msp-RKSJ-V");
    CHECK(proportional.cmap.vertical);
    CHECK(proportional.cid({0x41}) == 34);
    CHECK(proportional.cid({0x81, 0x41}) == 7887);
    CHECK(proportional.cid({0x88, 0x9f}) == 1125);
    // Unicode's vertical CMaps.
    Predefined uniVertical("UniJIS-UTF16-V");
    CHECK(uniVertical.cmap.vertical);
    CHECK(uniVertical.cid({0x30, 0x01}) == 7887);
    CHECK(uniVertical.cid({0x4e, 0x9c}) == 1125);
    Predefined uniGb("UniGB-UTF16-H");
    Predefined uniGbVertical("UniGB-UTF16-V");
    CHECK(uniGb.cid({0x30, 0x01}) == 97);
    CHECK(uniGbVertical.cid({0x30, 0x01}) == 575);
}

TEST_CASE("pdf cmap: a CID's text is its collection's, by the collection's CMap to Unicode") {
    PdfCMap japan{};
    REQUIRE(pdfCMapCollectionToUnicode("Adobe", "Japan1", japan));
    uint32_t text[kPdfCMapMaxCodePoints];
    REQUIRE(pdfCMapUnicode(japan, 1125, 2, text) == 1);
    CHECK(text[0] == 0x4e9c);
    REQUIRE(pdfCMapUnicode(japan, 843, 2, text) == 1);
    CHECK(text[0] == 0x3042);
    // The vertical form of the ideographic comma is a comma, and a CID past the BMP is its code point.
    REQUIRE(pdfCMapUnicode(japan, 7887, 2, text) == 1);
    CHECK(text[0] == 0x3001);
    REQUIRE(pdfCMapUnicode(japan, 13839, 2, text) == 1);
    CHECK(text[0] == 0x2000b);
    // A glyph variant's text is its ideograph and the variation selector of the variant.
    REQUIRE(pdfCMapUnicode(japan, 1133, 2, text) == 2);
    CHECK(text[0] == 0x9022);
    CHECK(text[1] == 0xe0100);
    pdfCMapReset(japan);
    struct Expected {
        const char* ordering;
        uint32_t cid;
        uint32_t codePoint;
    };
    const Expected others[] = {{"GB1", 940, 0x554a}, {"CNS1", 595, 0x4e00}, {"Korea1", 1086, 0xac00}, {"KR", 1, 0x20}};
    for (const Expected& expected : others) {
        INFO(expected.ordering);
        PdfCMap cmap{};
        REQUIRE(pdfCMapCollectionToUnicode("Adobe", expected.ordering, cmap));
        REQUIRE(pdfCMapUnicode(cmap, expected.cid, 2, text) == 1);
        CHECK(text[0] == expected.codePoint);
        pdfCMapReset(cmap);
    }
    PdfCMap none{};
    CHECK(!pdfCMapCollectionToUnicode("Adobe", "Identity", none));
    CHECK(!pdfCMapCollectionToUnicode("Other", "Japan1", none));
    pdfCMapReset(none);
}

TEST_CASE("pdf cmap: where ranges overlap, the one added later gives the codes") {
    const char* program = "/CIDInit /ProcSet findresource begin 12 dict begin begincmap\n"
        "1 begincodespacerange <0000> <FFFF> endcodespacerange\n"
        "2 begincidrange <0100> <01FF> 1000 <0180> <0181> 5 endcidrange\n"
        "1 begincidchar <01F0> 9 endcidchar\n"
        "2 beginbfrange <0100> <0110> <0041> <0105> <0105> <0078> endbfrange\n"
        "endcmap CMapName currentdict /CMap defineresource pop end end";
    PdfCMap cmap{};
    REQUIRE(pdfCMapParse(prStringBytes(program), cmap, [](PrStringView, PdfCMap&) {}));
    CHECK(pdfCMapCid(cmap, 0x0100, 2) == 1000);
    CHECK(pdfCMapCid(cmap, 0x017f, 2) == 1127);
    CHECK(pdfCMapCid(cmap, 0x0180, 2) == 5);
    CHECK(pdfCMapCid(cmap, 0x0181, 2) == 6);
    CHECK(pdfCMapCid(cmap, 0x0182, 2) == 1130);
    CHECK(pdfCMapCid(cmap, 0x01f0, 2) == 9);
    CHECK(pdfCMapCid(cmap, 0x01f1, 2) == 1241);
    for (uint32_t i = 1; i < cmap.cids.count; ++i)
        CHECK(cmap.cids.data[i - 1].high < cmap.cids.data[i].low);
    uint32_t text[kPdfCMapMaxCodePoints];
    REQUIRE(pdfCMapUnicode(cmap, 0x0104, 2, text) == 1);
    CHECK(text[0] == 'E');
    REQUIRE(pdfCMapUnicode(cmap, 0x0105, 2, text) == 1);
    CHECK(text[0] == 'x');
    // The part of a range past the overlap keeps its place in the range's text.
    REQUIRE(pdfCMapUnicode(cmap, 0x0106, 2, text) == 1);
    CHECK(text[0] == 'G');
    pdfCMapReset(cmap);
}

TEST_CASE("pdf font: a substitute's design is the standard font its name or a font of the same metrics names") {
    CHECK(standardName(designOf("Helvetica-Oblique")) == "Helvetica-Oblique");
    CHECK(standardName(designOf("Arial,Bold")) == "Helvetica-Bold");
    CHECK(standardName(designOf("ArialMT")) == "Helvetica");
    CHECK(standardName(designOf("Arial-BoldItalicMT")) == "Helvetica-BoldOblique");
    CHECK(standardName(designOf("TimesNewRomanPS-BoldItalicMT")) == "Times-BoldItalic");
    CHECK(standardName(designOf("TimesNewRoman")) == "Times-Roman");
    CHECK(standardName(designOf("CourierNewPSMT")) == "Courier");
    // URW's Nimbus fonts, whose bold is Medi.
    CHECK(standardName(designOf("NimbusRomNo9L-Medi")) == "Times-Bold");
    CHECK(standardName(designOf("NimbusRomNo9L-ReguItal")) == "Times-Italic");
    CHECK(standardName(designOf("NimbusSanL-Regu")) == "Helvetica");
    // The descriptor's style applies to a name that has none.
    CHECK(standardName(designOf("Arial", {.flags = kPdfFontItalic, .weight = 700})) == "Helvetica-BoldOblique");
    PdfFontDesign times = designOf("TimesNewRoman");
    CHECK(times.fontClass == PdfFontClass_Serif);
    CHECK(PrStringView{times.family} == "Times");
}

TEST_CASE("pdf font: a substitute's design takes its family and style from the name's words") {
    PdfFontDesign gill = designOf("GillSans-Light");
    CHECK(standardName(gill) == "");
    CHECK(PrStringView{gill.family} == "Gill Sans");
    CHECK(gill.fontClass == PdfFontClass_Sans);
    CHECK(gill.weight == 300);
    CHECK(!gill.italic);

    PdfFontDesign myriad = designOf("MyriadPro-SemiboldCondIt");
    CHECK(PrStringView{myriad.family} == "Myriad Pro");
    CHECK(myriad.weight == 600);
    CHECK(myriad.italic);
    CHECK(myriad.width == 75);

    // A run of style words at the end of the family's part, and modifiers that join the word after them.
    PdfFontDesign book = designOf("BookmanOldStyleExtraBold");
    CHECK(book.weight == 800);
    CHECK(designOf("Foo-Semi-Condensed").width == 87.5f);
    // The strong word of two: Black over Roman.
    CHECK(designOf("MetaPlusBlack-Roman").weight == 900);
    // Medium gives way to FontWeight, or StemV as PDFium estimates a weight from it.
    CHECK(designOf("Foo-Medium").weight == 500);
    CHECK(designOf("Foo-Medium", {.weight = 700}).weight == 700);
    CHECK(designOf("Foo-Medium", {.stemV = 160}).weight == 780);
}

TEST_CASE("pdf font: a substitute's design takes from the descriptor what the name does not say") {
    CHECK(designOf("Foo").weight == 400);
    CHECK(designOf("Foo", {.weight = 300}).weight == 300);
    // StemV says nothing of a weight that the name does not call Medium, since writers often fill it with any value.
    CHECK(designOf("Foo", {.stemV = 250}).weight == 400);
    CHECK(designOf("Foo", {.flags = kPdfFontForceBold}).weight == 700);
    CHECK(designOf("Foo", {.italicAngle = -12}).italic);
    CHECK(designOf("Foo", {.flags = kPdfFontItalic}).italic);
    CHECK(designOf("Foo", {.width = 75}).width == 75);
    // The class: by the name's words, by FontFamily, and else by the flags.
    CHECK(designOf("Foo").fontClass == PdfFontClass_Sans);
    CHECK(designOf("Foo", {.flags = kPdfFontSerif}).fontClass == PdfFontClass_Serif);
    CHECK(designOf("Foo", {.flags = kPdfFontScript}).fontClass == PdfFontClass_Serif);
    CHECK(!designOf("Foo", {.flags = kPdfFontScript}).italic);
    CHECK(designOf("Foo", {.flags = kPdfFontFixedPitch}).fontClass == PdfFontClass_Mono);
    CHECK(designOf("Foo", {.family = "Garamond"}).fontClass == PdfFontClass_Serif);
    // A name's class word over a flag that contradicts it.
    CHECK(designOf("Calibri", {.flags = kPdfFontFixedPitch}).fontClass == PdfFontClass_Sans);
    CHECK(designOf("Georgia", {.flags = 0}).fontClass == PdfFontClass_Serif);
    CHECK(designOf("Wingdings-Regular").fontClass == PdfFontClass_Dingbats);
    CHECK(designOf("CMR10").fontClass == PdfFontClass_Serif);
    CHECK(designOf("CMSS10").fontClass == PdfFontClass_Sans);
    CHECK(designOf("CMTT10").fontClass == PdfFontClass_Mono);
    CHECK(designOf("Consolas").fontClass == PdfFontClass_Mono);
}

TEST_CASE("pdf font: a substitute is the design's family where the font set has it, and else its class's") {
    PrFontSet* fonts = prFontSetCreate(nullptr);
    PrFontBundle bundle = PrFontBundle_Standard14;
    REQUIRE(prFontBundleInstall(fonts, programResources(), &bundle, 1) == prFontBundleFileCount(&bundle, 1));
    // A family that the set does not have is drawn in its class's standard family, in the design's style.
    PdfFontRequest request{.name = "GillSans-BoldItalic"};
    const PrFont* gill = pdfFontSubstitute(fonts, request, pdfFontDesign(request), PrScript_Zzzz);
    REQUIRE(gill != nullptr);
    CHECK(prFontInfo(gill).weightMin == 700);
    CHECK(prFontInfo(gill).slope != PrFontSlope_Normal);
    String family = familyOf(gill);
    prFontRelease(gill);
    request = PdfFontRequest{.name = "Helvetica"};
    const PrFont* helvetica = pdfFontSubstitute(fonts, request, pdfFontDesign(request), PrScript_Zzzz);
    REQUIRE(helvetica != nullptr);
    CHECK(familyOf(helvetica) == family);
    prFontRelease(helvetica);
    request = PdfFontRequest{.name = "Garamond", .flags = kPdfFontSerif};
    const PrFont* garamond = pdfFontSubstitute(fonts, request, pdfFontDesign(request), PrScript_Zzzz);
    REQUIRE(garamond != nullptr);
    CHECK(familyOf(garamond) != family);
    prFontRelease(garamond);
    prFontSetDestroy(fonts);
}
