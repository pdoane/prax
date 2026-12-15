#include "pr/array.h"
#include "pr/draw_commands.h"
#include "pr/draw_list.h"
#include "pr/draw_renderer.h"
#include "pr/float.h"
#include "pr/font.h"
#include "pr/font_bundle.h"
#include "pr/font_set.h"
#include "pr/integer.h"
#include "pr/pdf.h"
#include "pr/pdf_annotation.h"
#include "pr/pdf_document.h"
#include "pr/pdf_draw.h"
#include "pr/string.h"

#include "pdf/src/pdf_cmap.h"
#include "pdf/src/pdf_document.h"
#include "pdf/src/pdf_encoding.h"
#include "pdf/tests/pdf_document_fixture.h"
#include "tools/harness/harness_files.h"
#include "tools/harness/harness_resources.h"
#include "tools/harness/harness_textures.h"
#include "tools/harness/test_files.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// The first page of a document drawn over white at one pixel to the point, as the options say, which the textures and
// the diagnostics of the test complete.
struct Drawn {
    Loaded loaded;
    PrDrawList* list = prDrawListCreate();
    Array<uint8_t> rgba;
    uint32_t width = 0;
    uint32_t height = 0;

    explicit Drawn(PrStringView text, PrFontSet* PR_NULLABLE fonts = nullptr,
            PrPdfDrawOptions options = prPdfDrawOptionsDefault()) : loaded(text, fonts) {
        REQUIRE(loaded.document != nullptr);
        PrPdfPage page = prPdfDocumentPage(loaded.document, 0);
        PrVec2 extent = prPdfPageExtent(&page);
        width = uint32_t(extent.x);
        height = uint32_t(extent.y);
        prDrawListClearRect(list, PrRect{0, 0, extent.x, extent.y}, prColor16FromColor(PrColor{1, 1, 1, 1}));
        options.textures = harnessMemoryTextures();
        options.diagnostics = loaded.diagnostics;
        prPdfPageDraw(loaded.document, 0, &options, list);
        rgba.resize(width * height * 4);
        PrDrawRenderer* renderer = harnessMemoryRenderer();
        CHECK(prDrawRendererRenderPixels(renderer, list, PrPixels{rgba.data(), size_t(width) * 4, {width, height}},
            PrPixelFormat_Rgba8) == PrStatus_Ok);
        prDrawRendererDestroy(renderer);
    }
    ~Drawn() { prDrawListRelease(list); }
    Drawn(const Drawn&) = delete;
    Drawn& operator=(const Drawn&) = delete;

    // The pixel at (x, y), counted from the top left, as 0xRRGGBB.
    uint32_t at(uint32_t x, uint32_t y) const {
        const uint8_t* p = &rgba[(y * width + x) * 4];
        return uint32_t(p[0]) << 16 | uint32_t(p[1]) << 8 | p[2];
    }
    // The red of the pixel at (x, y).
    uint8_t red(uint32_t x, uint32_t y) const { return rgba[(y * width + x) * 4]; }
};

constexpr uint32_t kWhite = 0xffffff;
constexpr uint32_t kBlack = 0x000000;
constexpr uint32_t kRed = 0xff0000;
constexpr uint32_t kGreen = 0x00ff00;
constexpr uint32_t kBlue = 0x0000ff;

// Appends the keys of the marks that `list` pushes, and those of the lists that it embeds, in order.
void appendMarks(const PrDrawList* list, Array<uint64_t>& out) {
    const PrDrawCommand* commands = prDrawListCommands(list);
    for (uint32_t i = 0; i < prDrawListCommandCount(list); ++i) {
        if (commands[i].kind == PrDrawCommandKind_PushMark)
            out.push(commands[i].key);
        else if (commands[i].kind == PrDrawCommandKind_Embed)
            appendMarks(commands[i].embed.list, out);
    }
}

// The bytes of a CMYK ICC profile, as hexadecimal for ASCIIHexDecode: a 16-bit table over a grid of two points per ink,
// whose color is L* `lightness` with a* and b* 0 except under full black, which is L* 0. Its inks other than black are
// as light as `lightness` says, which the conversion without a profile does not make them.
String cmykProfile(uint32_t lightness) {
    Array<uint8_t> bytes;
    auto put32 = [&](uint32_t v) {
        for (int shift = 24; shift >= 0; shift -= 8)
            bytes.push(uint8_t(v >> shift));
    };
    auto put16 = [&](uint32_t v) {
        bytes.push(uint8_t(v >> 8));
        bytes.push(uint8_t(v));
    };
    auto text = [&](const char* four) {
        for (uint32_t i = 0; i < 4; ++i)
            bytes.push(uint8_t(four[i]));
    };
    // The header, with its size filled in last, and a table of the one tag.
    for (uint32_t i = 0; i < 128; ++i)
        bytes.push(0);
    for (uint32_t i = 0; i < 4; ++i) {
        bytes[16 + i] = uint8_t("CMYK"[i]);
        bytes[20 + i] = uint8_t("Lab "[i]);
        bytes[36 + i] = uint8_t("acsp"[i]);
    }
    put32(1);
    text("A2B0");
    put32(144);
    uint32_t sizeAt = bytes.count();
    put32(0);
    uint32_t start = bytes.count();
    text("mft2");
    put32(0);
    bytes.push(4);
    bytes.push(3);
    bytes.push(2);
    bytes.push(0);
    for (uint32_t i = 0; i < 9; ++i)
        put32(i % 4 == 0 ? 0x10000 : 0);
    put16(2);
    put16(2);
    for (uint32_t i = 0; i < 4; ++i) {
        put16(0);
        put16(0xffff);
    }
    // Lab's 16-bit encoding of version 2 puts L* 100 at 0xff00 and a* and b* 0 at 0x8000.
    for (uint32_t point = 0; point < 16; ++point) {
        put16((point & 1) != 0 ? 0 : lightness * 0xff00 / 100);
        put16(0x8000);
        put16(0x8000);
    }
    for (uint32_t i = 0; i < 3; ++i) {
        put16(0);
        put16(0xffff);
    }
    uint32_t tagSize = bytes.count() - start;
    for (uint32_t i = 0; i < 4; ++i)
        bytes[sizeAt + i] = uint8_t(tagSize >> (24 - 8 * i));
    for (uint32_t i = 0; i < 4; ++i)
        bytes[i] = uint8_t(bytes.count() >> (24 - 8 * i));
    String hex;
    const char digits[] = "0123456789ABCDEF";
    for (uint8_t byte : bytes) {
        char pair[2] = {digits[byte >> 4], digits[byte & 15]};
        hex.append(PrStringView{pair, 2});
    }
    hex.append(">");
    return hex;
}

// A page of 10 by 10 points whose content is `content` and whose resources are `resources`, in a document whose output
// intents are `documentIntents` and the page's `pageIntents`, either of which may be empty. Objects from 5 up are the
// test's own, which `extra` writes.
template <typename Extra>
String withIntents(PrStringView documentIntents, PrStringView pageIntents, PrStringView content, PrStringView resources,
        Extra extra) {
    Builder b;
    String catalog("<< /Type /Catalog /Pages 2 0 R ");
    if (documentIntents.size != 0)
        catalog.append("/OutputIntents ").append(documentIntents);
    b.object(1, catalog.append(" >>"));
    b.object(2, "<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
    String page("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 10 10] /Contents 4 0 R /Resources ");
    page.append(resources);
    if (pageIntents.size != 0)
        page.append(" /OutputIntents ").append(pageIntents);
    b.object(3, page.append(" >>"));
    b.stream(4, "", content);
    extra(b);
    b.finish();
    return b.text;
}

// The bytes of a font file of the tests' fonts.
String fontFile(PrStringView name) {
    String path(PR_FONTS_DIR "/");
    path.append(name);
    Array<uint8_t> bytes = readFile(path);
    return String(PrStringView{reinterpret_cast<const char*>(bytes.data()), bytes.count()});
}

// Ahem, whose glyphs are boxes: X fills its em from the descent of 0.2 to the ascent of 0.8, and space is empty.
const String& ahem() {
    static String bytes = fontFile("Ahem.ttf");
    return bytes;
}

// The glyph of `codePoint` in Ahem.
uint16_t ahemGlyph(uint32_t codePoint) {
    const PrFont* font = nullptr;
    const PrBlob* blob = prBlobCopy(prStringBytes(ahem()));
    REQUIRE(prFontCreate(blob, 0, nullptr, &font) == PrStatus_Ok);
    prBlobRelease(blob);
    uint16_t glyph = prFontCodePointGlyph(font, codePoint);
    prFontRelease(font);
    return glyph;
}

// A page of `width` by `height` whose content is `content` and whose font /F is Ahem as a simple TrueType font of
// WinAnsiEncoding, every code 1000 wide, with `entries` in its dictionary.
String ahemPage(PrStringView content, PrStringView entries = "", uint32_t width = 40, uint32_t height = 20) {
    return onePage(content, "<< /Font << /F 5 0 R >> >>", [&](Builder& b) {
        String font("<< /Type /Font /Subtype /TrueType /BaseFont /Ahem /Encoding /WinAnsiEncoding /FirstChar 32 "
            "/LastChar 126 /Widths [");
        for (uint32_t code = 32; code <= 126; ++code)
            font.append(" 1000");
        font.append("] /FontDescriptor 6 0 R ").append(entries).append(" >>");
        b.object(5, font);
        b.object(6, "<< /Type /FontDescriptor /FontName /Ahem /Flags 32 /FontBBox [0 -200 1000 800] /ItalicAngle 0 "
            "/Ascent 800 /Descent -200 /CapHeight 800 /StemV 80 /FontFile2 7 0 R >>");
        b.stream(7, "", ahem());
    }, width, height);
}

// The text of the glyph runs that `list` draws, and of the lists that it embeds, in order.
void appendText(const PrDrawList* list, String& out) {
    const PrDrawCommand* commands = prDrawListCommands(list);
    for (uint32_t i = 0; i < prDrawListCommandCount(list); ++i) {
        if (commands[i].kind == PrDrawCommandKind_Glyphs)
            out.append(commands[i].glyphs->text);
        else if (commands[i].kind == PrDrawCommandKind_Embed)
            appendText(commands[i].embed.list, out);
    }
}

String textOf(const Drawn& drawn) {
    String out;
    appendText(drawn.list, out);
    return out;
}

// The clusters of the glyph runs that `list` draws, and of the lists that it embeds, in order, separated by spaces.
// Each is checked to be within its run's text.
void appendClusters(const PrDrawList* list, String& out) {
    const PrDrawCommand* commands = prDrawListCommands(list);
    for (uint32_t i = 0; i < prDrawListCommandCount(list); ++i) {
        if (commands[i].kind == PrDrawCommandKind_Embed)
            appendClusters(commands[i].embed.list, out);
        const PrFontGlyphRun* run = commands[i].kind == PrDrawCommandKind_Glyphs ? commands[i].glyphs : nullptr;
        for (uint32_t g = 0; run != nullptr && run->clusters != nullptr && g < run->glyphCount; ++g) {
            CHECK(run->clusters[g] < run->text.size);
            char number[kPrU64TextMaxBytes];
            out.append(out.isEmpty() ? "" : " ").append(PrStringView{number, prU64FormatDecimal(run->clusters[g], number)});
        }
    }
}

String clustersOf(const Drawn& drawn) {
    String out;
    appendClusters(drawn.list, out);
    return out;
}

constexpr uint32_t kYellow = 0xffff00;

// A file of one page 20 points square, object 3, whose content is `content` and whose Annots are `annotations`, with
// `catalog` added to its catalog and `page` to its page. Objects from 10 up are the test's own, which `extra` writes.
template <typename Extra>
String annotated(PrStringView annotations, Extra extra, PrStringView catalog = "", PrStringView content = "",
        PrStringView page = "") {
    Builder b;
    String root("<< /Type /Catalog /Pages 2 0 R ");
    root.append(catalog).append(" >>");
    b.object(1, root);
    b.object(2, "<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
    String dictionary("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 20 20] /Contents 4 0 R /Annots [");
    dictionary.append(annotations).append("] ").append(page).append(" >>");
    b.object(3, dictionary);
    b.stream(4, "", content);
    extra(b);
    b.finish();
    return b.text;
}

// A form XObject that fills its bounding box, the unit square, with the color of `fill`, an operation such as `1 0 0
// rg`.
String filled(PrStringView fill) {
    String content(fill);
    content.append(" 0 0 1 1 re f");
    return content;
}

const char* kSquareBox = "/Type /XObject /Subtype /Form /BBox [0 0 1 1]";

// Draws the file's first page with `intent` and `zoom`.
PrPdfDrawOptions intended(PrPdfIntent intent, float zoom = 1) {
    PrPdfDrawOptions options = prPdfDrawOptionsDefault();
    options.intent = intent;
    options.zoom = zoom;
    return options;
}

// The annotations of the first page of the document.
Span<const PrPdfAnnotation> annotationsOf(const Loaded& loaded) {
    uint32_t count = 0;
    const PrPdfAnnotation* annotations = prPdfPageAnnotations(loaded.document, 0, &count);
    return Span<const PrPdfAnnotation>(annotations, count);
}

// The standard 14 fonts, which variable text that names Helvetica is set in.
struct StandardFonts {
    PrFontSet* fonts = prFontSetCreate(nullptr);

    StandardFonts() {
        PrFontBundle bundle = PrFontBundle_Standard14;
        REQUIRE(prFontBundleInstall(fonts, programResources(), &bundle, 1) == prFontBundleFileCount(&bundle, 1));
    }
    ~StandardFonts() { prFontSetDestroy(fonts); }
    StandardFonts(const StandardFonts&) = delete;
    StandardFonts& operator=(const StandardFonts&) = delete;
};

// Returns true if any pixel of the page is the color `color`, within `tolerance` in each channel.
bool shows(const Drawn& d, uint32_t color, int32_t tolerance = 0) {
    for (uint32_t y = 0; y < d.height; ++y) {
        for (uint32_t x = 0; x < d.width; ++x) {
            uint32_t c = d.at(x, y);
            int32_t dr = int32_t(c >> 16) - int32_t(color >> 16);
            int32_t dg = int32_t((c >> 8) & 0xff) - int32_t((color >> 8) & 0xff);
            int32_t db = int32_t(c & 0xff) - int32_t(color & 0xff);
            if (dr <= tolerance && dr >= -tolerance && dg <= tolerance && dg >= -tolerance && db <= tolerance &&
                    db >= -tolerance)
                return true;
        }
    }
    return false;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("pdf draw: a fill paints in default user space, whose origin is the page's bottom left") {
    Drawn d(onePage("1 0 0 rg 0 0 5 5 re f 0 0 1 rg 5 5 5 5 re f"));
    CHECK(d.at(2, 7) == kRed);
    CHECK(d.at(7, 2) == kBlue);
    CHECK(d.at(2, 2) == kWhite);
    CHECK(d.at(7, 7) == kWhite);
    CHECK(prPdfDiagnosticCount(d.loaded.diagnostics) == 0);
}

TEST_CASE("pdf draw: cm transforms the paths after it, and Q restores the matrix and the clip that q saved") {
    Drawn d(onePage("q 2 0 0 2 0 0 cm 0 0 2.5 5 re W n 0 g 0 0 5 5 re f Q 0 1 0 rg 9 0 1 10 re f"));
    // The clip, 5 by 10 after the scale, holds the fill to the left half.
    CHECK(d.at(2, 2) == kBlack);
    CHECK(d.at(2, 8) == kBlack);
    CHECK(d.at(6, 5) == kWhite);
    // After Q, neither the scale nor the clip applies.
    CHECK(d.at(9, 5) == kGreen);
}

TEST_CASE("pdf draw: stroking honors the width, and a width of zero is the thinnest line") {
    Drawn d(onePage("0 G 2 w 0 5 m 10 5 l S 0 w 5 0 m 5 3 l S", "<< >>"));
    CHECK(d.at(1, 4) == kBlack);
    CHECK(d.at(1, 5) == kBlack);
    CHECK(d.at(1, 2) == kWhite);
    // The hairline covers about a pixel's width, split between the two that it straddles.
    CHECK(d.red(4, 8) + d.red(5, 8) < 2 * 255 - 200);
}

TEST_CASE("pdf draw: an ExtGState's alpha and blend mode apply to what is painted after gs") {
    Drawn d(onePage("/Half gs 0 g 0 0 5 10 re f /Multiply gs 1 0 0 rg 0 0 10 10 re f",
        "<< /ExtGState << /Half << /ca 0.5 >> /Multiply << /ca 1 /BM /Multiply >> >> >>"));
    // Half black over white is middle gray, which red multiplies to a dark red.
    uint8_t gray = d.red(2, 5);
    CHECK(gray > 120);
    CHECK(gray < 135);
    CHECK((d.at(2, 5) & 0xffff) == 0);
    CHECK(d.at(7, 5) == kRed);
}

TEST_CASE("pdf draw: color spaces set by cs and sc paint, and the Indexed space looks up its table") {
    Drawn d(onePage("/Ix cs 1 sc 0 0 10 5 re f /DeviceCMYK cs 1 0 1 0 sc 0 5 10 5 re f",
        "<< /ColorSpace << /Ix [/Indexed /DeviceRGB 1 <FF0000 0000FF>] >> >>"));
    CHECK(d.at(5, 7) == kBlue);
    CHECK(d.at(5, 2) == kGreen);
}

TEST_CASE("pdf draw: DeviceCMYK without an output intent converts as 10.4.2.5 does, black added to each ink") {
    Drawn d(onePage("0 1 1 0 k 0 0 5 10 re f 0.5 0 0 0.5 k 5 0 5 10 re f"));
    CHECK(d.at(2, 5) == kRed);
    // Cyan and black of one half each sum to full cyan; the other inks are half black's.
    CHECK(d.at(7, 5) == 0x008080);
}

TEST_CASE("pdf draw: an output intent's profile characterizes the device family of its model") {
    auto profile = [](Builder& b, uint32_t number, uint32_t lightness) {
        b.stream(number, "/N 4 /Filter /ASCIIHexDecode", cmykProfile(lightness));
    };
    const char* content = "1 0 0 0 k 0 0 5 5 re f 0 0 0 1 k 5 0 5 5 re f 1 0 0 rg 0 5 5 5 re f";
    const char* intent = "[<< /Type /OutputIntent /S /GTS_PDFX /OutputConditionIdentifier (Custom) /DestOutputProfile 5 0 R >>]";
    Drawn document(withIntents(intent, "", content, "<< >>", [&](Builder& b) { profile(b, 5, 100); }));
    // Under the profile, cyan ink is the paper's white and black ink is black. DeviceRGB is not characterized by a CMYK
    // profile.
    CHECK(document.at(2, 7) == kWhite);
    CHECK(document.at(7, 7) == kBlack);
    CHECK(document.at(2, 2) == kRed);

    // A page's own output intents are used over the document's.
    const char* pageIntent = "[<< /Type /OutputIntent /S /GTS_PDFX /OutputConditionIdentifier (Custom) "
        "/DestOutputProfile 6 0 R >>]";
    Drawn page(withIntents(intent, pageIntent, content, "<< >>", [&](Builder& b) {
        profile(b, 5, 100);
        profile(b, 6, 50);
    }));
    // L* 50 is about 119 in sRGB.
    CHECK(page.red(2, 7) > 110);
    CHECK(page.red(2, 7) < 128);

    // A default space replaces the device family before any output intent characterizes it (8.6.5.6).
    Drawn defaulted(withIntents(intent, "", content,
        "<< /ColorSpace << /DefaultCMYK [/DeviceN [/C /M /Y /K] /DeviceRGB 7 0 R] >> >>", [&](Builder& b) {
            profile(b, 5, 100);
            b.stream(7, "/FunctionType 4 /Domain [0 1 0 1 0 1 0 1] /Range [0 1 0 1 0 1]", "{pop pop pop 0 0}");
        }));
    CHECK(defaulted.at(2, 7) == kRed);
}

TEST_CASE("pdf draw: an image fills the unit square of user space, its first row at the top") {
    Drawn d(onePage("q 10 0 0 10 0 0 cm /Im Do Q", "<< /XObject << /Im 5 0 R >> >>", [](Builder& b) {
        b.stream(5, "/Type /XObject /Subtype /Image /Width 2 /Height 2 /BitsPerComponent 8 /ColorSpace /DeviceRGB",
            literal("\xff\x00\x00\x00\xff\x00\x00\x00\xff\xff\xff\xff"));
    }));
    CHECK(d.at(2, 2) == kRed);
    CHECK(d.at(7, 2) == kGreen);
    CHECK(d.at(2, 7) == kBlue);
    CHECK(d.at(7, 7) == kWhite);
}

TEST_CASE("pdf draw: an inline image draws as an image XObject of its abbreviated entries does") {
    Drawn d(onePage(literal("q 10 0 0 10 0 0 cm BI /W 2 /H 1 /BPC 8 /CS /G ID \x00\xff EI Q")));
    CHECK(d.at(2, 5) == kBlack);
    CHECK(d.at(7, 5) == kWhite);
    CHECK(prPdfDiagnosticCount(d.loaded.diagnostics) == 0);
}

TEST_CASE("pdf draw: inline images of the same dictionary and data share the texture that the document keeps") {
    Drawn d(onePage(literal("q 5 0 0 10 0 0 cm BI /W 2 /H 1 /BPC 8 /CS /G ID \x00\xff EI Q "
        "q 5 0 0 10 5 0 cm BI /W 2 /H 1 /BPC 8 /CS /G ID \x00\xff EI Q "
        "q 5 0 0 10 0 0 cm BI /W 2 /H 1 /BPC 8 /CS /G ID \xff\x00 EI Q")));
    const PdfDocument& document = *d.loaded.document;
    CHECK(document.images.count == 2);
    CHECK(d.at(2, 5) == kWhite);
}

TEST_CASE("pdf draw: a form draws its content in its matrix, clipped to its bounding box") {
    Drawn d(onePage("/F Do", "<< /XObject << /F 5 0 R >> >>", [](Builder& b) {
        b.stream(5, "/Type /XObject /Subtype /Form /BBox [0 0 5 10] /Matrix [1 0 0 1 0 0]", "1 0 0 rg 0 0 10 10 re f");
    }));
    CHECK(d.at(2, 5) == kRed);
    CHECK(d.at(7, 5) == kWhite);
}

TEST_CASE("pdf draw: a transparency group composites as one, at its alpha") {
    // Two overlapping black squares at half alpha inside a group at full alpha overlap darker; the same squares in a
    // knockout group composite each against the backdrop, so their overlap is no darker.
    const char* content = "0 0 6 10 re f 4 0 6 10 re f";
    auto form = [&](PrStringView group) {
        return onePage("/F Do", "<< /XObject << /F 5 0 R >> >>", [&](Builder& b) {
            String dictionary("/Type /XObject /Subtype /Form /BBox [0 0 10 10] /Resources << /ExtGState << /H << /ca 0.5 >> "
                ">> >> /Group ");
            dictionary.append(group);
            String body("/H gs ");
            body.append(content);
            b.stream(5, dictionary, body);
        });
    };
    Drawn plain(form("<< /S /Transparency >>"));
    Drawn knockout(form("<< /S /Transparency /K true >>"));
    CHECK(plain.red(5, 5) < plain.red(1, 5) - 40);
    CHECK(int(knockout.red(5, 5)) - int(knockout.red(1, 5)) <= 2);
    CHECK(int(knockout.red(5, 5)) - int(knockout.red(1, 5)) >= -2);
}

TEST_CASE("pdf draw: a soft mask's luminosity masks what is painted under it") {
    Drawn d(onePage("/M gs 0 g 0 0 10 10 re f", "<< /ExtGState << /M << /SMask << /S /Luminosity /G 5 0 R >> >> >> >>",
        [](Builder& b) {
            b.stream(5, "/Type /XObject /Subtype /Form /BBox [0 0 10 10] /Group << /S /Transparency /CS /DeviceGray >>",
                "1 g 0 0 5 10 re f");
        }));
    // The mask is white over the left half and the backdrop's black elsewhere.
    CHECK(d.at(2, 5) == kBlack);
    CHECK(d.at(7, 5) == kWhite);
}

TEST_CASE("pdf draw: an axial shading blends along its axis, and sh fills the clip") {
    Drawn d(onePage("/Sh sh", "<< /Shading << /Sh 5 0 R >> >>", [](Builder& b) {
        b.object(5, "<< /ShadingType 2 /ColorSpace /DeviceGray /Coords [0 0 10 0] "
            "/Function << /FunctionType 2 /Domain [0 1] /C0 [0] /C1 [1] /N 1 >> >>");
    }));
    CHECK(d.red(0, 5) < 30);
    CHECK(d.red(9, 5) > 225);
    CHECK(d.red(5, 5) > 100);
    CHECK(d.red(5, 5) < 155);
}

TEST_CASE("pdf draw: a tiling pattern repeats its cell at its steps") {
    Drawn d(onePage("/Pattern cs /P scn 0 0 10 10 re f", "<< /Pattern << /P 5 0 R >> >>", [](Builder& b) {
        b.stream(5, "/Type /Pattern /PatternType 1 /PaintType 1 /TilingType 1 /BBox [0 0 4 4] /XStep 4 /YStep 4",
            "1 0 0 rg 0 0 2 2 re f");
    }));
    // The cells' red squares are at the bottom left of each 4 by 4 step, from the page's origin.
    CHECK(d.at(1, 9) == kRed);
    CHECK(d.at(5, 9) == kRed);
    CHECK(d.at(1, 5) == kRed);
    CHECK(d.at(3, 9) == kWhite);
    CHECK(d.at(1, 7) == kWhite);
}

TEST_CASE("pdf draw: an uncolored pattern paints its cell in the color that scn gives with its name") {
    Drawn d(onePage("/Cs cs 0 0 1 /P scn 0 0 10 10 re f",
        "<< /ColorSpace << /Cs [/Pattern /DeviceRGB] >> /Pattern << /P 5 0 R >> >>", [](Builder& b) {
            b.stream(5, "/Type /Pattern /PatternType 1 /PaintType 2 /TilingType 1 /BBox [0 0 10 10] /XStep 10 /YStep 10",
                "1 0 0 rg 0 0 10 10 re f");
        }));
    CHECK(d.at(5, 5) == kBlue);
}

TEST_CASE("pdf draw: marked content with an MCID is a mark keyed by the page and the MCID") {
    Drawn d(onePage("/P << /MCID 3 >> BDC 0 0 5 5 re f EMC /Span BMC 5 5 5 5 re f EMC /P /Props BDC EMC",
        "<< /Properties << /Props << /MCID 4 >> >> >>"));
    Array<uint64_t> keys;
    appendMarks(d.list, keys);
    REQUIRE(keys.count() == 2);
    CHECK(keys[0] == prPdfMarkKey(3, 3));
    CHECK(keys[1] == prPdfMarkKey(3, 4));
}

TEST_CASE("pdf draw: a mark and a clip that interleave close as their own operators close them") {
    // The clip of q closes inside the sequence, and the sequence's EMC after Q: neither outlives its end.
    Drawn d(onePage("/P << /MCID 0 >> BDC q 0 0 5 10 re W n Q EMC 1 0 0 rg 0 0 10 10 re f "
        "q /P << /MCID 1 >> BDC 0 0 5 10 re W n EMC 0 0 1 rg 0 0 10 10 re f Q"));
    // The second clip is in force until Q, after the EMC.
    CHECK(d.at(2, 5) == kBlue);
    CHECK(d.at(7, 5) == kRed);
    CHECK(prPdfDiagnosticCount(d.loaded.diagnostics) == 0);
}

TEST_CASE("pdf draw: optional content that the default configuration turns off is not drawn") {
    Builder b;
    b.object(1, "<< /Type /Catalog /Pages 2 0 R /OCProperties << /OCGs [5 0 R 6 0 R] /D << /OFF [5 0 R] >> >> >>");
    b.object(2, "<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
    b.object(3, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 10 10] /Contents 4 0 R "
        "/Resources << /Properties << /Off 5 0 R /On 6 0 R /Any 7 0 R >> >> >>");
    b.stream(4, "", "/OC /Off BDC 1 0 0 rg 0 0 5 5 re f EMC /OC /On BDC 0 0 1 rg 5 0 5 5 re f EMC "
        "/OC /Any BDC 0 1 0 rg 0 5 10 5 re f EMC");
    b.object(5, "<< /Type /OCG /Name (Off) >>");
    b.object(6, "<< /Type /OCG /Name (On) >>");
    b.object(7, "<< /Type /OCMD /OCGs [5 0 R 6 0 R] /P /AllOn >>");
    b.finish();
    Drawn d(b.text);
    CHECK(d.at(2, 7) == kWhite);
    CHECK(d.at(7, 7) == kBlue);
    CHECK(d.at(5, 2) == kWhite);
}

TEST_CASE("pdf draw: damaged content is diagnosed and skipped, and what follows it draws") {
    Drawn d(onePage("frobnicate 1 0 0 rg /Missing Do 0 0 re /Gone gs Q EMC 0 0 10 10 re f"));
    CHECK(d.at(5, 5) == kRed);
    CHECK(d.loaded.count(PrPdfDiagnosticKind_OperatorUnknown) == 1);
    CHECK(d.loaded.count(PrPdfDiagnosticKind_ResourceMissing) == 2);
    CHECK(d.loaded.count(PrPdfDiagnosticKind_OperandsWrong) == 1);
    CHECK(d.loaded.count(PrPdfDiagnosticKind_NestingUnbalanced) == 2);
}

TEST_CASE("pdf draw: a form that draws itself is drawn once, and the loop diagnosed") {
    Drawn d(onePage("/F Do", "<< /XObject << /F 5 0 R >> >>", [](Builder& b) {
        b.stream(5, "/Type /XObject /Subtype /Form /BBox [0 0 10 10] /Resources << /XObject << /F 5 0 R >> >>",
            "0 0 1 rg 0 0 10 10 re f /F Do");
    }));
    CHECK(d.at(5, 5) == kBlue);
    CHECK(d.loaded.count(PrPdfDiagnosticKind_ResourceDamaged) == 1);
}

TEST_CASE("pdf draw: a transfer function maps the components of what a fully opaque object paints") {
    // Inverts each component: red paints cyan.
    const char* invert = "<< /FunctionType 2 /Domain [0 1] /C0 [1] /C1 [0] /N 1 >>";
    auto page = [&](PrStringView content, PrStringView state) {
        String resources("<< /ExtGState << /T ");
        resources.append(state).append(" >> /XObject << /I 5 0 R >> >>");
        return onePage(content, resources, [](Builder& b) {
            b.stream(5, "/Type /XObject /Subtype /Image /Width 1 /Height 1 /ColorSpace /DeviceRGB /BitsPerComponent 8",
                literal("\xff\x00\x00"));
        });
    };
    String tr("<< /TR ");
    tr.append(invert).append(" >>");
    CHECK(Drawn(page("/T gs 1 0 0 rg 0 0 10 10 re f", tr)).at(5, 5) == 0x00ffff);
    // An image's pixels too.
    CHECK(Drawn(page("/T gs 10 0 0 10 0 0 cm /I Do", tr)).at(5, 5) == 0x00ffff);
    // An array gives red, green, blue and gray their own; a display uses the first three.
    String array("<< /TR [");
    array.append(invert).append(" /Identity /Identity /Identity] >>");
    CHECK(Drawn(page("/T gs 1 0 0 rg 0 0 10 10 re f", array)).at(5, 5) == kBlack);
    // TR2 takes precedence over TR, and Default is the function at the start of the page, the identity.
    String both("<< /TR2 /Default /TR ");
    both.append(invert).append(" >>");
    CHECK(Drawn(page("/T gs 1 0 0 rg 0 0 10 10 re f", both)).at(5, 5) == kRed);
    // An object that is not fully opaque takes the identity (11.7.5.2): red at half alpha over white is pink.
    String translucent("<< /ca 0.5 /TR ");
    translucent.append(invert).append(" >>");
    uint32_t pink = Drawn(page("/T gs 1 0 0 rg 0 0 10 10 re f", translucent)).at(5, 5);
    CHECK((pink >> 16) == 0xff);
    CHECK((pink & 0xff) > 0x70);
    CHECK((pink & 0xff) < 0x90);
}

TEST_CASE("pdf draw: a soft mask's transfer function maps the group's values to the mask's") {
    // The group paints the left half. Inverted, the mask is clear there and full elsewhere, outside the group too.
    auto page = [](PrStringView subtype) {
        String resources("<< /ExtGState << /M << /SMask << /S /");
        resources.append(subtype).append(" /G 5 0 R /TR << /FunctionType 2 /Domain [0 1] /C0 [1] /C1 [0] /N 1 >> >> >> >> >>");
        return onePage("/M gs 0 g 0 0 10 10 re f", resources, [](Builder& b) {
            b.stream(5, "/Type /XObject /Subtype /Form /BBox [0 0 10 10] /Group << /S /Transparency /CS /DeviceGray >>",
                "1 g 0 0 5 10 re f");
        });
    };
    Drawn luminosity(page("Luminosity"));
    CHECK(luminosity.at(2, 5) == kWhite);
    CHECK(luminosity.at(7, 5) == kBlack);
    Drawn alpha(page("Alpha"));
    CHECK(alpha.at(2, 5) == kWhite);
    CHECK(alpha.at(7, 5) == kBlack);
}

TEST_CASE("pdf draw: a line thinner than a pixel is a hairline of the page, in a pattern's cell too") {
    // The cell is a tenth of a point to its unit, and its line a twentieth of a pixel wide; drawn a pixel wide, it
    // covers most of the row of pixels from 2 to 3 points up, every 4 points, as the tile is sampled. A line of the
    // cell's unit would cover a tenth of it.
    Drawn d(onePage("/Pattern cs /P scn 0 0 10 10 re f", "<< /Pattern << /P 5 0 R >> >>", [](Builder& b) {
        b.stream(5, "/Type /Pattern /PatternType 1 /PaintType 1 /TilingType 1 /BBox [0 0 40 40] /XStep 40 /YStep 40 "
            "/Matrix [0.1 0 0 0.1 0 0]", "1 0 0 RG 0.5 w 0 25 m 40 25 l S");
    }));
    CHECK(d.red(5, 7) == 0xff);
    CHECK((d.at(5, 7) & 0xff) < 0x80);
    CHECK((d.at(5, 3) & 0xff) < 0x80);
    CHECK(d.at(5, 5) == kWhite);
}

TEST_CASE("pdf draw: an image larger than a texture can be is reduced to fit, and draws") {
    // A column of 20000 samples, short of data, which reads as black.
    Drawn d(onePage("10 0 0 10 0 0 cm /I Do", "<< /XObject << /I 5 0 R >> >>", [](Builder& b) {
        b.stream(5, "/Type /XObject /Subtype /Image /Width 1 /Height 20000 /ColorSpace /DeviceGray /BitsPerComponent 8",
            literal("\x00"));
    }));
    CHECK(d.at(5, 5) == kBlack);
}

TEST_CASE("pdf draw: a dash pattern keeps its place along a line, however far its phase or the line reaches") {
    // Dashes of 2 and gaps of 2 along a line 2 wide through the rows of pixels 4 and 5, which `dash` sets.
    auto dashes = [](PrStringView dash, PrStringView line) {
        String content(dash);
        content.append(" 2 w ").append(line).append(" S");
        return Drawn(onePage(content, "<< >>", [](Builder&) {}));
    };
    // A phase of 400000001 is 1 into the pattern, which single precision would round to 0.
    Drawn far(dashes("[2 2] 400000001 d", "0 5 m 10 5 l"));
    CHECK(far.at(0, 4) == kBlack);
    CHECK(far.at(1, 4) == kWhite);
    CHECK(far.at(2, 4) == kWhite);
    CHECK(far.at(3, 4) == kBlack);
    // A negative phase is a period further on: -3 is 1.
    Drawn negative(dashes("[2 2] -3 d", "0 5 m 10 5 l"));
    CHECK(negative.at(0, 4) == kBlack);
    CHECK(negative.at(1, 4) == kWhite);
    CHECK(negative.at(3, 4) == kBlack);
    // A line of fifty million dashes is dashed where it shows, its dashes counted from its start.
    Drawn line(dashes("[2 2] 0 d", "-100000000 5 m 100000000 5 l"));
    CHECK(line.at(0, 4) == kBlack);
    CHECK(line.at(2, 4) == kWhite);
    CHECK(line.at(4, 4) == kBlack);
    // A pattern with a negative length is ignored, and the one in force stays.
    Drawn damaged(dashes("[2 2] 0 d [1 -1] 0 d", "0 5 m 10 5 l"));
    CHECK(damaged.at(1, 4) == kBlack);
    CHECK(damaged.at(2, 4) == kWhite);
    CHECK(damaged.loaded.count(PrPdfDiagnosticKind_OperandsWrong) == 1);
}

TEST_CASE("pdf draw: a non-isolated group's blend modes see its backdrop, and an isolated group's do not") {
    // Over blue, a group at half alpha multiplies red: within a non-isolated group it multiplies the blue to black, and
    // the group is half of that over the blue; within an isolated group it is red, half over the blue. Outside the
    // page's content, a blend that sees the backdrop sees the page's, which is clear, not the paper: screen keeps
    // green.
    auto page = [](PrStringView isolated) {
        String form("/Type /XObject /Subtype /Form /BBox [0 0 10 10] /Group << /S /Transparency /I ");
        form.append(isolated).append(" >> /Resources << /ExtGState << /M << /BM /Multiply >> /S << /BM /Screen >> >> >>");
        return onePage("0 0 1 rg 0 0 10 5 re f /H gs /F Do",
            "<< /ExtGState << /H << /ca 0.5 >> >> /XObject << /F 5 0 R >> >>", [&](Builder& b) {
                b.stream(5, form, "/M gs 1 0 0 rg 0 0 10 5 re f /S gs 0 1 0 rg 0 5 10 5 re f");
            });
    };
    auto near = [](uint32_t color, uint32_t expected) {
        for (uint32_t shift = 0; shift < 24; shift += 8) {
            int difference = int(color >> shift & 0xff) - int(expected >> shift & 0xff);
            if (difference < -2 || difference > 2)
                return false;
        }
        return true;
    };
    Drawn nonIsolated(page("false"));
    CHECK(near(nonIsolated.at(5, 7), 0x000080));
    CHECK(near(nonIsolated.at(5, 2), 0x80ff80));
    Drawn isolated(page("true"));
    CHECK(near(isolated.at(5, 7), 0x800080));
    CHECK(near(isolated.at(5, 2), 0x80ff80));
}

TEST_CASE("pdf text: a CMap's codespace reads codes of its lengths, which map to CIDs and to text") {
    const char* program = "/CIDInit /ProcSet findresource begin 12 dict begin begincmap\n"
        "/CIDSystemInfo << /Registry (Adobe) /Ordering (Test) /Supplement 0 >> def /WMode 1 def\n"
        "2 begincodespacerange <00> <80> <8140> <9FFC> endcodespacerange\n"
        "1 begincidrange <8140> <817E> 100 endcidrange\n"
        "1 begincidchar <41> 7 endcidchar\n"
        "1 beginnotdefrange <00> <1F> 1 endnotdefrange\n"
        "2 beginbfchar <41> <0041> <8140> <00660069> endbfchar\n"
        "2 beginbfrange <8141> <8143> <0062> <8150> <8151> [<0078> <D83DDE00>] endbfrange\n"
        "endcmap CMapName currentdict /CMap defineresource pop end end";
    PdfCMap cmap{};
    bool usedParent = false;
    REQUIRE(pdfCMapParse(prStringBytes(program), cmap, [&](PrStringView, PdfCMap&) { usedParent = true; }));
    CHECK(!usedParent);
    CHECK(cmap.vertical);
    CHECK(PrStringView{cmap.ordering} == "Test");
    const uint8_t bytes[] = {0x41, 0x81, 0x42, 0xA0, 0x41};
    uint32_t code = 0;
    CHECK(pdfCMapNextCode(cmap, bytes, 5, &code) == 1);
    CHECK(code == 0x41);
    CHECK(pdfCMapNextCode(cmap, bytes + 1, 4, &code) == 2);
    CHECK(code == 0x8142);
    // A byte that starts no range of the codespace is a code of one byte (9.7.6.3).
    CHECK(pdfCMapNextCode(cmap, bytes + 3, 2, &code) == 1);
    CHECK(pdfCMapCid(cmap, 0x8142, 2) == 102);
    CHECK(pdfCMapCid(cmap, 0x41, 1) == 7);
    CHECK(pdfCMapCid(cmap, 0x05, 1) == 1);
    CHECK(pdfCMapCid(cmap, 0x60, 1) == 0);
    uint32_t text[kPdfCMapMaxCodePoints];
    REQUIRE(pdfCMapUnicode(cmap, 0x8140, 2, text) == 2);
    CHECK(text[0] == 'f');
    CHECK(text[1] == 'i');
    // A range's text increments its last code point; an array gives each code its own, and UTF-16 pairs decode.
    REQUIRE(pdfCMapUnicode(cmap, 0x8143, 2, text) == 1);
    CHECK(text[0] == 'd');
    REQUIRE(pdfCMapUnicode(cmap, 0x8151, 2, text) == 1);
    CHECK(text[0] == 0x1F600);
    CHECK(pdfCMapUnicode(cmap, 0x8160, 2, text) == 0);
    pdfCMapReset(cmap);
}

TEST_CASE("pdf text: the encodings of Annex D name the glyphs of their codes") {
    CHECK(pdfEncodingGlyphName(PdfEncoding_Standard, 0x27) == "quoteright");
    CHECK(pdfEncodingGlyphName(PdfEncoding_WinAnsi, 0x27) == "quotesingle");
    CHECK(pdfEncodingGlyphName(PdfEncoding_WinAnsi, 0x80) == "Euro");
    CHECK(pdfEncodingGlyphName(PdfEncoding_MacRoman, 0xDB) == "currency");
    CHECK(pdfEncodingGlyphName(PdfEncoding_Symbol, 0x61) == "alpha");
    CHECK(pdfEncodingGlyphName(PdfEncoding_ZapfDingbats, 0x21) == "a1");
    CHECK(pdfEncodingGlyphName(PdfEncoding_Standard, 0x80).size == 0);
    CHECK(pdfEncodingFromName("WinAnsiEncoding") == PdfEncoding_WinAnsi);
    CHECK(pdfEncodingFromName("StandardEncoding") == PdfEncoding_Count);
}

TEST_CASE("pdf text: an embedded font's glyph is drawn at the text matrix, scaled by the font size") {
    // X at 10 points from (5, 5): x from 5 to 15, and y from 3 to 13, which are the rows from 7 to 17 down.
    Drawn d(ahemPage("BT /F 10 Tf 5 5 Td (X) Tj ET"));
    CHECK(d.at(10, 12) == kBlack);
    CHECK(d.at(6, 8) == kBlack);
    CHECK(d.at(17, 12) == kWhite);
    CHECK(d.at(10, 5) == kWhite);
    CHECK(textOf(d) == "X");
}

TEST_CASE("pdf text: character and word spacing, scaling, rise and TJ's adjustments move the glyphs") {
    // Character spacing of 2 puts the second X from 17 to 27.
    Drawn spaced(ahemPage("BT /F 10 Tf 2 Tc 5 5 Td (XX) Tj ET"));
    CHECK(spaced.at(16, 12) == kWhite);
    CHECK(spaced.at(20, 12) == kBlack);
    // Word spacing applies to the space, after which X is at 5 + 10 + 10 + 3.
    Drawn words(ahemPage("BT /F 10 Tf 3 Tw 5 5 Td ( X) Tj ET"));
    CHECK(words.at(16, 12) == kWhite);
    CHECK(words.at(27, 12) == kBlack);
    // An adjustment of -500 moves the next glyph right by half of the size.
    Drawn adjusted(ahemPage("BT /F 10 Tf 5 5 Td [(X) -500 (X)] TJ ET"));
    CHECK(adjusted.at(17, 12) == kWhite);
    CHECK(adjusted.at(25, 12) == kBlack);
    CHECK(textOf(adjusted) == "XX");
    // Horizontal scaling of 50 halves the glyph and its advance.
    Drawn scaled(ahemPage("BT /F 10 Tf 50 Tz 5 5 Td (XX) Tj ET"));
    CHECK(scaled.at(7, 12) == kBlack);
    CHECK(scaled.at(12, 12) == kBlack);
    CHECK(scaled.at(17, 12) == kWhite);
    // A rise of 5 raises the glyph from 8 to 18.
    Drawn raised(ahemPage("BT /F 10 Tf 5 Ts 5 5 Td (X) Tj ET"));
    CHECK(raised.at(10, 4) == kBlack);
    CHECK(raised.at(10, 14) == kWhite);
}

TEST_CASE("pdf text: the render mode fills, strokes, hides or clips by the glyphs") {
    CHECK(Drawn(ahemPage("BT /F 10 Tf 3 Tr 5 5 Td (X) Tj ET")).at(10, 12) == kWhite);
    // Stroked, the inside of the box is unpainted.
    Drawn stroked(ahemPage("BT /F 10 Tf 1 Tr 0 0 1 RG 5 5 Td (X) Tj ET"));
    CHECK(stroked.at(10, 12) == kWhite);
    CHECK((stroked.at(4, 12) != kWhite || stroked.at(5, 12) != kWhite));
    // The clip of mode 7 starts at ET, and holds what is painted after it in the glyph.
    Drawn clipped(ahemPage("BT /F 10 Tf 7 Tr 5 5 Td (X) Tj ET 0 0 1 rg 0 0 40 20 re f"));
    CHECK(clipped.at(10, 12) == kBlue);
    CHECK(clipped.at(30, 12) == kWhite);
    CHECK(textOf(clipped).count() == 0);
    // Mode 4 fills and clips.
    Drawn filledClip(ahemPage("BT /F 10 Tf 4 Tr 5 5 Td (X) Tj ET 1 0 0 rg 0 0 40 20 re f"));
    CHECK(filledClip.at(10, 12) == kRed);
    CHECK(filledClip.at(30, 12) == kWhite);
    // Mode 2 fills and strokes.
    Drawn both(ahemPage("BT /F 10 Tf 2 Tr 0 0 1 RG 5 5 Td (X) Tj ET"));
    CHECK(both.at(10, 12) == kBlack);
    CHECK((both.at(4, 12) != kWhite || both.at(5, 12) != kWhite));
    CHECK(both.at(2, 12) == kWhite);
    // Modes 5 and 6 stroke, or fill and stroke, and clip.
    const char* clipping[] = {
        "BT /F 10 Tf 5 Tr 5 5 Td (X) Tj ET 1 0 0 rg 0 0 40 20 re f",
        "BT /F 10 Tf 6 Tr 5 5 Td (X) Tj ET 1 0 0 rg 0 0 40 20 re f",
    };
    for (const char* content : clipping) {
        Drawn strokedClip(ahemPage(content));
        CHECK(strokedClip.at(10, 12) == kRed);
        CHECK(strokedClip.at(30, 12) == kWhite);
    }
}

TEST_CASE("pdf text: a glyph's text is the ToUnicode's, the glyph name's, or the replacement text of its sequence") {
    String withMap = onePage("BT /F 10 Tf 5 5 Td (XX) Tj ET", "<< /Font << /F 5 0 R >> >>", [](Builder& b) {
        String font("<< /Type /Font /Subtype /TrueType /BaseFont /Ahem /FirstChar 88 /LastChar 88 /Widths [1000] "
            "/FontDescriptor 6 0 R /ToUnicode 8 0 R >>");
        b.object(5, font);
        b.object(6, "<< /Type /FontDescriptor /FontName /Ahem /Flags 32 /FontBBox [0 -200 1000 800] /ItalicAngle 0 "
            "/Ascent 800 /Descent -200 /CapHeight 800 /StemV 80 /FontFile2 7 0 R >>");
        b.stream(7, "", ahem());
        b.stream(8, "", "/CIDInit /ProcSet findresource begin 12 dict begin begincmap 1 begincodespacerange <00> <FF> "
            "endcodespacerange 1 beginbfchar <58> <00660066> endbfchar endcmap end end");
    }, 40, 20);
    CHECK(textOf(Drawn(withMap)) == "ffff");
    // Replacement text stands for every glyph of its sequence, and is carried once.
    Drawn actual(ahemPage("BT /F 10 Tf 5 5 Td /Span << /ActualText (fi) >> BDC (XX) Tj EMC (X) Tj ET"));
    CHECK(textOf(actual) == "fiX");
    // In UTF-16BE.
    Drawn unicode(ahemPage("BT /F 10 Tf 5 5 Td /Span << /ActualText <FEFF00E9> >> BDC (X) Tj EMC ET"));
    CHECK(textOf(unicode) == "\xC3\xA9");
}

TEST_CASE("pdf text: a glyph without text belongs to a cluster of the text around it") {
    // Code 1 has no name in WinAnsiEncoding, so it draws the font's .notdef glyph, which has no text: wherever it is in
    // a run, its cluster is within the run's text.
    Drawn last(ahemPage("BT /F 10 Tf 5 5 Td (X\\001) Tj ET"));
    CHECK(textOf(last) == "X");
    CHECK(clustersOf(last) == "0 0");
    Drawn first(ahemPage("BT /F 10 Tf 5 5 Td (\\001X) Tj ET"));
    CHECK(textOf(first) == "X");
    CHECK(clustersOf(first) == "0 0");
    Drawn between(ahemPage("BT /F 10 Tf 5 5 Td (X\\001X) Tj ET", "", 60));
    CHECK(textOf(between) == "XX");
    CHECK(clustersOf(between) == "0 0 1");
}

TEST_CASE("pdf text: a Type 3 glyph is its procedure, which d1 makes a shape that the text's colors paint") {
    auto page = [](PrStringView content, PrStringView procedure, PrStringView resources = "") {
        return onePage(content, "<< /Font << /T 5 0 R >> /ExtGState << /H << /ca 0.5 /CA 0.5 >> >> >>", [&](Builder& b) {
            String font("<< /Type /Font /Subtype /Type3 /FontBBox [0 0 1000 1000] "
                "/FontMatrix [0.001 0 0 0.001 0 0] /CharProcs << /a 6 0 R >> "
                "/Encoding << /Type /Encoding /Differences [65 /a] >> /FirstChar 65 /LastChar 65 /Widths [1000] "
                "/Resources << ");
            font.append(resources).append(" >> >>");
            b.object(5, font);
            b.stream(6, "", procedure);
            b.stream(7, "/Type /XObject /Subtype /Image /Width 1 /Height 1 /ColorSpace /DeviceRGB "
                "/BitsPerComponent 8", literal("\x00\xff\x00"));
            b.stream(8, "/Type /XObject /Subtype /Form /BBox [0 0 1000 1000] /Group << /S /Transparency >>",
                "1 1 1 rg 0 0 500 1000 re f");
        }, 40, 20);
    };
    const char* show = "0 0 1 rg 1 0 0 RG BT /T 10 Tf 5 5 Td (A) Tj ET";
    // The glyph is the square from (5, 5) to (15, 15), which are the rows from 5 to 15 down. A shape is filled in the
    // text's fill and stroked in its stroke, whatever colors its procedure sets.
    Drawn uncolored(page(show, "1000 0 0 0 1000 1000 d1 0 1 0 rg 0 0 1000 1000 re f"));
    CHECK(uncolored.at(10, 10) == kBlue);
    CHECK(uncolored.at(20, 10) == kWhite);
    Drawn stroked(page(show, "1000 0 0 0 1000 1000 d1 0 1 0 RG 400 w 200 200 600 600 re S"));
    CHECK(stroked.at(10, 10) == kWhite);
    CHECK(stroked.at(6, 10) == kRed);
    // Nor does a shape take the alpha that its procedure sets, or draw an image other than a stencil mask.
    Drawn translucent(page("/H gs 0 0 1 rg BT /T 10 Tf 5 5 Td (A) Tj ET",
        "1000 0 0 0 1000 1000 d1 /G gs 0 0 1000 1000 re f", "/ExtGState << /G << /ca 1 >> >>"));
    CHECK(translucent.red(10, 10) >= 0x7e);
    CHECK(translucent.red(10, 10) <= 0x81);
    // A soft mask shapes it, by the colors of the mask's group.
    Drawn masked(page(show, "1000 0 0 0 1000 1000 d1 /M gs 0 0 1000 1000 re f",
        "/ExtGState << /M << /SMask << /S /Luminosity /G 8 0 R >> >> >>"));
    CHECK(masked.at(7, 10) == kBlue);
    CHECK(masked.at(13, 10) == kWhite);
    Drawn imaged(page(show,"1000 0 0 0 1000 1000 d1 1000 0 0 1000 0 0 cm /I Do", "/XObject << /I 7 0 R >>"));
    CHECK(imaged.at(10, 10) == kWhite);
    // A glyph that d0 declares paints its own colors and images, opaque whatever the text's alpha.
    Drawn colored(page(show, "1000 0 d0 1 0 0 rg 0 0 1000 1000 re f"));
    CHECK(colored.at(10, 10) == kRed);
    Drawn opaque(page("/H gs BT /T 10 Tf 5 5 Td (A) Tj ET", "1000 0 d0 1 0 0 rg 0 0 1000 1000 re f"));
    CHECK(opaque.at(10, 10) == kRed);
    Drawn image(page("/H gs BT /T 10 Tf 5 5 Td (A) Tj ET", "1000 0 d0 1000 0 0 1000 0 0 cm /I Do", "/XObject << /I 7 0 R >>"));
    CHECK(image.at(10, 10) == kGreen);
    // Mode 3 does not draw a Type 3 glyph.
    Drawn hidden(page("3 Tr BT /T 10 Tf 5 5 Td (A) Tj ET", "1000 0 0 0 1000 1000 d1 0 0 1000 1000 re f"));
    CHECK(hidden.at(10, 10) == kWhite);
}

TEST_CASE("pdf text: a composite font's CIDs select its glyphs, and W and W2 give their metrics") {
    uint16_t x = ahemGlyph('X');
    REQUIRE(x != 0);
    auto page = [&](PrStringView content, PrStringView encoding, PrStringView metrics) {
        return onePage(content, "<< /Font << /F 5 0 R >> >>", [&](Builder& b) {
            String font("<< /Type /Font /Subtype /Type0 /BaseFont /Ahem /Encoding /");
            font.append(encoding).append(" /DescendantFonts [6 0 R] >>");
            b.object(5, font);
            String cid("<< /Type /Font /Subtype /CIDFontType2 /BaseFont /Ahem /CIDToGIDMap /Identity "
                "/CIDSystemInfo << /Registry (Adobe) /Ordering (Identity) /Supplement 0 >> /FontDescriptor 7 0 R ");
            cid.append(metrics).append(" >>");
            b.object(6, cid);
            b.object(7, "<< /Type /FontDescriptor /FontName /Ahem /Flags 4 /FontBBox [0 -200 1000 800] /ItalicAngle 0 "
                "/Ascent 800 /Descent -200 /CapHeight 800 /StemV 80 /FontFile2 8 0 R >>");
            b.stream(8, "", ahem());
        }, 40, 40);
    };
    char hex[5];
    const char digits[] = "0123456789ABCDEF";
    for (uint32_t i = 0; i < 4; ++i)
        hex[i] = digits[x >> (12 - 4 * i) & 15];
    hex[4] = 0;
    String twice("BT /F 10 Tf 5 5 Td <");
    twice.append(hex).append(hex).append("> Tj ET");
    // W makes the glyph 500 wide, so the second X starts at 10 and covers the first's right half.
    String widths("/W [");
    widths.append(decimal(x)).append(" [500]]");
    Drawn horizontal(page(twice, "Identity-H", widths));
    CHECK(horizontal.at(17, 32) == kBlack);
    CHECK(horizontal.at(22, 32) == kWhite);
    // Vertically, DW2's default puts the origin 880 above the glyph's center bottom, and the second X 1000 down: x from
    // 15 to 25, the first from 24.2 down to 14.2 and the second from 14.2 down to 4.2.
    String down("BT /F 10 Tf 20 25 Td <");
    down.append(hex).append(hex).append("> Tj ET");
    Drawn vertical(page(down, "Identity-V", ""));
    CHECK(vertical.at(20, 20) == kBlack);
    CHECK(vertical.at(20, 30) == kBlack);
    CHECK(vertical.at(12, 20) == kWhite);
    CHECK(vertical.at(20, 12) == kWhite);
}

TEST_CASE("pdf text: a CJK font's text is its CIDs' in its collection, and a substitute draws that text") {
    PrFontSet* fonts = prFontSetCreate(nullptr);
    PrFontFaceDescriptor descriptor = prFontFaceDescriptorDefault();
    String path(PR_FONTS_DIR "/NotoSansJP-VF.otf");
    REQUIRE(prFontSetAddFile(fonts, systemFiles(), &descriptor, path) == 1);
    prFontSetAlias(fonts, "MS-Mincho", "Noto Sans JP");
    auto page = [](PrStringView content, PrStringView encoding, PrStringView ordering) {
        return onePage(content, "<< /Font << /F 5 0 R >> >>", [&](Builder& b) {
            String font("<< /Type /Font /Subtype /Type0 /BaseFont /MS-Mincho /Encoding /");
            font.append(encoding).append(" /DescendantFonts [6 0 R] >>");
            b.object(5, font);
            String cid("<< /Type /Font /Subtype /CIDFontType0 /BaseFont /MS-Mincho /CIDSystemInfo << /Registry (Adobe) "
                "/Ordering (");
            cid.append(ordering).append(") /Supplement 2 >> /FontDescriptor 7 0 R >>");
            b.object(6, cid);
            b.object(7, "<< /Type /FontDescriptor /FontName /MS-Mincho /Flags 4 /FontBBox [0 -120 1000 880] "
                "/ItalicAngle 0 /Ascent 880 /Descent -120 /CapHeight 700 /StemV 80 >>");
        }, 40, 20);
    };
    // Shift-JIS's codes of 亜 and あ map to Adobe-Japan1's CIDs 1125 and 843, which Adobe-Japan1-UCS2 gives the text of.
    Drawn shiftJis(page("BT /F 10 Tf 2 5 Td <889F82A0> Tj ET", "90ms-RKSJ-H", "Japan1"), fonts);
    CHECK(textOf(shiftJis) == "\xe4\xba\x9c\xe3\x81\x82");
    uint32_t dark = 0;
    for (uint32_t x = 0; x < 40; ++x) {
        for (uint32_t y = 0; y < 20; ++y)
            dark += shiftJis.red(x, y) < 0x80;
    }
    CHECK(dark != 0);
    // Identity-H is of no collection, so the CIDFont's gives the text.
    Drawn identity(page("BT /F 10 Tf 2 5 Td <0465034B> Tj ET", "Identity-H", "Japan1"), fonts);
    CHECK(textOf(identity) == "\xe4\xba\x9c\xe3\x81\x82");
    // A collection without a CMap to Unicode gives no text.
    Drawn unknown(page("BT /F 10 Tf 2 5 Td <0465034B> Tj ET", "Identity-H", "Identity"), fonts);
    CHECK(textOf(unknown) == "");
    prFontSetDestroy(fonts);
}

TEST_CASE("pdf text: a TrueType CIDFont that is not embedded reads its CIDs as glyphs of the Macintosh order") {
    PrFontSet* fonts = prFontSetCreate(nullptr);
    PrFontBundle bundle = PrFontBundle_Standard14;
    REQUIRE(prFontBundleInstall(fonts, programResources(), &bundle, 1) == prFontBundleFileCount(&bundle, 1));
    // Arial, whose CIDs are its glyph indices: 36 to 38 are A to C in the standard Macintosh order.
    Drawn drawn(onePage("BT /F 10 Tf 2 5 Td <002400250026> Tj ET", "<< /Font << /F 5 0 R >> >>", [](Builder& b) {
        b.object(5, "<< /Type /Font /Subtype /Type0 /BaseFont /Arial /Encoding /Identity-H /DescendantFonts [6 0 R] >>");
        b.object(6, "<< /Type /Font /Subtype /CIDFontType2 /BaseFont /Arial /CIDSystemInfo << /Registry (Adobe) "
            "/Ordering (Identity) /Supplement 0 >> /DW 600 >>");
    }, 40, 20), fonts);
    CHECK(textOf(drawn) == "ABC");
    uint32_t dark = 0;
    for (uint32_t x = 0; x < 40; ++x) {
        for (uint32_t y = 0; y < 20; ++y)
            dark += drawn.red(x, y) < 0x80;
    }
    CHECK(dark != 0);
    prFontSetDestroy(fonts);
}

TEST_CASE("pdf text: a TrueType CIDFont that is not embedded reads its CIDs as glyphs of the font it names") {
    PrFontSet* fonts = prFontSetCreate(nullptr);
    PrFontFaceDescriptor descriptor = prFontFaceDescriptorDefault();
    String path(PR_FONTS_DIR "/Literata.ttf");
    REQUIRE(prFontSetAddFile(fonts, systemFiles(), &descriptor, path) == 1);
    prFontSetAlias(fonts, "Calibri", "Literata");
    auto page = [](PrStringView baseFont, PrStringView cids) {
        String content("BT /F 10 Tf 2 5 Td <");
        content.append(cids).append("> Tj ET");
        String type0("<< /Type /Font /Subtype /Type0 /BaseFont /");
        type0.append(baseFont).append(" /Encoding /Identity-H /DescendantFonts [6 0 R] >>");
        String cidFont("<< /Type /Font /Subtype /CIDFontType2 /BaseFont /");
        cidFont.append(baseFont).append(" /CIDSystemInfo << /Registry (Adobe) /Ordering (Identity) /Supplement 0 >> /DW 600 >>");
        return onePage(content, "<< /Font << /F 5 0 R >> >>", [&](Builder& b) {
            b.object(5, type0);
            b.object(6, cidFont);
        }, 40, 20);
    };
    // Literata's A to C are its glyphs 1, 29 and 30; its glyph 36 is Cdotaccent, which is the Macintosh order's A. A
    // style after the comma is the font's own.
    Drawn named(page("Literata", "0001001D001E0024"), fonts);
    CHECK(textOf(named) == "ABC\xc4\x8a");
    CHECK(named.loaded.count(PrPdfDiagnosticKind_ResourceUnsupported) == 0);
    Drawn styled(page("Literata,Bold", "0001001D001E"), fonts);
    CHECK(textOf(styled) == "ABC");
    // A family that stands for the font under another name has glyph indices of its own, and the CIDs are read as the
    // Macintosh order.
    Drawn aliased(page("Calibri", "002400250026"), fonts);
    CHECK(textOf(aliased) == "ABC");
    uint32_t dark = 0;
    for (uint32_t x = 0; x < 40; ++x) {
        for (uint32_t y = 0; y < 20; ++y)
            dark += aliased.red(x, y) < 0x80;
    }
    CHECK(dark != 0);
    prFontSetDestroy(fonts);
}

TEST_CASE("pdf text: a font that is not embedded is drawn in a substitute, at the widths that the font gives") {
    PrFontSet* fonts = prFontSetCreate(nullptr);
    PrFontFaceDescriptor descriptor = prFontFaceDescriptorDefault();
    String path(PR_FONTS_DIR "/Arimo-Regular.ttf");
    REQUIRE(prFontSetAddFile(fonts, systemFiles(), &descriptor, path) == 1);
    prFontSetAlias(fonts, "Helvetica", "Arimo");
    // Helvetica's H is 722 wide; /Widths makes it 2000, and the second H starts 20 points on, the glyph centered.
    auto page = [](PrStringView entries) {
        String font("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica ");
        font.append(entries).append(" >>");
        return onePage("BT /F 10 Tf 0 5 Td (HH) Tj ET", "<< /Font << /F 5 0 R >> >>", [&](Builder& b) {
            b.object(5, font);
        }, 40, 20);
    };
    Drawn standard(page(""), fonts);
    CHECK(textOf(standard) == "HH");
    CHECK(standard.loaded.count(PrPdfDiagnosticKind_ResourceUnsupported) == 0);
    auto dark = [](const Drawn& d, uint32_t from, uint32_t to) {
        uint32_t found = 0;
        for (uint32_t x = from; x < to; ++x) {
            for (uint32_t y = 0; y < 20; ++y)
                found += d.red(x, y) < 0x80;
        }
        return found;
    };
    CHECK(dark(standard, 0, 8) != 0);
    CHECK(dark(standard, 8, 15) != 0);
    CHECK(dark(standard, 15, 40) == 0);
    Drawn wide(page("/FirstChar 72 /LastChar 72 /Widths [2000]"), fonts);
    CHECK(dark(wide, 0, 5) == 0);
    CHECK(dark(wide, 7, 13) != 0);
    CHECK(dark(wide, 15, 26) == 0);
    CHECK(dark(wide, 27, 33) != 0);
    prFontSetDestroy(fonts);
}

TEST_CASE("pdf annotation: a page's annotations give their type, rectangle, flags, text and what they lead to") {
    String file = annotated("10 0 R 11 0 R 12 0 R << /Subtype /Bogus /Rect [0 0 1 1] >> 13 0 R", [](Builder& b) {
        b.object(10, "<< /Type /Annot /Subtype /Text /Rect [18 18 2 2] /F 6 /Contents <FEFF00480069> /NM (n1) >>");
        b.object(11, "<< /Type /Annot /Subtype /Link /Rect [0 0 5 5] /Dest /here >>");
        b.object(12, "<< /Type /Annot /Subtype /Link /Rect [0 0 5 5] /A << /S /URI /URI (https://example.com/) >> >>");
        b.object(13, "<< /Type /Annot /Subtype /Link /Rect [0 0 5 5] /A << /S /Named /N /NextPage >> >>");
    }, "/Dests << /here [3 0 R /XYZ 5 null 0] >>");
    Loaded loaded(file);
    Span<const PrPdfAnnotation> a = annotationsOf(loaded);
    REQUIRE(a.count() == 5);
    CHECK(a[0].type == PrPdfAnnotationType_Text);
    CHECK(prPdfAnnotationTypeName(a[0].type) == "Text");
    CHECK(a[0].object.number == 10);
    CHECK(a[0].rect.left == 2);
    CHECK(a[0].rect.right == 18);
    CHECK(a[0].rect.top == 2);
    CHECK(a[0].rect.bottom == 18);
    CHECK(a[0].flags == (PrPdfAnnotationFlag_Hidden | PrPdfAnnotationFlag_Print));
    CHECK(a[0].contents == "Hi");
    CHECK(a[0].name == "n1");
    CHECK(a[0].action.type == PrPdfActionType_None);
    // A named destination keeps its name; a coordinate that it leaves as it is, and a zoom of zero, are NaN.
    CHECK(a[1].action.type == PrPdfActionType_GoTo);
    CHECK(a[1].action.destination.page == 0);
    CHECK(a[1].action.destination.fit == PrPdfFit_XYZ);
    CHECK(a[1].action.destination.left == 5);
    CHECK(prF32IsNan(a[1].action.destination.top));
    CHECK(prF32IsNan(a[1].action.destination.zoom));
    CHECK(a[1].action.destination.name == "here");
    CHECK(a[2].action.type == PrPdfActionType_URI);
    CHECK(a[2].action.uri == "https://example.com/");
    CHECK(a[3].type == PrPdfAnnotationType_Unknown);
    CHECK(a[3].object.number == kPrPdfObjectNone);
    CHECK(a[4].action.type == PrPdfActionType_Named);
    CHECK(a[4].action.name == "NextPage");
}

TEST_CASE("pdf annotation: a destination is explicit, or named by a name or a string, and a page by its index too") {
    String file = annotated("", [](Builder& b) {
        b.object(10, "<< /Names [(far) << /D [0 /FitR 1 2 3 4] >>] >>");
    }, "/Names << /Dests 10 0 R >>");
    Loaded loaded(file);
    PrPdfValue name = prPdfValueFromString(prStringBytes("far"));
    PrPdfDestination d{};
    REQUIRE(prPdfDocumentDestination(loaded.document, &name, &d));
    CHECK(d.page == 0);
    CHECK(d.fit == PrPdfFit_FitR);
    CHECK(d.left == 1);
    CHECK(d.bottom == 2);
    CHECK(d.right == 3);
    CHECK(d.top == 4);
    CHECK(d.name == "far");
    PrPdfValue missing = prPdfValueFromName("nowhere");
    CHECK(!prPdfDocumentDestination(loaded.document, &missing, &d));
    CHECK(d.page == kPrPdfPageNone);
}

TEST_CASE("pdf annotation: an appearance's bounding box maps onto the rectangle, in the state that AS names") {
    String file = annotated("10 0 R 11 0 R", [](Builder& b) {
        // A form whose box, the unit square, fills the rectangle, scaled.
        b.object(10, "<< /Type /Annot /Subtype /Square /Rect [2 2 8 8] /AP << /N 20 0 R >> >>");
        // A check box in its Off state, which is red; its On state is green.
        b.object(11, "<< /Type /Annot /Subtype /Widget /FT /Btn /T (box) /Rect [12 12 18 18] /AS /Off "
            "/AP << /N << /On 21 0 R /Off 20 0 R >> >> >>");
        b.stream(20, kSquareBox, filled("1 0 0 rg"));
        b.stream(21, kSquareBox, filled("0 1 0 rg"));
    });
    Drawn d(file);
    CHECK(d.at(5, 15) == kRed);
    CHECK(d.at(1, 15) == kWhite);
    CHECK(d.at(9, 15) == kWhite);
    CHECK(d.at(15, 5) == kRed);
    Span<const PrPdfAnnotation> a = annotationsOf(d.loaded);
    REQUIRE(a.count() == 2);
    CHECK(a[1].field.type == PrPdfFieldType_Button);
    CHECK(a[1].field.onState == "On");
    CHECK(!a[1].field.on);
}

TEST_CASE("pdf annotation: flags show an annotation for display or for print, or hide it, and a popup draws nothing") {
    String file = annotated("10 0 R 11 0 R 12 0 R 13 0 R", [](Builder& b) {
        b.object(10, "<< /Type /Annot /Subtype /Square /Rect [0 10 10 20] /AP << /N 20 0 R >> >>");
        b.object(11, "<< /Type /Annot /Subtype /Square /Rect [10 10 20 20] /F 36 /AP << /N 20 0 R >> >>");
        b.object(12, "<< /Type /Annot /Subtype /Square /Rect [0 0 10 10] /F 6 /AP << /N 20 0 R >> >>");
        b.object(13, "<< /Type /Annot /Subtype /Popup /Rect [10 0 20 10] /F 4 /AP << /N 20 0 R >> >>");
        b.stream(20, kSquareBox, filled("1 0 0 rg"));
    });
    // Shown: the first, not NoView or Hidden. Printed: the second, Print and NoView.
    Drawn shown(file);
    CHECK(shown.at(5, 5) == kRed);
    CHECK(shown.at(15, 5) == kWhite);
    CHECK(shown.at(5, 15) == kWhite);
    CHECK(shown.at(15, 15) == kWhite);
    Drawn printed(file, nullptr, intended(PrPdfIntent_Print));
    CHECK(printed.at(5, 5) == kWhite);
    CHECK(printed.at(15, 5) == kRed);
    CHECK(printed.at(5, 15) == kWhite);
    CHECK(printed.at(15, 15) == kWhite);
    Span<const PrPdfAnnotation> a = annotationsOf(shown.loaded);
    REQUIRE(a.count() == 4);
    CHECK(prPdfAnnotationShows(shown.loaded.document, &a[0], PrPdfIntent_Display, 1));
    CHECK(!prPdfAnnotationShows(shown.loaded.document, &a[0], PrPdfIntent_Print, 1));
    CHECK(!prPdfAnnotationShows(shown.loaded.document, &a[3], PrPdfIntent_Print, 1));
}

TEST_CASE("pdf annotation: optional content hides an annotation, by its state or its usage for the intent") {
    String file = annotated("10 0 R 11 0 R", [](Builder& b) {
        b.object(10, "<< /Type /Annot /Subtype /Square /Rect [0 0 10 20] /OC 30 0 R /AP << /N 20 0 R >> /F 4 >>");
        b.object(11, "<< /Type /Annot /Subtype /Square /Rect [10 0 20 20] /OC 31 0 R /AP << /N 20 0 R >> /F 4 >>");
        b.stream(20, kSquareBox, filled("1 0 0 rg"));
        b.object(30, "<< /Type /OCG /Name (Off) >>");
        b.object(31, "<< /Type /OCG /Name (Screen) /Usage << /Print << /PrintState /OFF >> >> >>");
    }, "/OCProperties << /OCGs [30 0 R 31 0 R] /D << /OFF [30 0 R] "
        "/AS [<< /Event /Print /OCGs [31 0 R] /Category [/Print] >>] >> >>");
    Drawn shown(file);
    CHECK(shown.at(5, 10) == kWhite);
    CHECK(shown.at(15, 10) == kRed);
    Drawn printed(file, nullptr, intended(PrPdfIntent_Print));
    CHECK(printed.at(5, 10) == kWhite);
    CHECK(printed.at(15, 10) == kWhite);
}

TEST_CASE("pdf annotation: NoZoom keeps an annotation's size as the page zooms, about its top left corner") {
    String file = annotated("10 0 R 11 0 R", [](Builder& b) {
        b.object(10, "<< /Type /Annot /Subtype /Square /Rect [0 0 10 10] /F 8 /AP << /N 20 0 R >> >>");
        b.object(11, "<< /Type /Annot /Subtype /Square /Rect [10 0 20 10] /AP << /N 20 0 R >> >>");
        b.stream(20, kSquareBox, filled("1 0 0 rg"));
    });
    // At twice the zoom, the annotation that does not zoom covers half its rectangle each way, from its top left.
    Drawn d(file, nullptr, intended(PrPdfIntent_Display, 2));
    CHECK(d.at(2, 12) == kRed);
    CHECK(d.at(7, 17) == kWhite);
    CHECK(d.at(17, 17) == kRed);
}

TEST_CASE("pdf annotation: squares, circles, lines and ink without appearances are drawn from their entries") {
    String file = annotated("10 0 R 11 0 R 12 0 R", [](Builder& b) {
        b.object(10, "<< /Type /Annot /Subtype /Square /Rect [0 10 10 20] /C [1 0 0] /IC [0 0 1] /BS << /W 2 >> >>");
        b.object(11, "<< /Type /Annot /Subtype /Ink /Rect [0 0 20 10] /InkList [[2 5 18 5]] /C [0 1 0] /BS << /W 2 >> >>");
        b.object(12, "<< /Type /Annot /Subtype /Line /Rect [10 10 20 20] /L [14 15 19 15] /LE [/Square /None] "
            "/C [0 0 0] /IC [0 0 1] /BS << /W 1 >> >>");
    });
    Drawn d(file);
    // The square's border strokes within its rectangle, around its interior's fill.
    CHECK(d.at(1, 5) == kRed);
    CHECK(d.at(5, 5) == kBlue);
    CHECK(d.at(9, 5) == kRed);
    // The ink's path, 2 wide.
    CHECK(d.at(10, 14) == kGreen);
    CHECK(d.at(10, 15) == kGreen);
    CHECK(d.at(10, 12) == kWhite);
    // The line's square ending, 6 wide about its start, filled with IC.
    CHECK(d.at(13, 3) == kBlue);
}

TEST_CASE("pdf annotation: text markup without appearances is drawn from QuadPoints, a highlight in multiply") {
    // Black under the left half of the page.
    String file = annotated("10 0 R 11 0 R 12 0 R", [](Builder& b) {
        b.object(10, "<< /Type /Annot /Subtype /Highlight /Rect [0 10 20 20] /QuadPoints [0 20 20 20 0 10 20 10] >>");
        b.object(11, "<< /Type /Annot /Subtype /Underline /Rect [0 0 10 10] /C [1 0 0] /QuadPoints [0 9 10 9 0 2.2 10 2.2] >>");
        b.object(12, "<< /Type /Annot /Subtype /StrikeOut /Rect [10 0 20 10] /C [0 0 1] /QuadPoints [10 10 20 10 10 1 20 1] >>");
    }, "", "0 g 0 10 5 10 re f");
    Drawn d(file);
    CHECK(d.at(2, 5) == kBlack);
    CHECK(d.at(15, 5) == kYellow);
    // The underline is a line 1 wide above the bottom of its quadrilateral, the strikeout one through its middle.
    CHECK(d.at(5, 16) == kRed);
    CHECK(d.at(5, 14) == kWhite);
    CHECK(d.at(15, 14) == kBlue);
    CHECK(d.at(15, 16) == kWhite);
}

TEST_CASE("pdf annotation: a form's text and choice fields show their values, made where NeedAppearances asks") {
    String file = annotated("10 0 R 11 0 R", [](Builder& b) {
        // A text field whose own appearance is green, which the made one replaces.
        b.object(10, "<< /Type /Annot /Subtype /Widget /FT /Tx /T (name) /V (WWW) /Rect [0 10 20 20] "
            "/DA (/Helv 12 Tf 0 0 1 rg) /AP << /N 20 0 R >> >>");
        // A combo box of its parent's field, whose value shows its option's text, over its background.
        b.object(11, "<< /Type /Annot /Subtype /Widget /Parent 12 0 R /T (pick) /Rect [0 0 20 10] /MK << /BG [1 0 0] >> >>");
        b.object(12, "<< /FT /Ch /Ff 131072 /T (group) /V (b) /Opt [[(a) (Apple)] [(b) (Banana)]] /Kids [11 0 R] "
            "/DA (/Helv 8 Tf 0 g) >>");
        b.stream(20, kSquareBox, filled("0 1 0 rg"));
        b.object(30, "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>");
    }, "/AcroForm << /Fields [10 0 R 12 0 R] /NeedAppearances true /DR << /Font << /Helv 30 0 R >> >> >>");
    StandardFonts standard;
    Drawn d(file, standard.fonts);
    CHECK(!shows(d, kGreen, 8));
    CHECK(shows(d, kBlue, 100));
    CHECK(d.at(18, 18) == kRed);
    Span<const PrPdfAnnotation> a = annotationsOf(d.loaded);
    REQUIRE(a.count() == 2);
    CHECK(a[0].field.type == PrPdfFieldType_Text);
    CHECK(a[0].field.value == "WWW");
    CHECK(a[1].field.type == PrPdfFieldType_Choice);
    CHECK((a[1].field.flags & PrPdfFieldFlag_Combo) != 0);
    CHECK(a[1].field.name == "group.pick");
    CHECK(a[1].field.value == "Banana");
    CHECK(a[1].field.object.number == 11);
}

TEST_CASE("pdf annotation: a widget's own appearance shows unless NeedAppearances asks for one to be made") {
    String file = annotated("10 0 R", [](Builder& b) {
        b.object(10, "<< /Type /Annot /Subtype /Widget /FT /Tx /T (name) /V (WWW) /Rect [0 0 20 20] "
            "/DA (/Helv 0 Tf 0 0 1 rg) /AP << /N 20 0 R >> >>");
        b.stream(20, kSquareBox, filled("0 1 0 rg"));
    }, "/AcroForm << /Fields [10 0 R] >>");
    Drawn d(file);
    CHECK(d.at(10, 10) == kGreen);
}

TEST_CASE("pdf annotation: free text shows its contents in its default appearance") {
    String file = annotated("10 0 R", [](Builder& b) {
        b.object(10, "<< /Type /Annot /Subtype /FreeText /Rect [0 0 20 20] /Contents (WW) /DA (/Helv 9 Tf 1 0 0 rg) >>");
    });
    StandardFonts standard;
    Drawn d(file, standard.fonts);
    CHECK(shows(d, kRed, 64));
}

TEST_CASE("pdf annotation: an annotation draws alone into a list of its own") {
    String file = annotated("10 0 R", [](Builder& b) {
        b.object(10, "<< /Type /Annot /Subtype /Square /Rect [0 0 20 20] /AP << /N 20 0 R >> >>");
        b.stream(20, kSquareBox, filled("1 0 0 rg"));
    });
    Loaded loaded(file);
    PrDrawList* list = prDrawListCreate();
    prPdfAnnotationDraw(loaded.document, 0, 0, nullptr, list);
    CHECK(prDrawListCommandCount(list) > 0);
    prDrawListRelease(list);
}
