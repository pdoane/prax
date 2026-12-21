#include "pr/array.h"
#include "pr/float.h"
#include "pr/font_freetype.h"
#include "pr/font_select.h"
#include "pr/locale.h"
#include "pr/span.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/text.h"
#include "pr/text_font.h"
#include "pr/text_harfbuzz.h"
#include "pr/text_itemize.h"
#include "pr/text_kb.h"
#include "pr/text_layout.h"
#include "pr/text_select.h"
#include "pr/vec.h"
#if defined(__APPLE__)
#include "pr/text_coretext.h"
#endif

#include "tools/harness/harness_files.h"
#include "tools/harness/test_files.h"

#include "tools/harness/test.h"

using namespace harness;

extern "C" int prTestTextCApi(void);

namespace pr_impl {

using namespace pr;

namespace {

// Loads a test font by its file name.
const PrFont* load(const char* name) {
    const PrFont* font = nullptr;
    REQUIRE(prFontCreate(openFile(format("{}/{}", PR_FONTS_DIR, PrStringView(name))), 0, nullptr,
        &font) == PrStatus_Ok);
    return font;
}

struct Case {
    const char* font;
    const char* text;
    PrTextDirection direction;
    PrScript script;
    const char* language;           // BCP 47, or null for none
};

Array<PrTextGlyph> shape(PrTextShaper* shaper, const PrTextRun& run) {
    PrTextGlyphBuffer* glyphs = prTextGlyphBufferCreate();
    REQUIRE(prTextShaperShape(shaper, &run, glyphs) == PrStatus_Ok);
    Array<PrTextGlyph> out;
    out.append(prTextGlyphBufferGlyphs(glyphs), prTextGlyphBufferGlyphCount(glyphs));
    prTextGlyphBufferDestroy(glyphs);
    return out;
}

// Returns each glyph as its id, its cluster and its position.
String describe(const Array<PrTextGlyph>& glyphs) {
    String out;
    PrVec2 pen{0, 0};
    for (const PrTextGlyph& g : glyphs) {
        formatTo(out, "{}@{}({:.3f},{:.3f}) ", g.id, g.cluster, double(pen.x + g.offset.x), double(pen.y + g.offset.y));
        pen.x += g.advance.x;
        pen.y += g.advance.y;
    }
    return out;
}

// Returns true if two shapers agree: the same glyphs from the same clusters, each within `tolerance` of the same
// position, and the same total advance.
bool agree(const Array<PrTextGlyph>& a, const Array<PrTextGlyph>& b, float tolerance) {
    if (a.count() != b.count())
        return false;
    PrVec2 penA{0, 0}, penB{0, 0};
    for (uint32_t i = 0; i < a.count(); ++i) {
        if (a[i].id != b[i].id || a[i].cluster != b[i].cluster)
            return false;
        if (prF32Abs(penA.x + a[i].offset.x - penB.x - b[i].offset.x) > tolerance ||
                prF32Abs(penA.y + a[i].offset.y - penB.y - b[i].offset.y) > tolerance)
            return false;
        penA.x += a[i].advance.x;
        penA.y += a[i].advance.y;
        penB.x += b[i].advance.x;
        penB.y += b[i].advance.y;
    }
    return prF32Abs(penA.x - penB.x) <= tolerance && prF32Abs(penA.y - penB.y) <= tolerance;
}

constexpr Case kCases[] = {
    {"NotoSans[wdth,wght].ttf", "office affine flow", PrTextDirection_Ltr, 0, nullptr},
    {"NotoSans[wdth,wght].ttf", "AVATAR Toyota WAVE", PrTextDirection_Ltr, PrScript_Latn, "en"},
    {"NotoSans[wdth,wght].ttf", "e\xcc\x81 n\xcc\x83 q\xcc\x87\xcc\xa3", PrTextDirection_Ltr, 0, nullptr},
    {
        "NotoSans[wdth,wght].ttf", "\xce\xb3\xcf\x85\xce\xb1\xce\xbb\xce\xb9\xce\xac \xcf\x87\xcf\x89\xcf\x81" "\xce\xaf\xcf\x82",
        PrTextDirection_Ltr, 0, nullptr,
    },
    {
        "NotoSansArabic[wdth,wght].ttf", "\xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7 \xd8\xa8\xd8\xa7\xd9\x84"
            "\xd8\xb9\xd8\xa7\xd9\x84\xd9\x85",
        PrTextDirection_Rtl, PrScript_Arab, "ar",
    },
    {
        "NotoSansArabic[wdth,wght].ttf", "\xd8\xa8\xd9\x90\xd8\xb3\xd9\x92\xd9\x85\xd9\x90 \xd8\xa7\xd9\x84"
            "\xd9\x84\xd9\x91\xd9\x8e\xd9\x87\xd9\x90",
        PrTextDirection_Rtl, 0, nullptr,
    },
    {
        "NotoSansDevanagari[wdth,wght].ttf",
        "\xe0\xa4\xa8\xe0\xa4\xae\xe0\xa4\xb8\xe0\xa5\x8d\xe0\xa4\xa4\xe0\xa5\x87 "
            "\xe0\xa4\x95\xe0\xa5\x8d\xe0\xa4\xb7\xe0\xa4\xa4\xe0\xa5\x8d\xe0\xa4\xb0\xe0\xa4\xbf\xe0\xa4\xaf",
        PrTextDirection_Ltr, PrScript_Deva, "hi",
    },
    {
        "Twemoji.ttf", "\xf0\x9f\x91\x8d\xf0\x9f\x8f\xbd \xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x9a\x80",
        PrTextDirection_Ltr, 0, nullptr,
    },
    {
        "Twemoji.ttf", "\xf0\x9f\x87\xaf\xf0\x9f\x87\xb5\xf0\x9f\x87\xab\xf0\x9f\x87\xb7",
        PrTextDirection_Ltr, 0, nullptr,
    },
};

#if defined(__APPLE__)
// Returns true if two shapers draw the same: the same glyphs in the same places, in any order, and the same total
// advance. The comparisons of CoreText with HarfBuzz use it.
bool drawAlike(const Array<PrTextGlyph>& a, const Array<PrTextGlyph>& b, float tolerance) {
    struct Placed {
        uint32_t id;
        PrVec2 at;
    };
    auto place = [](const Array<PrTextGlyph>& glyphs, PrVec2* end) {
        Array<Placed> out;
        PrVec2 pen{0, 0};
        for (const PrTextGlyph& g : glyphs) {
            out.push(Placed{g.id, pen + g.offset});
            pen.x += g.advance.x;
            pen.y += g.advance.y;
        }
        *end = pen;
        return out;
    };
    PrVec2 endA{}, endB{};
    Array<Placed> pa = place(a, &endA);
    Array<Placed> pb = place(b, &endB);
    if (pa.count() != pb.count() || prF32Abs(endA.x - endB.x) > tolerance)
        return false;
    for (const Placed& p : pa) {
        bool found = false;
        for (Placed& q : pb) {
            if (q.id == p.id && prF32Abs(q.at.x - p.at.x) <= tolerance && prF32Abs(q.at.y - p.at.y) <= tolerance) {
                q.id = 0xffffffffu;
                found = true;
                break;
            }
        }
        if (!found)
            return false;
    }
    return true;
}
#endif

// Returns the shapers that shape features, one of each.
Array<PrTextShaper*> featureShapers() {
    Array<PrTextShaper*> shapers;
    shapers.push(prTextKbCreate());
    shapers.push(prTextHarfBuzzCreate());
#if defined(__APPLE__)
    shapers.push(prTextCoreTextCreate());
#endif
    return shapers;
}

PrTextRun runOf(const PrFont* font, const char* text) {
    PrTextRun run{};
    run.font = font;
    run.text = text;
    return run;
}

Array<uint32_t> idsOf(const Array<PrTextGlyph>& glyphs) {
    Array<uint32_t> ids;
    for (const PrTextGlyph& g : glyphs)
        ids.push(g.id);
    return ids;
}

// A face of the font set of a test: its file, and the family that it is described as, or null for the family of the
// file, with ranges.
struct SetFace {
    const char* file;
    const char* PR_NULLABLE family = nullptr;
    const PrFontCodePointRange* PR_NULLABLE ranges = nullptr;
};

PrFontSet* setOf(Span<const SetFace> faces) {
    PrFontSet* set = prFontSetCreate(nullptr);
    for (const SetFace& f : faces) {
        const PrFont* font = load(f.file);
        PrFontFaceDescriptor d = prFontFaceDescriptorDefault();
        if (f.family != nullptr) {
            d.automatic &= PrFontFaceAutoFlags(~PrFontFaceAutoFlag_Family);
            d.family = f.family;
        }
        d.ranges = f.ranges;
        d.rangeCount = f.ranges != nullptr ? 1 : 0;
        prFontSetAdd(set, &d, font);
        prFontRelease(font);
    }
    return set;
}

// Returns the text font of the named families, in `set`.
PrTextFont* fontOf(PrFontSet* set, Span<const char* const> names) {
    Array<PrFontFamily> families;
    for (const char* name : names)
        families.push(prFontFamilyFromName(name));
    PrTextFontDesc desc{
        .set = set,
        .families = families.data(),
        .familyCount = families.count(),
        .style = prFontStyleDefault(),
    };
    return prTextFontCreate(&desc);
}

// Returns the runs of `text` as one paragraph in the text font `group`, left to right unless `rtl`.
Array<PrTextItemRun> itemize(PrTextFont* group, PrStringView text, bool rtl = false) {
    PrTextPiece piece{};
    piece.kind = PrTextPieceKind_Text;
    piece.end = uint32_t(text.size);
    piece.font = group;
    PrTextItemizeDesc desc{};
    desc.text = text;
    desc.pieces = &piece;
    desc.pieceCount = 1;
    desc.direction = rtl ? PrTextDirection_Rtl : PrTextDirection_Ltr;
    PrTextItems* items = prTextItemsCreate();
    prTextItemsItemize(items, &desc);
    Array<PrTextItemRun> runs;
    runs.append(prTextItemsRuns(items), prTextItemsRunCount(items));
    prTextItemsDestroy(items);
    return runs;
}

// Returns the families of the faces that set the runs.
Array<String> familiesOf(PrTextFont* group, const Array<PrTextItemRun>& runs) {
    Array<String> families;
    for (const PrTextItemRun& run : runs)
        families.push(String::adopt(prFontFamilyName(prTextFontMatchedFont(group, run.face))));
    return families;
}

// The faces of the host set of Layered.
constexpr SetFace kLayeredHostFaces[] = {{"NotoSans[wdth,wght].ttf"}, {"NotoSerif[wdth,wght].ttf"}};

// A set over a host set of Noto Sans and Noto Serif, with serif as its default family, in the way that the set of a
// document is layered over the set of its host.
struct Layered {
    PrFontSet* host = setOf(kLayeredHostFaces);
    PrFontSet* document = prFontSetCreate(host);

    Layered() {
        prFontSetSetGeneric(host, PrFontGeneric_Serif, "Noto Serif");
        prFontSetSetDefaultFamily(host, prFontFamilyGeneric(PrFontGeneric_Serif));
    }

    ~Layered() {
        prFontSetDestroy(document);
        prFontSetDestroy(host);
    }

    // Adds a pending face of `family` with `key`, loaded with `file` unless it is null, with the ranges `range` if
    // given.
    void add(const char* family, uint64_t key, const char* PR_NULLABLE file,
            const PrFontCodePointRange* PR_NULLABLE range = nullptr) {
        PrFontFaceDescriptor d = prFontFaceDescriptorDefault();
        d.family = family;
        d.ranges = range;
        d.rangeCount = range != nullptr ? 1 : 0;
        prFontSetAddPending(document, &d, key);
        if (file != nullptr) {
            const PrFont* font = load(file);
            prFontSetLoaded(document, key, font);
            prFontRelease(font);
        }
    }
};

// Returns the family of the face that sets `cluster` in `font`, or an empty string if no face does.
String familyFor(PrTextFont* font, PrStringView cluster, PrScript script = PrScript_Latn) {
    uint32_t face = prTextFontMatch(font, cluster, script);
    if (face == kPrTextMatchNone)
        return "";
    return String::adopt(prFontFamilyName(prTextFontMatchedFont(font, face)));
}

// Checks that `backend` sets each variation sequence that New Computer Modern Math lists in the sequence's glyph: the
// roundhand script capitals after U+FE01 and a variant empty set after U+FE00. A selector that the font does not list
// for its base, after an A, is ignored, and so is a second selector.
void checkVariationSequences(PrTextShaperBackend backend) {
    const PrFont* font = load("NewCMMath-Regular.otf");
    uint16_t script = prFontCodePointGlyph(font, 0x1D49C);
    uint16_t roundhand = prFontVariationSequenceGlyph(font, 0x1D49C, 0xFE01).glyph;
    uint16_t emptySet = prFontVariationSequenceGlyph(font, 0x2205, 0xFE00).glyph;
    REQUIRE(roundhand != 0);
    REQUIRE(roundhand != script);
    REQUIRE(emptySet != prFontCodePointGlyph(font, 0x2205));
    uint16_t a = prFontCodePointGlyph(font, 'A');
    const char* text = "\xf0\x9d\x92\x9c\xef\xb8\x81\xf0\x9d\x92\x9c\xe2\x88\x85\xef\xb8\x80" "A\xef\xb8\x81\xef\xb8\x81";
    PrTextShaper* shaper = prTextShaperCreate(backend);
    CAPTURE(prBackendName(prTextShaperSelectInterface(), backend));
    const PrTextAxis axes[] = {PrTextAxis_Horizontal, PrTextAxis_Vertical};
    for (PrTextAxis axis : axes) {
        CAPTURE(int(axis));
        PrTextRun run = runOf(font, text);
        run.axis = axis;
        run.script = PrScript_Zmth;
        Array<PrTextGlyph> glyphs = shape(shaper, run);
        INFO(describe(glyphs));
        CHECK(idsOf(glyphs) == Array<uint32_t>({roundhand, script, emptySet, a}));
        Array<uint32_t> clusters;
        for (const PrTextGlyph& g : glyphs)
            clusters.push(g.cluster);
        CHECK(clusters == Array<uint32_t>({0, 7, 11, 17}));
    }
    prTextShaperDestroy(shaper);
    prFontRelease(font);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a text font chooses each font's palette by the family that it was matched from") {
    // ColrTestGlyphs.ttf has three palettes: the first, one for dark backgrounds and one for light.
    const SetFace faces[] = {{"ColrTestGlyphs.ttf", "Colors"}, {"ColrTestGlyphs.ttf", "Other"}};
    PrFontSet* set = setOf(faces);
    const PrFontPaletteColor red[] = {{0, PrColor{1, 0, 0, 1}}, {100000, PrColor{0, 1, 0, 1}}};
    const PrTextPaletteValues values[] = {
        {.family = "colors", .base = PrTextPaletteKind_Index, .index = 2, .colors = red, .colorCount = 2},
    };
    auto chosen = [&](const PrTextPaletteNode* nodes, uint32_t count, const char* family) {
        PrTextPaletteDesc palette{.nodes = nodes, .nodeCount = count, .values = values, .valueCount = 1};
        PrFontFamily families[] = {prFontFamilyFromName(family)};
        PrTextFontDesc desc{.set = set, .families = families, .familyCount = 1, .style = prFontStyleDefault()};
        desc.palette = &palette;
        PrTextFont* font = prTextFontCreate(&desc);
        uint32_t match = prTextFontMatch(font, "a", PrScript_Latn);
        REQUIRE(match != kPrTextMatchNone);
        const PrFontPalette* found = prTextFontMatchedPalette(font, match);
        PrFontPalette out = found != nullptr ? *found : PrFontPalette{.index = 0xffffffffu};
        String colors;
        for (uint32_t i = 0; found != nullptr && i < found->colorCount; ++i)
            colors.append(format("{} ", found->colors[i].index));
        prTextFontRelease(font);
        return format("{} {}", out.index, colors);
    };
    // Normal is the first palette, which needs no palette; dark and light are the palettes that the font marks.
    const PrTextPaletteNode normal{.kind = PrTextPaletteKind_Normal};
    const PrTextPaletteNode dark{.kind = PrTextPaletteKind_Dark};
    const PrTextPaletteNode light{.kind = PrTextPaletteKind_Light};
    CHECK(chosen(&normal, 1, "Colors") == "4294967295 ");
    CHECK(chosen(&dark, 1, "Colors") == "1 ");
    CHECK(chosen(&light, 1, "Colors") == "2 ");
    // A rule applies to the family that it names, whatever its case, and keeps the colors of entries that the font has.
    const PrTextPaletteNode named{.kind = PrTextPaletteKind_Values, .first = 0, .count = 1};
    CHECK(chosen(&named, 1, "Colors") == "2 0 ");
    CHECK(chosen(&named, 1, "Other") == "4294967295 ");
    // A mix replaces every entry of the font's palettes with the mix of the two palettes' colors.
    const PrTextPaletteNode mixed[] = {
        {.kind = PrTextPaletteKind_Mix, .space = PrColorSpace_Srgb, .first = 1, .count = 2, .amount = 0.5f},
        {.kind = PrTextPaletteKind_Normal},
        {.kind = PrTextPaletteKind_Dark},
    };
    const PrFont* colr = load("ColrTestGlyphs.ttf");
    uint32_t entries = prFontPaletteEntryCount(colr);
    String expected = "0 ";
    for (uint32_t i = 0; i < entries; ++i)
        expected.append(format("{} ", i));
    CHECK(chosen(mixed, 3, "Colors") == expected);
    prFontRelease(colr);
    prFontSetDestroy(set);
}

TEST_CASE("the public headers compile as C") {
    CHECK(prTestTextCApi() == 0);
}

TEST_CASE("kb shapes as HarfBuzz does") {
    PrTextShaper* kb = prTextKbCreate();
    PrTextShaper* hb = prTextHarfBuzzCreate();
    for (const Case& c : kCases) {
        const PrFont* font = load(c.font);
        PrTextRun run{};
        run.font = font;
        run.text = c.text;
        run.direction = c.direction;
        run.script = c.script;
        run.locale = c.language != nullptr ? prLocaleFromTag(c.language) : 0;
        Array<PrTextGlyph> expected = shape(hb, run);
        Array<PrTextGlyph> actual = shape(kb, run);
        INFO(c.text);
        INFO("harfbuzz: ", describe(expected));
        INFO("kb:       ", describe(actual));
        CHECK(agree(expected, actual, 1e-3f));
        prFontRelease(font);
    }
    prTextShaperDestroy(kb);
    prTextShaperDestroy(hb);
}

// The advances and the kerning follow the design point, at a point away from the default on every axis.
TEST_CASE("kb shapes a variable font's instance as HarfBuzz does") {
    PrTextShaper* kb = prTextKbCreate();
    PrTextShaper* hb = prTextHarfBuzzCreate();
    const PrFont* font = load("NotoSans[wdth,wght].ttf");
    const PrFontVariation point[] = {{PR_FONT_TAG('w', 'g', 'h', 't'), 830}, {PR_FONT_TAG('w', 'd', 't', 'h'), 70}};
    PrFontDerivation derivation = prFontDerivationDefault();
    derivation.variations = point;
    derivation.variationCount = 2;
    const PrFont* instance = prFontCreateDerived(font, &derivation);
    PrTextRun run{};
    run.text = "AVATAR Toyota WAVE office";
    run.font = font;
    Array<PrTextGlyph> regular = shape(kb, run);
    run.font = instance;
    Array<PrTextGlyph> expected = shape(hb, run);
    Array<PrTextGlyph> actual = shape(kb, run);
    INFO("harfbuzz: ", describe(expected));
    INFO("kb:       ", describe(actual));
    CHECK_FALSE(agree(regular, actual, 1e-3f));
    CHECK(agree(expected, actual, 1e-3f));
    prFontRelease(instance);
    prFontRelease(font);
    prTextShaperDestroy(kb);
    prTextShaperDestroy(hb);
}

// A base with two marks that compose, in sequence, to a character the font has: a, U+030A and U+0301 to U+01FB.
TEST_CASE("kb composes a sequence of marks as HarfBuzz does") {
    PrTextShaper* kb = prTextKbCreate();
    PrTextShaper* hb = prTextHarfBuzzCreate();
    const PrFont* font = load("NotoSans[wdth,wght].ttf");
    PrTextRun run{};
    run.font = font;
    run.text = "a\xcc\x8a\xcc\x81";
    Array<PrTextGlyph> expected = shape(hb, run);
    Array<PrTextGlyph> actual = shape(kb, run);
    INFO("harfbuzz: ", describe(expected));
    INFO("kb:       ", describe(actual));
    CHECK(agree(expected, actual, 1e-3f));
    prFontRelease(font);
    prTextShaperDestroy(kb);
    prTextShaperDestroy(hb);
}

#if defined(__APPLE__)
TEST_CASE("CoreText draws as HarfBuzz does") {
    PrTextShaper* ct = prTextCoreTextCreate();
    PrTextShaper* hb = prTextHarfBuzzCreate();
    for (const Case& c : kCases) {
        const PrFont* font = load(c.font);
        PrTextRun run{};
        run.font = font;
        run.text = c.text;
        run.direction = c.direction;
        run.script = c.script;
        run.locale = c.language != nullptr ? prLocaleFromTag(c.language) : 0;
        Array<PrTextGlyph> expected = shape(hb, run);
        Array<PrTextGlyph> actual = shape(ct, run);
        INFO(c.text);
        INFO("harfbuzz: ", describe(expected));
        INFO("coretext: ", describe(actual));
        CHECK(drawAlike(expected, actual, 5e-3f));
        prFontRelease(font);
    }
    prTextShaperDestroy(ct);
    prTextShaperDestroy(hb);
}

// A design point of Roboto Flex between its named instances, for which the variation of a font descriptor gives
// CoreText no usable font. CoreText places the glyphs of Roboto Flex at its own advances, which are narrower than those
// of the font, so only the glyphs are compared.
TEST_CASE("CoreText shapes a variable font between its named instances in the font's own glyphs") {
    PrTextShaper* ct = prTextCoreTextCreate();
    PrTextShaper* hb = prTextHarfBuzzCreate();
    const PrFont* font = load("RobotoFlex.ttf");
    const PrFontVariation slant{PR_FONT_TAG('s', 'l', 'n', 't'), -5};
    PrFontDerivation derivation = prFontDerivationDefault();
    derivation.variations = &slant;
    derivation.variationCount = 1;
    const PrFont* instance = prFontCreateDerived(font, &derivation);
    PrTextRun run{};
    run.font = instance;
    run.text = "Slanted type";
    Array<PrTextGlyph> expected = shape(hb, run);
    Array<PrTextGlyph> actual = shape(ct, run);
    INFO("harfbuzz: ", describe(expected));
    INFO("coretext: ", describe(actual));
    REQUIRE(actual.count() == expected.count());
    for (uint32_t i = 0; i < actual.count(); ++i)
        CHECK(actual[i].id == expected[i].id);
    prFontRelease(instance);
    prFontRelease(font);
    prTextShaperDestroy(ct);
    prTextShaperDestroy(hb);
}
#endif

TEST_CASE("features turn on and off over ranges") {
    const PrFont* font = load("NotoSans[wdth,wght].ttf");
    const char* text = "fi fi";
    for (PrTextShaper* shaper : featureShapers()) {
        PrTextRun run{};
        run.font = font;
        run.text = PrStringView{text, 5};
        Array<PrTextGlyph> ligated = shape(shaper, run);
        CHECK(ligated.count() == 3);
        // Ligatures off for the first word only.
        PrTextFeature off{PR_FONT_TAG('l', 'i', 'g', 'a'), 0, 0, 2};
        run.features = &off;
        run.featureCount = 1;
        Array<PrTextGlyph> split = shape(shaper, run);
        CHECK(split.count() == 4);
        prTextShaperDestroy(shaper);
    }
    prFontRelease(font);
}

TEST_CASE("a variation shapes with its own advances") {
    const PrFont* font = load("NotoSans[wdth,wght].ttf");
    PrFontVariation heavy{PR_FONT_TAG('w', 'g', 'h', 't'), 900};
    const PrFont* black = nullptr;
    PrFontDerivation derivation = prFontDerivationDefault();
    derivation.variations = &heavy;
    derivation.variationCount = 1;
    black = prFontCreateDerived(font, &derivation);
    PrTextShaper* shapers[] = {prTextKbCreate(), prTextHarfBuzzCreate()};
    for (PrTextShaper* shaper : shapers) {
        PrTextRun run{};
        run.font = font;
        run.text = "Hamburgefonstiv";
        PrTextGlyphBuffer* glyphs = prTextGlyphBufferCreate();
        REQUIRE(prTextShaperShape(shaper, &run, glyphs) == PrStatus_Ok);
        float regular = prTextGlyphBufferAdvance(glyphs).x;
        run.font = black;
        REQUIRE(prTextShaperShape(shaper, &run, glyphs) == PrStatus_Ok);
        float bold = prTextGlyphBufferAdvance(glyphs).x;
        CHECK(bold > regular * 1.05f);
        // The advances are the font's own.
        float sum = 0;
        for (uint32_t i = 0; i < prTextGlyphBufferGlyphCount(glyphs); ++i)
            sum += prFontGlyphAdvance(black, prTextGlyphBufferGlyphs(glyphs)[i].id, 0);
        CHECK(bold == doctest::Approx(sum).epsilon(0.001));
        prTextGlyphBufferDestroy(glyphs);
        prTextShaperDestroy(shaper);
    }
    prFontRelease(black);
    prFontRelease(font);
}

TEST_CASE("a run shaped with its context joins as the whole text does") {
    // An Arabic word split in two. Each half, shaped with the other as context, gets the forms the whole word gives it.
    const PrFont* font = load("NotoSansArabic[wdth,wght].ttf");
    PrTextShaper* hb = prTextHarfBuzzCreate();
    const char* word = "\xd8\xa8\xd8\xb3\xd9\x85\xd9\x84\xd8\xa9";
    size_t split = 4;
    PrTextRun whole = runOf(font, word);
    whole.direction = PrTextDirection_Rtl;
    Array<PrTextGlyph> all = shape(hb, whole);
    PrTextRun first = whole;
    first.text = PrStringView{word, split};
    first.after = PrStringView{word + split, PrStringView(word).size - split};
    PrTextRun second = whole;
    second.text = PrStringView{word + split, PrStringView(word).size - split};
    second.before = PrStringView{word, split};
    Array<uint32_t> a = idsOf(shape(hb, first));
    Array<uint32_t> b = idsOf(shape(hb, second));
    // Right to left: the glyphs of the second half come first.
    Array<uint32_t> joined = b;
    joined.append(a.span());
    CHECK(joined == idsOf(all));
    // Without context, the halves get their isolated and final forms.
    first.after = PrStringView{};
    Array<uint32_t> ids = idsOf(all);
    Array<uint32_t> last;
    last.append(ids.span().from(ids.count() - a.count()));
    CHECK(idsOf(shape(hb, first)) != last);
    prTextShaperDestroy(hb);
    prFontRelease(font);
}

TEST_CASE("kb joins a run with its context as HarfBuzz does" * doctest::should_fail()) {
    // The Arabic word above, split in two and each half shaped by kb with the other as context.
    const PrFont* font = load("NotoSansArabic[wdth,wght].ttf");
    PrTextShaper* kb = prTextKbCreate();
    const char* word = "\xd8\xa8\xd8\xb3\xd9\x85\xd9\x84\xd8\xa9";
    size_t split = 4;
    PrTextRun whole = runOf(font, word);
    whole.direction = PrTextDirection_Rtl;
    Array<uint32_t> all = idsOf(shape(kb, whole));
    PrTextRun first = whole;
    first.text = PrStringView{word, split};
    first.after = PrStringView{word + split, PrStringView(word).size - split};
    PrTextRun second = whole;
    second.text = PrStringView{word + split, PrStringView(word).size - split};
    second.before = PrStringView{word, split};
    // Right to left: the glyphs of the second half come first.
    Array<uint32_t> joined = idsOf(shape(kb, second));
    Array<uint32_t> a = idsOf(shape(kb, first));
    joined.append(a.span());
    CHECK(joined == all);
    prTextShaperDestroy(kb);
    prFontRelease(font);
}

TEST_CASE("the first glyph of each grapheme cluster is marked") {
    const PrFont* font = load("NotoSans[wdth,wght].ttf");
    PrTextShaper* hb = prTextHarfBuzzCreate();
    // e and a combining acute, which NotoSans composes, then q with two marks it keeps separate.
    Array<PrTextGlyph> glyphs = shape(hb, runOf(font, "e\xcc\x81q\xcc\x87\xcc\xa3x"));
    uint32_t starts = 0;
    for (const PrTextGlyph& g : glyphs)
        starts += (g.flags & PrTextGlyphFlag_ClusterStart) != 0 ? 1 : 0;
    CHECK(starts == 3);
    CHECK((glyphs[0].flags & PrTextGlyphFlag_ClusterStart) != 0);
    CHECK((glyphs.last().flags & PrTextGlyphFlag_ClusterStart) != 0);
    prTextShaperDestroy(hb);
    prFontRelease(font);
}

TEST_CASE("features over the same text all apply") {
    const PrFont* font = load("NotoSans[wdth,wght].ttf");
    for (PrTextShaper* shaper : featureShapers()) {
        PrTextRun run{};
        run.font = font;
        run.text = "fi 1";
        Array<PrTextGlyph> plain = shape(shaper, run);
        PrTextFeature features[] = {
            {PR_FONT_TAG('l', 'i', 'g', 'a'), 0, 0, 0xffffffffu},
            {PR_FONT_TAG('o', 'n', 'u', 'm'), 1, 0, 0xffffffffu},
        };
        run.features = features;
        run.featureCount = 2;
        Array<PrTextGlyph> both = shape(shaper, run);
        INFO(describe(plain), " / ", describe(both));
        REQUIRE(both.count() == 4);
        CHECK(both[3].id != plain.last().id);
        prTextShaperDestroy(shaper);
    }
    prFontRelease(font);
}

TEST_CASE("kerning is the font's, or on, or off") {
    const PrFont* font = load("NotoSans[wdth,wght].ttf");
    PrTextShaper* shapers[] = {prTextKbCreate(), prTextHarfBuzzCreate()};
    for (PrTextShaper* shaper : shapers) {
        PrTextRun run = runOf(font, "AVAWAY");
        PrTextGlyphBuffer* glyphs = prTextGlyphBufferCreate();
        REQUIRE(prTextShaperShape(shaper, &run, glyphs) == PrStatus_Ok);
        float kerned = prTextGlyphBufferAdvance(glyphs).x;
        run.kerning = PrTextKerning_None;
        REQUIRE(prTextShaperShape(shaper, &run, glyphs) == PrStatus_Ok);
        CHECK(prTextGlyphBufferAdvance(glyphs).x > kerned + 0.05f);
        run.kerning = PrTextKerning_Normal;
        REQUIRE(prTextShaperShape(shaper, &run, glyphs) == PrStatus_Ok);
        CHECK(prTextGlyphBufferAdvance(glyphs).x == doctest::Approx(kerned));
        prTextGlyphBufferDestroy(glyphs);
        prTextShaperDestroy(shaper);
    }
    prFontRelease(font);
}

TEST_CASE("small capitals come from the font, or are synthesized from its capitals") {
    PrTextShaper* hb = prTextHarfBuzzCreate();
    // Noto Sans has smcp: nothing is synthesized.
    const PrFont* noto = load("NotoSans[wdth,wght].ttf");
    PrTextRun run = runOf(noto, "Caps");
    run.caps = PrTextCaps_Small;
    run.synthesis = PrTextSynthesisFlag_SmallCaps;
    Array<PrTextGlyph> real = shape(hb, run);
    for (const PrTextGlyph& g : real)
        CHECK(g.scale == 1.0f);
    CHECK(real[1].id != prFontCodePointGlyph(noto, 'a'));
    CHECK(real[1].id != prFontCodePointGlyph(noto, 'A'));
    // Roboto Flex has no smcp. Lowercase becomes its capitals scaled, and sharp s becomes two of them.
    const PrFont* flex = load("RobotoFlex.ttf");
    run = runOf(flex, "Stra\xc3\x9f" "e");
    run.caps = PrTextCaps_Small;
    run.synthesis = PrTextSynthesisFlag_SmallCaps;
    Array<PrTextGlyph> glyphs = shape(hb, run);
    REQUIRE(glyphs.count() == 7);
    CHECK(glyphs[0].id == prFontCodePointGlyph(flex, 'S'));
    CHECK(glyphs[0].scale == 1.0f);
    CHECK(glyphs[1].id == prFontCodePointGlyph(flex, 'T'));
    CHECK(glyphs[1].scale < 0.9f);
    CHECK(glyphs[1].cluster == 1);
    CHECK(glyphs[4].id == prFontCodePointGlyph(flex, 'S'));
    CHECK(glyphs[4].cluster == 4);
    CHECK(glyphs[5].cluster == 4);
    CHECK(glyphs[6].cluster == 6);
    // Without synthesis, nothing changes.
    run.synthesis = 0;
    CHECK(shape(hb, run)[1].id == prFontCodePointGlyph(flex, 't'));
    prFontRelease(flex);
    prFontRelease(noto);
    prTextShaperDestroy(hb);
}

TEST_CASE("letter spacing follows each grapheme cluster as shaped, and word spacing each word separator") {
    PrTextShaper* hb = prTextHarfBuzzCreate();
    const PrFont* flex = load("RobotoFlex.ttf");
    // An e with a combining acute is one grapheme cluster, which takes the spacing once.
    PrTextRun run = runOf(flex, "a e\xcc\x81");
    Array<PrTextGlyph> plain = shape(hb, run);
    run.letterSpacing = 0.25f;
    run.wordSpacing = 0.5f;
    Array<PrTextGlyph> spaced = shape(hb, run);
    REQUIRE(spaced.count() == plain.count());
    float before = 0;
    float after = 0;
    for (uint32_t i = 0; i < plain.count(); ++i) {
        before += plain[i].advance.x;
        after += spaced[i].advance.x;
    }
    CHECK(after == doctest::Approx(before + 3 * 0.25f + 0.5f));
    CHECK(spaced[0].advance.x == doctest::Approx(plain[0].advance.x + 0.25f));

    // A zero width non-joiner extends the grapheme cluster before it, whose spacing stays with its letter when the
    // non-joiner's glyph is removed.
    run = runOf(flex, "a\xe2\x80\x8c" "b");
    run.letterSpacing = 0;
    run.wordSpacing = 0;
    plain = shape(hb, run);
    run.letterSpacing = 0.25f;
    spaced = shape(hb, run);
    REQUIRE(spaced.count() == plain.count());
    before = 0;
    after = 0;
    for (uint32_t i = 0; i < plain.count(); ++i) {
        before += plain[i].advance.x;
        after += spaced[i].advance.x;
    }
    CHECK(after == doctest::Approx(before + 2 * 0.25f));

    // Synthesized small capitals space the capitals that a sharp s maps to apart.
    run = runOf(flex, "\xc3\x9f");
    run.caps = PrTextCaps_Small;
    run.synthesis = PrTextSynthesisFlag_SmallCaps;
    plain = shape(hb, run);
    run.letterSpacing = 0.25f;
    spaced = shape(hb, run);
    REQUIRE(spaced.count() == 2);
    CHECK(spaced[0].advance.x == doctest::Approx(plain[0].advance.x + 0.25f));
    CHECK(spaced[1].advance.x == doctest::Approx(plain[1].advance.x + 0.25f));

    // Right to left, the space after a character is on its left, so its glyph moves right by it.
    const PrFont* hebrew = load("NotoSansHebrew[wdth,wght].ttf");
    run = runOf(hebrew, "\xd7\xa9\xd7\x9c");
    run.direction = PrTextDirection_Rtl;
    plain = shape(hb, run);
    run.letterSpacing = 0.25f;
    spaced = shape(hb, run);
    REQUIRE(spaced.count() == plain.count());
    for (uint32_t i = 0; i < plain.count(); ++i) {
        CHECK(spaced[i].advance.x == doctest::Approx(plain[i].advance.x + 0.25f));
        CHECK(spaced[i].offset.x == doctest::Approx(plain[i].offset.x + 0.25f));
    }
    prFontRelease(hebrew);

    // Letters that join their neighbors, as Arabic's do, take no letter spacing.
    const PrFont* arabic = load("NotoSansArabic[wdth,wght].ttf");
    run = runOf(arabic, "\xd8\xb3\xd9\x84");
    run.direction = PrTextDirection_Rtl;
    plain = shape(hb, run);
    run.letterSpacing = 0.25f;
    spaced = shape(hb, run);
    REQUIRE(spaced.count() == plain.count());
    for (uint32_t i = 0; i < plain.count(); ++i)
        CHECK(spaced[i].advance.x == doctest::Approx(plain[i].advance.x));
    prFontRelease(arabic);
    prFontRelease(flex);
    prTextShaperDestroy(hb);
}

TEST_CASE("spaced letters take no optional ligatures, unless the run asks for them") {
    PrTextShaper* hb = prTextHarfBuzzCreate();
    const PrFont* noto = load("NotoSans[wdth,wght].ttf");
    PrTextRun run = runOf(noto, "ffi");
    CHECK(shape(hb, run).count() < 3);
    run.letterSpacing = 0.1f;
    CHECK(shape(hb, run).count() == 3);
    PrTextFeature liga{PR_FONT_TAG('l', 'i', 'g', 'a'), 1, 0, 3};
    run.features = &liga;
    run.featureCount = 1;
    CHECK(shape(hb, run).count() < 3);
    prFontRelease(noto);
    prTextShaperDestroy(hb);
}

TEST_CASE("a superscript the font lacks is scaled and raised as its metrics say") {
    const PrFont* flex = load("RobotoFlex.ttf");
    PrTextShaper* hb = prTextHarfBuzzCreate();
    PrTextRun run = runOf(flex, "x2");
    Array<PrTextGlyph> plain = shape(hb, run);
    run.position = PrTextVariantPosition_Superscript;
    run.synthesis = PrTextSynthesisFlag_Position;
    Array<PrTextGlyph> raised = shape(hb, run);
    PrFontMetrics m = prFontMetrics(flex);
    REQUIRE(raised.count() == 2);
    CHECK(raised[0].id == plain[0].id);
    CHECK(raised[0].scale == doctest::Approx(m.superscriptSize));
    CHECK(raised[0].offset.y == doctest::Approx(m.superscriptPosition));
    CHECK(raised[0].advance.x == doctest::Approx(plain[0].advance.x * m.superscriptSize));
    prTextShaperDestroy(hb);
    prFontRelease(flex);
}

TEST_CASE("a vertical run goes down, with vertical forms") {
    const PrFont* font = load("NotoSansJP-VF.otf");
    PrTextShaper* hb = prTextHarfBuzzCreate();
    PrTextRun run = runOf(font, "\xe6\x97\xa5\xe6\x9c\xac\xef\xbc\x88");
    Array<PrTextGlyph> across = shape(hb, run);
    run.axis = PrTextAxis_Vertical;
    Array<PrTextGlyph> down = shape(hb, run);
    REQUIRE(down.count() == 3);
    for (const PrTextGlyph& g : down) {
        CHECK(g.advance.x == doctest::Approx(0));
        CHECK(g.advance.y == doctest::Approx(1));
    }
    // The full-width parenthesis is rotated for vertical text.
    CHECK(down[2].id != across[2].id);
    CHECK(down[0].id == across[0].id);
    // Placed by its horizontal origin: half an em left of the center of the line.
    CHECK(down[0].offset.x == doctest::Approx(-0.5));
    // CoreText and HarfBuzz both shape down in their vertical layouts. kb cannot, so it sets each unit across with the
    // vertical forms of the font, and places it in the same position as HarfBuzz.
#if defined(__APPLE__)
    PrTextShaper* others[] = {prTextCoreTextCreate(), prTextKbCreate()};
#else
    PrTextShaper* others[] = {prTextKbCreate()};
#endif
    for (PrTextShaper* other : others) {
        Array<PrTextGlyph> units = shape(other, run);
        REQUIRE(units.count() == 3);
        for (uint32_t i = 0; i < 3; ++i) {
            CAPTURE(i);
            CHECK(units[i].id == down[i].id);
            CHECK(units[i].advance.x == doctest::Approx(0));
            CHECK(units[i].advance.y == doctest::Approx(down[i].advance.y));
            CHECK(units[i].offset.x == doctest::Approx(down[i].offset.x).epsilon(0.01));
            CHECK(units[i].offset.y == doctest::Approx(down[i].offset.y).epsilon(0.01));
        }
        prTextShaperDestroy(other);
    }
    prTextShaperDestroy(hb);
    prFontRelease(font);
}

TEST_CASE("vertical positioning applies in a vertical shaping, and not where a backend sets each unit across") {
    // The proportional vertical metrics (vpal) of Noto Sans JP move kana up the line. HarfBuzz and CoreText shape down,
    // and place each glyph alike, though they divide the placement between advances and offsets differently. kb sets
    // each kana across, and leaves them on the em grid.
    const PrFont* font = load("NotoSansJP-VF.otf");
    PrTextRun run = runOf(font, "\xe3\x83\x81\xe3\x83\xa7\xe3\x82\xb3");
    run.axis = PrTextAxis_Vertical;
    PrTextFeature vpal{PR_FONT_TAG('v', 'p', 'a', 'l'), 1, 0, ~0u};
    // The position of the origin of each glyph down the line.
    auto origins = [&](PrTextShaper* shaper, bool on) {
        PrTextRun with = run;
        with.features = on ? &vpal : nullptr;
        with.featureCount = on ? 1 : 0;
        Array<float> at;
        float pen = 0;
        for (const PrTextGlyph& g : shape(shaper, with)) {
            at.push(pen + g.offset.y);
            pen += g.advance.y;
        }
        return at;
    };
    PrTextShaper* hb = prTextHarfBuzzCreate();
    PrTextShaper* kb = prTextKbCreate();
    Array<float> grid = origins(hb, false);
    Array<float> proportional = origins(hb, true);
    Array<float> units = origins(kb, true);
    REQUIRE(proportional.count() == 3);
    REQUIRE(units.count() == 3);
    CHECK(proportional[2] < grid[2] - 0.1f);
    for (uint32_t i = 0; i < 3; ++i)
        CHECK(units[i] == doctest::Approx(grid[i]).epsilon(0.01));
#if defined(__APPLE__)
    PrTextShaper* ct = prTextCoreTextCreate();
    Array<float> coreText = origins(ct, true);
    REQUIRE(coreText.count() == 3);
    for (uint32_t i = 0; i < 3; ++i)
        CHECK(coreText[i] == doctest::Approx(proportional[i]).epsilon(0.01));
    prTextShaperDestroy(ct);
#endif
    prTextShaperDestroy(kb);
    prTextShaperDestroy(hb);
    prFontRelease(font);
}

TEST_CASE("an upright run that a backend sets a unit at a time joins nothing across units, and keeps marks") {
    // Arabic letters that join across take their isolated forms one at a time, and a base keeps its mark.
    const PrFont* font = load("NotoSansArabic[wdth,wght].ttf");
    PrTextShaper* kb = prTextKbCreate();
    PrTextRun alone = runOf(font, "\xd8\xb9");
    Array<PrTextGlyph> isolated = shape(kb, alone);
    PrTextRun run = runOf(font, "\xd8\xb9\xd8\xb9\xd8\xb9\xd9\x8e");
    run.axis = PrTextAxis_Vertical;
    Array<PrTextGlyph> down = shape(kb, run);
    REQUIRE(isolated.count() == 1);
    REQUIRE(down.count() == 4);
    CHECK(down[0].id == isolated[0].id);
    CHECK(down[1].id == isolated[0].id);
    // The mark is at the place of its base on the line, which the unit leaves after the mark.
    CHECK(down[2].advance.y == doctest::Approx(0));
    CHECK(down[3].advance.y > 0.0f);
    CHECK(down[3].offset.y < down[2].offset.y);
    prTextShaperDestroy(kb);
    prFontRelease(font);
}

TEST_CASE("an upright cluster with a variation selector advances once in kb, as in HarfBuzz") {
    // 葛 with an ideographic variation selector, then 日, in a font that lists the sequence, in fonts without the
    // ideographs, whose clusters are .notdef, and in a font whose .notdef has no vertical metrics. kb sets each cluster
    // across on its own, and must leave the selector drawing nothing and the cluster one advance down the line.
    const char* const names[] = {
        "NotoSansJP-VF.otf", "NotoSans[wdth,wght].ttf", "Ahem.ttf", "NotoSansArabic[wdth,wght].ttf",
    };
    for (const char* name : names) {
        CAPTURE(name);
        const PrFont* font = load(name);
        PrTextRun run = runOf(font, "\xe8\x91\x9b\xf3\xa0\x84\x80\xe6\x97\xa5");
        run.axis = PrTextAxis_Vertical;
        PrTextShaper* hb = prTextHarfBuzzCreate();
        PrTextShaper* kb = prTextKbCreate();
        Array<PrTextGlyph> expected = shape(hb, run);
        Array<PrTextGlyph> units = shape(kb, run);
        CAPTURE(describe(expected));
        CAPTURE(describe(units));
        CHECK(expected.count() == 2);
        CHECK(units.count() == 2);
        bool same = units.count() == expected.count();
        for (uint32_t i = 0; same && i < units.count(); ++i)
            same =
                units[i].cluster == expected[i].cluster && units[i].advance.y == doctest::Approx(expected[i].advance.y);
        CHECK(same);
        prTextShaperDestroy(kb);
        prTextShaperDestroy(hb);
        prFontRelease(font);
    }
}

TEST_CASE("a font's size-adjust scales what it shapes") {
    const PrFont* font = load("NotoSans[wdth,wght].ttf");
    PrFontDerivation d = prFontDerivationDefault();
    d.sizeAdjust = 0.5f;
    const PrFont* half = prFontCreateDerived(font, &d);
    PrTextShaper* kb = prTextKbCreate();
    PrTextGlyphBuffer* glyphs = prTextGlyphBufferCreate();
    PrTextRun run = runOf(font, "Sized");
    REQUIRE(prTextShaperShape(kb, &run, glyphs) == PrStatus_Ok);
    float full = prTextGlyphBufferAdvance(glyphs).x;
    run.font = half;
    REQUIRE(prTextShaperShape(kb, &run, glyphs) == PrStatus_Ok);
    CHECK(prTextGlyphBufferAdvance(glyphs).x == doctest::Approx(full / 2));
    prTextGlyphBufferDestroy(glyphs);
    prTextShaperDestroy(kb);
    prFontRelease(half);
    prFontRelease(font);
}

TEST_CASE("text divides into runs of the faces that set its grapheme clusters") {
    const SetFace faces[] = {{"NotoSans[wdth,wght].ttf"}, {"NotoSansJP-VF.otf"}, {"Twemoji.ttf"}};
    PrFontSet* set = setOf(faces);
    const char* const names[] = {"Noto Sans", "Noto Sans JP", "twemoji-glyf_colr_1"};
    PrTextFont* group = fontOf(set, names);
    PrTextShaper* hb = prTextHarfBuzzCreate();
    // The exclamation mark goes back to the first family, which has it. The emoji, which Noto Sans JP lacks, falls
    // through to Twemoji. The script of the Han splits it from the Latin.
    PrStringView text = "Hi \xe6\xbc\xa2\xe5\xad\x97!\xf0\x9f\x98\x80";
    Array<PrTextItemRun> runs = itemize(group, text);
    CHECK(familiesOf(group, runs) == Array<String>({"Noto Sans", "Noto Sans JP", "Noto Sans", "twemoji-glyf_colr_1"}));
    REQUIRE(runs.count() == 4);
    CHECK(runs[1].start == 3);
    CHECK(runs[1].script == PrScript_Hani);
    CHECK(runs[2].start == 9);
    CHECK(runs[3].start == 10);
    CHECK(runs[3].end == text.size);
    // Each run shapes in the font of its face, with glyphs for all of the run.
    for (const PrTextItemRun& range : runs) {
        PrTextRun run = runOf(prTextFontMatchedFont(group, range.face), "");
        run.text = prStringSlice(text, range.start, range.end - range.start);
        for (const PrTextGlyph& glyph : shape(hb, run))
            CHECK(glyph.id != 0);
    }
    prTextShaperDestroy(hb);
    prTextFontRelease(group);
    prFontSetDestroy(set);
}

TEST_CASE("a family of more faces than a match keeps sets text, and holds the references it was given") {
    // Twelve faces of one family, of one style, each serving its own digit.
    PrFontSet* set = prFontSetCreate(nullptr);
    const PrFont* sans = load("NotoSans[wdth,wght].ttf");
    PrFontCodePointRange digits[12];
    for (uint32_t i = 0; i < 12; ++i) {
        digits[i] = PrFontCodePointRange{0x30 + i % 10, 0x30 + i % 10};
        PrFontFaceDescriptor d = prFontFaceDescriptorDefault();
        d.automatic &= PrFontFaceAutoFlags(~PrFontFaceAutoFlag_Family);
        d.family = "Digits";
        d.ranges = &digits[i];
        d.rangeCount = 1;
        prFontSetAdd(set, &d, sans);
    }
    prFontRelease(sans);
    const char* const names[] = {"Digits"};
    PrTextFont* group = fontOf(set, names);
    CHECK(itemize(group, "0123456789").count() >= 1);
    prTextFontRelease(group);
    prFontSetDestroy(set);
}

TEST_CASE("a unicode-range excludes a face from code points it has glyphs for") {
    PrFontCodePointRange kanji{0x4e00, 0x9fff};
    const SetFace faces[] = {{"NotoSansJP-VF.otf", "Kanji", &kanji}, {"NotoSans[wdth,wght].ttf"}};
    PrFontSet* set = setOf(faces);
    const char* const names[] = {"Kanji", "Noto Sans"};
    PrTextFont* group = fontOf(set, names);
    CHECK(familiesOf(group, itemize(group, "A\xe6\xbc\xa2")) == Array<String>({"Noto Sans", "Noto Sans JP"}));
    CHECK(itemize(group, "").isEmpty());
    prTextFontRelease(group);
    prFontSetDestroy(set);
}

TEST_CASE("a cluster of emoji presentation tries the emoji faces first") {
    const SetFace faces[] = {{"NotoSansJP-VF.otf"}, {"Twemoji.ttf"}};
    PrFontSet* set = setOf(faces);
    const char* const names[] = {"Noto Sans JP", "twemoji-glyf_colr_1"};
    PrTextFont* group = fontOf(set, names);
    const PrFont* jp = prTextFontMatchedFont(group, prTextFontFirst(group));
    REQUIRE(prFontCodePointGlyph(jp, 0x2665) != 0);
    // A heart suit is text by default, and emoji when a variation selector requests it.
    CHECK(familiesOf(group, itemize(group, "\xe2\x99\xa5")) == Array<String>({"Noto Sans JP"}));
    CHECK(familiesOf(group, itemize(group, "\xe2\x99\xa5\xef\xb8\x8f")) == Array<String>({"twemoji-glyf_colr_1"}));
    // A grinning face is emoji by default. Requested as text, it moves past a text face that lacks it.
    CHECK(familiesOf(group, itemize(group, "\xf0\x9f\x98\x80\xef\xb8\x8e")) == Array<String>({"twemoji-glyf_colr_1"}));
    prTextFontRelease(group);
    prFontSetDestroy(set);
}

TEST_CASE("a variation sequence shapes to the glyph that the font lists for it, with every backend but kb") {
    uint32_t backends = 0;
    for (uint32_t b = PrTextShaperBackend_Default + 1; b < PrTextShaperBackend_Count; ++b) {
        if (!prBackendIsBuilt(prTextShaperSelectInterface(), PrTextShaperBackend(b)) || b == PrTextShaperBackend_Kb)
            continue;
        ++backends;
        checkVariationSequences(PrTextShaperBackend(b));
    }
    CHECK(backends != 0);
}

// kb maps each code point to its glyph on its own, without the font's variation sequences.
TEST_CASE("kb shapes a variation sequence to the glyph that the font lists for it" * doctest::should_fail()) {
    REQUIRE(prBackendIsBuilt(prTextShaperSelectInterface(), PrTextShaperBackend_Kb));
    checkVariationSequences(PrTextShaperBackend_Kb);
}

// Noto Sans Math lists its chancery script capitals after U+FE00, and New Computer Modern Math its roundhand capitals
// after U+FE01. Each sequence is set in the face that lists it, wherever that face is in the order, and a sequence that
// no face lists is set in the first face with its base.
TEST_CASE("a cluster with a variation sequence prefers the face that lists the sequence") {
    const SetFace faces[] = {{"NotoSansMath-Regular.ttf"}, {"NewCMMath-Regular.otf"}, {"NotoSans[wdth,wght].ttf"}};
    PrFontSet* set = setOf(faces);
    const char* chancery = "\xf0\x9d\x92\x9c\xef\xb8\x80";
    const char* roundhand = "\xf0\x9d\x92\x9c\xef\xb8\x81";
    const char* unlisted = "\xf0\x9d\x92\x9c\xef\xb8\x82";
    const char* const notoFirstNames[] = {"Noto Sans Math", "NewComputerModernMath"};
    PrTextFont* notoFirst = fontOf(set, notoFirstNames);
    CHECK(familyFor(notoFirst, chancery, PrScript_Zmth) == "Noto Sans Math");
    CHECK(familyFor(notoFirst, roundhand, PrScript_Zmth) == "NewComputerModernMath");
    CHECK(familyFor(notoFirst, unlisted, PrScript_Zmth) == "Noto Sans Math");
    CHECK(familyFor(notoFirst, "\xf0\x9d\x92\x9c", PrScript_Zmth) == "Noto Sans Math");
    const char* const newCmFirstNames[] = {"NewComputerModernMath", "Noto Sans Math"};
    PrTextFont* newCmFirst = fontOf(set, newCmFirstNames);
    CHECK(familyFor(newCmFirst, chancery, PrScript_Zmth) == "Noto Sans Math");
    CHECK(familyFor(newCmFirst, roundhand, PrScript_Zmth) == "NewComputerModernMath");
    CHECK(familyFor(newCmFirst, unlisted, PrScript_Zmth) == "NewComputerModernMath");
    // A fallback family that lists the sequence is preferred to a requested face that has only its base.
    const PrFontFallbackFamily fallback{.family = "Noto Sans Math"};
    prFontSetSetFallbackFamilies(set, &fallback, 1);
    const char* const newCmOnlyNames[] = {"NewComputerModernMath"};
    PrTextFont* newCmOnly = fontOf(set, newCmOnlyNames);
    CHECK(familyFor(newCmOnly, chancery, PrScript_Zmth) == "Noto Sans Math");
    CHECK(familyFor(newCmOnly, unlisted, PrScript_Zmth) == "NewComputerModernMath");
    // The emoji presentation selectors choose by presentation, not by the faces that list them.
    const char* const sansNames[] = {"Noto Sans"};
    PrTextFont* sans = fontOf(set, sansNames);
    CHECK(familyFor(sans, "A\xef\xb8\x8e") == "Noto Sans");
    prTextFontRelease(sans);
    prTextFontRelease(newCmOnly);
    prTextFontRelease(newCmFirst);
    prTextFontRelease(notoFirst);
    prFontSetDestroy(set);
}

TEST_CASE("a run shaped with the text around it as context keeps its joining forms") {
    // The Arabic font also has Latin letters, which its range excludes. The space and the Latin letters fall to the
    // second family.
    PrFontCodePointRange range{0x600, 0x6ff};
    const SetFace faces[] = {{"NotoSansArabic[wdth,wght].ttf", "Arabic", &range}, {"NotoSans[wdth,wght].ttf"}};
    PrFontSet* set = setOf(faces);
    const char* const names[] = {"Arabic", "Noto Sans"};
    PrTextFont* group = fontOf(set, names);
    PrTextShaper* hb = prTextHarfBuzzCreate();
    const char* word = "\xd8\xa8\xd8\xb3\xd9\x85\xd9\x84\xd8\xa9";
    String text = format("{} abc", PrStringView(word));
    Array<PrTextItemRun> runs = itemize(group, text);
    REQUIRE(familiesOf(group, runs)[0] == "Noto Sans Arabic");
    CHECK(runs[0].level == 1);
    const PrFont* arabic = prTextFontMatchedFont(group, runs[0].face);
    PrTextRun run = runOf(arabic, "");
    run.direction = PrTextDirection_Rtl;
    run.text = prStringSlice(text, 0, runs[0].end);
    run.after = prStringSlice(text, runs[0].end, runs[0].contextEnd - runs[0].end);
    PrTextRun alone = run;
    alone.text = word;
    alone.after = PrStringView{};
    CHECK(idsOf(shape(hb, run)) == idsOf(shape(hb, alone)));
    prTextShaperDestroy(hb);
    prTextFontRelease(group);
    prFontSetDestroy(set);
}

TEST_CASE("a run of a font with full hinting takes the hinted advances") {
    const PrFont* font = load("NotoSans[wdth,wght].ttf");
    PrTextShaper* hb = prTextHarfBuzzCreate();
    PrFontHinter* hinter = prFontFreeTypeCreate();
    const PrFontHinting hintings[] = {PrFontHinting_Full, PrFontHinting_Light};
    for (PrFontHinting hinting : hintings) {
        PrFontDerivation d = prFontDerivationDefault();
        d.hinting = hinting;
        d.hinter = hinter;
        d.overrides = PrFontOverrideFlag_Hinting;
        const PrFont* hinted = prFontCreateDerived(font, &d);
        PrTextRun run = runOf(hinted, "minimum");
        run.kerning = PrTextKerning_None;
        run.pixelsPerEm = 11;
        for (const PrTextGlyph& g : shape(hb, run)) {
            float expected;
            if (hinting == PrFontHinting_Full)
                expected = prFontGlyphAdvance(hinted, g.id, 11);
            else
                expected = prFontGlyphAdvance(font, g.id, 0);
            CHECK(g.advance.x == doctest::Approx(expected));
            if (hinting == PrFontHinting_Full)
                CHECK(g.advance.x * 11 == doctest::Approx(prF32Round(g.advance.x * 11)));
        }
        prFontRelease(hinted);
    }
    // The shaper's cache holds the hinted fonts, and a hinter must outlive the fonts that name it.
    prTextShaperDestroy(hb);
    prFontHinterDestroy(hinter);
    prFontRelease(font);
}

TEST_CASE("a text layout breaks lines where text may break, the spaces a line ends in hanging past its width") {
    const SetFace faces[] = {{"NotoSans[wdth,wght].ttf"}};
    PrFontSet* set = setOf(faces);
    const char* const names[] = {"Noto Sans"};
    PrTextFont* font = fontOf(set, names);
    PrTextShaper* hb = prTextHarfBuzzCreate();
    PrTextLayout* layout = prTextLayoutCreate();
    PrTextLayoutDesc desc{.text = "one two three", .font = font, .shaper = hb};
    prTextLayoutSet(layout, &desc);
    REQUIRE(prTextLayoutLineCount(layout) == 1);
    float whole = prTextLayoutLine(layout, 0).width;
    CHECK(prTextLayoutExtent(layout).x == whole);

    // A width that holds "one two" and not "three": the line breaks after the space, which hangs.
    desc.width = whole - 1;
    prTextLayoutSet(layout, &desc);
    REQUIRE(prTextLayoutLineCount(layout) == 2);
    PrTextLayoutLine first = prTextLayoutLine(layout, 0);
    PrTextLayoutLine second = prTextLayoutLine(layout, 1);
    CHECK(first.start == 0);
    CHECK(first.end == 8);
    CHECK(second.start == 8);
    CHECK(second.end == 13);
    CHECK(first.width < desc.width);
    CHECK(second.top == first.top + first.height);
    CHECK(prTextLayoutExtent(layout).y == first.height + second.height);
    REQUIRE(second.runCount == 1);
    PrFontGlyphRun run = prTextLayoutRun(layout, second.runStart);
    CHECK(run.glyphCount == 5);
    CHECK(run.size == 16.0f);
    CHECK(run.glyphs[0].position.x == 0.0f);
    CHECK(run.glyphs[0].position.y == second.baseline);

    // A line feed ends a line, and one at the end leaves an empty line after it.
    desc.text = "a\nb\n";
    desc.width = 0;
    prTextLayoutSet(layout, &desc);
    REQUIRE(prTextLayoutLineCount(layout) == 3);
    CHECK(prTextLayoutLine(layout, 0).end == 2);
    CHECK(prTextLayoutLine(layout, 1).start == 2);
    CHECK(prTextLayoutLine(layout, 2).start == 4);
    CHECK(prTextLayoutLine(layout, 2).end == 4);

    // Caret stops are the starts of grapheme clusters: an accent combines with the letter before it.
    desc.text = "e\xcc\x81x";
    prTextLayoutSet(layout, &desc);
    CHECK(prTextLayoutNextCaret(layout, 0) == 3);
    CHECK(prTextLayoutNextCaret(layout, 3) == 4);
    CHECK(prTextLayoutNextCaret(layout, 4) == 4);
    prTextLayoutDestroy(layout);
    prTextShaperDestroy(hb);
    prTextFontRelease(font);
    prFontSetDestroy(set);
}

TEST_CASE("a text layout ends a line that breaks at a hyphenation opportunity with a hyphen") {
    const SetFace faces[] = {{"NotoSans[wdth,wght].ttf"}};
    PrFontSet* set = setOf(faces);
    const char* const names[] = {"Noto Sans"};
    PrTextFont* font = fontOf(set, names);
    PrTextShaper* hb = prTextHarfBuzzCreate();
    PrTextLayout* layout = prTextLayoutCreate();
    // `hy` U+00AD `phen`, in a width that holds `hy` and its hyphen but not the word.
    PrTextLayoutDesc desc{.text = "hy\xc2\xadphen", .font = font, .shaper = hb};
    prTextLayoutSet(layout, &desc);
    float whole = prTextLayoutLine(layout, 0).width;
    desc.width = whole - 1;
    prTextLayoutSet(layout, &desc);
    REQUIRE(prTextLayoutLineCount(layout) == 2);
    PrTextLayoutLine first = prTextLayoutLine(layout, 0);
    CHECK(first.end == 4);
    // The hyphen is a run of its own, after the text's.
    REQUIRE(first.runCount == 2);
    PrFontGlyphRun text = prTextLayoutRun(layout, first.runStart);
    PrFontGlyphRun run = prTextLayoutRun(layout, first.runStart + 1);
    REQUIRE(text.glyphCount >= 2);
    REQUIRE(run.glyphCount == 1);
    const PrFontGlyph& hyphen = run.glyphs[0];
    CHECK(hyphen.id == prFontCodePointGlyph(run.font, 0x2010));
    CHECK(hyphen.position.x > text.glyphs[1].position.x);
    CHECK(first.width > hyphen.position.x);
    // With hyphens none, the soft hyphen is no opportunity, and the word overflows its line.
    desc.hyphens = PrTextHyphens_None;
    prTextLayoutSet(layout, &desc);
    CHECK(prTextLayoutLineCount(layout) == 1);
    prTextLayoutDestroy(layout);
    prTextShaperDestroy(hb);
    prTextFontRelease(font);
    prFontSetDestroy(set);
}

TEST_CASE("a text layout aligns each line in the width the lines take, its start and end by its direction") {
    const SetFace faces[] = {{"NotoSans[wdth,wght].ttf"}};
    PrFontSet* set = setOf(faces);
    const char* const names[] = {"Noto Sans"};
    PrTextFont* font = fontOf(set, names);
    PrTextShaper* hb = prTextHarfBuzzCreate();
    PrTextLayout* layout = prTextLayoutCreate();
    PrTextLayoutDesc desc{.text = "word", .font = font, .shaper = hb, .width = 200};
    auto leftOf = [&](PrTextDirection direction, PrTextAlign align) {
        desc.direction = direction;
        desc.align = align;
        prTextLayoutSet(layout, &desc);
        return prTextLayoutLine(layout, 0).left;
    };
    prTextLayoutSet(layout, &desc);
    float room = 200 - prTextLayoutLine(layout, 0).width;
    CHECK(leftOf(PrTextDirection_Ltr, PrTextAlign_Start) == 0.0f);
    CHECK(leftOf(PrTextDirection_Ltr, PrTextAlign_End) == room);
    CHECK(leftOf(PrTextDirection_Rtl, PrTextAlign_Start) == room);
    CHECK(leftOf(PrTextDirection_Rtl, PrTextAlign_Left) == 0.0f);
    CHECK(leftOf(PrTextDirection_Ltr, PrTextAlign_Right) == room);
    CHECK(leftOf(PrTextDirection_Ltr, PrTextAlign_Center) == room / 2);
    prTextLayoutDestroy(layout);
    prTextShaperDestroy(hb);
    prTextFontRelease(font);
    prFontSetDestroy(set);
}

TEST_CASE("a text layout orders a line's runs for display, and puts carets at their clusters' leading edges") {
    const SetFace faces[] = {{"NotoSans[wdth,wght].ttf"}, {"NotoSansArabic[wdth,wght].ttf"}};
    PrFontSet* set = setOf(faces);
    const char* const names[] = {"Noto Sans", "Noto Sans Arabic"};
    PrTextFont* font = fontOf(set, names);
    PrTextShaper* hb = prTextHarfBuzzCreate();
    PrTextLayout* layout = prTextLayoutCreate();
    // Latin, a space, and Arabic, in a right-to-left paragraph: the Arabic goes left of the Latin.
    PrStringView text = "abc \xd8\xb3\xd9\x84\xd8\xa7\xd9\x85";
    PrTextLayoutDesc desc{.text = text, .font = font, .shaper = hb, .direction = PrTextDirection_Rtl};
    prTextLayoutSet(layout, &desc);
    REQUIRE(prTextLayoutLineCount(layout) == 1);
    PrTextLayoutLine line = prTextLayoutLine(layout, 0);
    REQUIRE(line.runCount >= 2);
    CHECK(prTextLayoutRunStart(layout, line.runStart) >= 4);
    CHECK(prTextLayoutRunStart(layout, line.runStart + line.runCount - 1) == 0);
    // The caret before the Latin is at its left edge, and before the Arabic at its right edge, left of the Latin.
    PrVec2 latin = prTextLayoutCaret(layout, 0);
    PrVec2 arabic = prTextLayoutCaret(layout, 4);
    CHECK(latin.y == line.baseline);
    CHECK(arabic.x < latin.x);
    // The end of the content of a right-to-left line is at its left.
    CHECK(prTextLayoutCaret(layout, uint32_t(text.size)).x == line.left);
    // A point left of everything is past the end of the Arabic, in its direction. A point right of everything is at the
    // end of the Latin.
    CHECK(prTextLayoutHitTest(layout, PrVec2{-10, line.baseline}) == uint32_t(text.size));
    CHECK(prTextLayoutHitTest(layout, PrVec2{1000, line.baseline}) == 3);
    CHECK(prTextLayoutHitTest(layout, PrVec2{latin.x + 0.1f, line.baseline}) == 0);
    prTextLayoutDestroy(layout);
    prTextShaperDestroy(hb);
    prTextFontRelease(font);
    prFontSetDestroy(set);
}

TEST_CASE("a text font keeps its answers where a change of its set changes none of them") {
    Layered sets;
    const PrFont* sans = load("NotoSans[wdth,wght].ttf");
    PrFontFaceDescriptor d = prFontFaceDescriptorDefault();
    d.family = "Web";
    prFontSetAddPending(sets.document, &d, 1);
    prFontSetAddPending(sets.document, &d, 2);
    prFontSetLoaded(sets.document, 1, sans);
    prFontSetLoaded(sets.document, 2, sans);
    const char* const names[] = {"Web"};
    PrTextFont* font = fontOf(sets.document, names);
    uint32_t a = prTextFontMatch(font, "a", PrScript_Latn);
    uint32_t first = prTextFontFirst(font);
    uint64_t revision = prTextFontRevision(font);

    // With the serving rule removed and a rule of the same font and style left, the same font serves, at the same
    // index.
    prFontSetRemove(sets.document, 2);
    CHECK_FALSE(prTextFontUpdate(font));
    CHECK(prTextFontRevision(font) == revision);
    CHECK(prTextFontMatch(font, "a", PrScript_Latn) == a);
    CHECK(prTextFontFirst(font) == first);
    // A change to a family that the text font does not name does not affect it.
    d.family = "Other";
    prFontSetAddPending(sets.document, &d, 3);
    CHECK_FALSE(prTextFontUpdate(font));

    // With the only serving face removed, the answers change.
    prFontSetRemove(sets.document, 1);
    CHECK(prTextFontUpdate(font));
    CHECK(prTextFontRevision(font) > revision);
    CHECK(familyFor(font, "a") == "Noto Serif");
    prTextFontRelease(font);
    prFontRelease(sans);
}

TEST_CASE("a load that changes an answer raises the revision") {
    Layered sets;
    sets.add("Web", 1, nullptr);
    const char* const names[] = {"Web"};
    PrTextFont* font = fontOf(sets.document, names);
    CHECK(familyFor(font, "a") == "Noto Serif");
    uint64_t revision = prTextFontRevision(font);
    const PrFont* sans = load("NotoSans[wdth,wght].ttf");
    prFontSetLoaded(sets.document, 1, sans);
    prFontRelease(sans);
    CHECK(prTextFontUpdate(font));
    CHECK(prTextFontRevision(font) > revision);
    CHECK(familyFor(font, "a") == "Noto Sans");
    prTextFontRelease(font);
}

TEST_CASE("after a change that keeps its answers, a text font answers new questions from its set as it is") {
    Layered sets;
    sets.add("Web", 1, "NotoSans[wdth,wght].ttf");
    const char* const names[] = {"Web"};
    PrTextFont* font = fontOf(sets.document, names);
    CHECK(familyFor(font, "a") == "Noto Sans");
    uint64_t revision = prTextFontRevision(font);

    // A face for code points that no answer reached: the answers stay, and Cyrillic text takes the new face.
    PrFontCodePointRange cyrillic{0x400, 0x4ff};
    sets.add("Web", 2, "NotoSerif[wdth,wght].ttf", &cyrillic);
    CHECK_FALSE(prTextFontUpdate(font));
    CHECK(prTextFontRevision(font) == revision);
    CHECK(familyFor(font, "\xd0\x96", PrScript_Cyrl) == "Noto Serif");

    // A pending face that only another text font requests loads, and a later question of this text font finds it
    // loaded.
    PrFontCodePointRange greek{0x370, 0x3ff};
    sets.add("Web", 3, nullptr, &greek);
    CHECK_FALSE(prTextFontUpdate(font));
    const char* const otherNames[] = {"Web"};
    PrTextFont* other = fontOf(sets.document, otherNames);
    CHECK(familyFor(other, "\xce\xb1", PrScript_Grek) == "Noto Sans");
    const PrFont* serif = load("NotoSerif[wdth,wght].ttf");
    prFontSetLoaded(sets.document, 3, serif);
    prFontRelease(serif);
    CHECK_FALSE(prTextFontUpdate(font));
    CHECK(familyFor(font, "\xce\xb1", PrScript_Grek) == "Noto Serif");
    prTextFontRelease(other);
    prTextFontRelease(font);
}

TEST_CASE("clusters of more than one code point are answered again with their scripts") {
    Layered sets;
    sets.add("Web", 1, "NotoSans[wdth,wght].ttf");
    const char* const names[] = {"Web"};
    PrTextFont* font = fontOf(sets.document, names);
    // An e with a combining acute is kept as one question, keyed by its bytes and script.
    uint32_t accented = prTextFontMatch(font, "e\xcc\x81", PrScript_Latn);
    REQUIRE(accented != kPrTextMatchNone);
    CHECK(prTextFontMatch(font, "e\xcc\x81", PrScript_Latn) == accented);
    sets.add("Web", 2, "NotoSerif[wdth,wght].ttf");
    CHECK(prTextFontUpdate(font));
    CHECK(familyFor(font, "e\xcc\x81") == "Noto Serif");
    prTextFontRelease(font);
}

TEST_CASE("a text font whose record passed its bound gives up its answers at the next change") {
    Layered sets;
    sets.add("Web", 1, "NotoSans[wdth,wght].ttf");
    const char* const names[] = {"Web"};
    PrTextFont* font = fontOf(sets.document, names);
    // One cluster of a base and more combining marks than the record can keep the bytes of.
    String cluster = "e";
    for (int i = 0; i < 40000; ++i)
        cluster.append("\xcc\x81");
    uint32_t face = prTextFontMatch(font, cluster, PrScript_Latn);
    CHECK(face != kPrTextMatchNone);
    uint64_t revision = prTextFontRevision(font);
    // The answers hold while nothing changes. A change of a face that serves none of them raises the revision, because
    // the unrecorded question cannot be asked again.
    CHECK_FALSE(prTextFontUpdate(font));
    PrFontCodePointRange cyrillic{0x400, 0x4ff};
    sets.add("Web", 2, "NotoSerif[wdth,wght].ttf", &cyrillic);
    CHECK(prTextFontUpdate(font));
    CHECK(prTextFontRevision(font) > revision);
    prTextFontRelease(font);
}

TEST_CASE("a text font sets what its families and the fallback families lack in the font that the system gives") {
    PrFontSystem* system = prFontSystemCreate(PrFontSystemBackend_Default, systemFiles());
    if (system == nullptr) {
        MESSAGE("the build has no system's fonts");
        return;
    }
    const SetFace faces[] = {{"NotoSans[wdth,wght].ttf"}};
    PrFontSet* set = setOf(faces);
    prFontSetSetSystem(set, system);
    const char* const names[] = {"Noto Sans"};
    PrTextFont* font = fontOf(set, names);
    CHECK(familyFor(font, "a") == "Noto Sans");
    // U+6F22, a Han ideograph, which Noto Sans lacks and the set has no fallback family for.
    uint32_t han = prTextFontMatch(font, "\xE6\xBC\xA2", PrScript_Hani);
    REQUIRE(han != kPrTextMatchNone);
    CHECK(prFontCodePointGlyph(prTextFontMatchedFont(font, han), 0x6f22) != 0);
    CHECK(familyFor(font, "\xE6\xBC\xA2", PrScript_Hani) != "Noto Sans");
    CHECK(prFontSetFallbackCount(set) == 1);
    // The family that joined the fallback families serves another ideograph, and the system is not asked again.
    CHECK(prTextFontMatch(font, "\xE5\xAD\x97", PrScript_Hani) != kPrTextMatchNone);
    CHECK(prFontSetFallbackCount(set) == 1);
    prTextFontRelease(font);
    prFontSetDestroy(set);
    prFontSystemDestroy(system);
}

TEST_CASE("a text font falls back to the font that the system gives for its own locale, whatever text came first") {
    PrFontSystem* system = prFontSystemCreate(PrFontSystemBackend_Default, systemFiles());
    if (system == nullptr) {
        MESSAGE("the build has no system's fonts");
        return;
    }
    // U+9AA8, which Japanese and Simplified Chinese fonts draw differently, and U+5B57, another ideograph.
    const char* bone = "\xE9\xAA\xA8";
    const char* character = "\xE5\xAD\x97";
    const char* const firsts[] = {"ja", "zh-Hans"};
    for (const char* first : firsts) {
        CAPTURE(first);
        const SetFace faces[] = {{"NotoSans[wdth,wght].ttf"}};
        PrFontSet* set = setOf(faces);
        prFontSetSetSystem(set, system);
        PrFontFamily noto = prFontFamilyFromName("Noto Sans");
        auto fontIn = [&](const char* tag) {
            PrTextFontDesc desc{
                .set = set,
                .families = &noto,
                .familyCount = 1,
                .style = prFontStyleDefault(),
                .locale = prLocaleFromTag(tag),
            };
            return prTextFontCreate(&desc);
        };
        const char* second = PrStringView(first) == "ja" ? "zh-Hans" : "ja";
        PrTextFont* before = fontIn(first);
        PrTextFont* after = fontIn(second);
        String earlier = familyFor(before, bone, PrScript_Hani);
        String later = familyFor(after, bone, PrScript_Hani);
        CHECK(!earlier.isEmpty());
        CHECK(!later.isEmpty());
        CHECK(earlier != later);
        // Each text font keeps the family for its own locale, for the next ideograph and for the first one again.
        CHECK(familyFor(before, character, PrScript_Hani) == earlier);
        CHECK(familyFor(after, character, PrScript_Hani) == later);
        CHECK(familyFor(before, bone, PrScript_Hani) == earlier);
        prTextFontRelease(after);
        prTextFontRelease(before);
        prFontSetDestroy(set);
    }
    prFontSystemDestroy(system);
}

TEST_CASE("a text font takes the set's new default family") {
    Layered sets;
    PrTextFont* font = fontOf(sets.document, {});
    CHECK(familyFor(font, "a") == "Noto Serif");
    prFontSetSetDefaultFamily(sets.document, prFontFamilyFromName("Noto Sans"));
    CHECK(prTextFontUpdate(font));
    CHECK(familyFor(font, "a") == "Noto Sans");
    prTextFontRelease(font);
}

TEST_CASE("a cluster that the list's faces lack falls back past the default family, which stands in for an empty list") {
    PrFontCodePointRange basicLatin{0x20, 0x7e};
    const SetFace faces[] = {
        {"RobotoFlex.ttf", "Latin Only", &basicLatin}, {"NotoSans[wdth,wght].ttf"}, {"NotoSerif[wdth,wght].ttf"},
    };
    PrFontSet* set = setOf(faces);
    prFontSetSetGeneric(set, PrFontGeneric_Serif, "Noto Serif");
    prFontSetSetDefaultFamily(set, prFontFamilyGeneric(PrFontGeneric_Serif));
    PrFontFallbackFamily fallback{.family = "Noto Sans", .generic = PrFontGeneric_SansSerif};
    prFontSetSetFallbackFamilies(set, &fallback, 1);
    const char* const listedNames[] = {"Latin Only"};
    PrTextFont* listed = fontOf(set, listedNames);
    CHECK(familyFor(listed, "a") == "Roboto Flex");
    CHECK(familyFor(listed, "\xce\xb1", PrScript_Grek) == "Noto Sans");
    const char* const missingNames[] = {"No Such Family"};
    PrTextFont* missing = fontOf(set, missingNames);
    CHECK(familyFor(missing, "\xce\xb1", PrScript_Grek) == "Noto Serif");
    prTextFontRelease(missing);
    prTextFontRelease(listed);
    prFontSetDestroy(set);
}

TEST_CASE("a feature set gives a run its forms, kerning, synthesis and features, and null gives the defaults") {
    PrTextFeature features[] = {{PR_FONT_TAG('l', 'i', 'g', 'a'), 0, 0, UINT32_MAX}};
    PrTextFeatureSetDesc desc{PrTextCaps_Small, PrTextVariantPosition_Superscript, PrTextKerning_None, 0, features, 1};
    PrTextFeatureSet* set = prTextFeatureSetCreate(&desc);
    PrTextRun run{};
    prTextFeatureSetApply(set, &run);
    CHECK(run.caps == PrTextCaps_Small);
    CHECK(run.position == PrTextVariantPosition_Superscript);
    CHECK(run.kerning == PrTextKerning_None);
    CHECK(run.synthesis == 0);
    REQUIRE(run.featureCount == 1);
    CHECK(run.features[0].tag == PR_FONT_TAG('l', 'i', 'g', 'a'));
    // The set keeps its own copy of the features.
    features[0].value = 1;
    CHECK(run.features[0].value == 0);
    prTextFeatureSetApply(nullptr, &run);
    CHECK(run.caps == PrTextCaps_Normal);
    CHECK(run.kerning == PrTextKerning_Auto);
    CHECK(run.synthesis == (PrTextSynthesisFlag_SmallCaps | PrTextSynthesisFlag_Position));
    CHECK(run.featureCount == 0);

    PrTextFeatureSet* other = prTextFeatureSetCreate(&desc);
    CHECK_FALSE(prTextFeatureSetEquals(set, other));
    features[0].value = 0;
    PrTextFeatureSet* equal = prTextFeatureSetCreate(&desc);
    CHECK(prTextFeatureSetEquals(set, equal));
    CHECK_FALSE(prTextFeatureSetEquals(set, nullptr));
    CHECK(prTextFeatureSetEquals(nullptr, nullptr));
    prTextFeatureSetRetain(set);
    prTextFeatureSetRelease(set);
    prTextFeatureSetRelease(set);
    prTextFeatureSetRelease(other);
    prTextFeatureSetRelease(equal);
}

TEST_CASE("a text font's variations set the axes of every font that it matches, over the values of matching") {
    const SetFace faces[] = {{"NotoSans[wdth,wght].ttf", "Sans"}};
    PrFontSet* set = setOf(faces);
    PrFontFamily family = prFontFamilyFromName("Sans");
    // A later value for an axis wins, and wins over the weight that matching gives the instance.
    const PrFontVariation variations[] = {{PR_FONT_TAG('w', 'g', 'h', 't'), 300}, {PR_FONT_TAG('w', 'g', 'h', 't'), 830}};
    PrFontStyle style = prFontStyleDefault();
    style.weight = 400;
    PrTextFontDesc desc{
        .set = set,
        .families = &family,
        .familyCount = 1,
        .style = style,
        .variations = variations,
        .variationCount = 2,
    };
    PrTextFont* varied = prTextFontCreate(&desc);
    uint32_t match = prTextFontMatch(varied, "A", PrScript_Latn);
    REQUIRE(match != kPrTextMatchNone);
    const PrFont* font = prTextFontMatchedFont(varied, match);
    float weight = 0;
    for (uint32_t i = 0; i < prFontAxisCount(font); ++i) {
        if (prFontAxis(font, i).tag == PR_FONT_TAG('w', 'g', 'h', 't'))
            weight = prFontAxisValue(font, i);
    }
    CHECK(weight == doctest::Approx(830));
    // The same character matches the same font again.
    CHECK(prTextFontMatch(varied, "B", PrScript_Latn) == match);
    prTextFontRelease(varied);
    prFontSetDestroy(set);
}

TEST_CASE("a text font measures the advance of a code point in the face that sets it, along or down the line") {
    const SetFace faces[] = {{"Ahem.ttf", "Ahem"}, {"NotoSans[wdth,wght].ttf", "Sans"}};
    PrFontSet* set = setOf(faces);
    const char* const ahemNames[] = {"Ahem"};
    PrTextFont* ahem = fontOf(set, ahemNames);
    float advance = 0;
    REQUIRE(prTextFontAdvance(ahem, '0', PrScript_Zyyy, PrTextAxis_Horizontal, &advance));
    CHECK(advance == 1.0f);
    REQUIRE(prTextFontAdvance(ahem, '0', PrScript_Zyyy, PrTextAxis_Vertical, &advance));
    CHECK(advance == 1.0f);
    const char* const sansNames[] = {"Sans"};
    PrTextFont* sans = fontOf(set, sansNames);
    REQUIRE(prTextFontAdvance(sans, '0', PrScript_Zyyy, PrTextAxis_Horizontal, &advance));
    CHECK(advance > 0.4f);
    CHECK(advance < 0.7f);
    // No face of the set has a glyph for the water ideograph.
    CHECK_FALSE(prTextFontAdvance(sans, 0x6c34, PrScript_Hani, PrTextAxis_Horizontal, &advance));
    prTextFontRelease(sans);
    prTextFontRelease(ahem);
    prFontSetDestroy(set);
}
