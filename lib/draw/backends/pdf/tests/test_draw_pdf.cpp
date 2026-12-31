#include "pr/array.h"
#include "pr/ascii.h"
#include "pr/blob_ref.h"
#include "pr/color_profile.h"
#include "pr/compress.h"
#include "pr/compress_select.h"
#include "pr/count_of.h"
#include "pr/draw_commands.h"
#include "pr/draw_cpu.h"
#include "pr/draw_glyph.h"
#include "pr/draw_pdf.h"
#include "pr/draw_renderer.h"
#include "pr/float.h"
#include "pr/font.h"
#include "pr/image_select.h"
#include "pr/integer.h"
#include "pr/path.h"
#include "pr/pdf.h"
#include "pr/pdf_document.h"
#include "pr/pdf_draw.h"
#include "pr/pdf_file.h"
#include "pr/pdf_validate.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/svg_glyph.h"
#include "pr/task.h"
#include "pr/task_select.h"
#include "pr/utf8.h"

#include "tools/harness/harness_textures.h"
#include "tools/harness/test_files.h"

#include "tools/harness/test.h"

extern "C" int prTestDrawPdfCApi(void);

namespace pr_impl {

namespace {

// Returns a node of no particular role whose structure type is `type`.
PrSemanticNodeDesc structureDesc(PrSemanticStructure type) {
    PrSemanticNodeDesc desc = prSemanticNodeDescDefault(PrSemanticRole_Generic);
    desc.structure = type;
    return desc;
}

using namespace harness;
using namespace pr;

void collect(void* PR_NULLABLE context, uint32_t output, PrByteView bytes) {
    CHECK(output == 0);
    static_cast<String*>(context)->append(prStringFromBytes(bytes));
}

// Reads the decimal integer at `*at` in `text`, after any whitespace, and moves `*at` past it. Returns zero if no digit
// is there.
size_t readInteger(PrStringView text, size_t* at) {
    while (*at < text.size && prAsciiIsSpace(text.data[*at]))
        ++*at;
    uint64_t value = 0;
    if (*at < text.size)
        *at += prU64ParsePrefix(text.data + *at, text.size - *at, &value, 10);
    return size_t(value);
}

// Returns the decimal integer at `at` in `text`, as readInteger reads it.
size_t integerAt(PrStringView text, size_t at) {
    return readInteger(text, &at);
}

// Returns the syntax that lib/pdf writes for `value`.
String written(const PrPdfValue& value) {
    PrTextBuffer out{};
    prPdfValueWrite(&value, &out);
    String text(prTextBufferView(&out));
    prTextBufferReset(&out);
    return text;
}

// A document written by the PDF writer, read back by lib/pdf, which must recover from nothing, and validated.
struct Pdf {
    String bytes;
    String trailer;          // the trailer, as lib/pdf writes it

    // Each object's value as lib/pdf writes it, or a stream's dictionary, or empty for a free object, indexed by the
    // object's number.
    Array<String> bodies;

    PrCompressCodecSet* codec = nullptr;
    PrPdfDiagnostics* diagnostics = nullptr;
    PrPdfFile* file = nullptr;

    Pdf(const PrDrawPage* pages, uint32_t count, const PrSemanticTree* PR_NULLABLE structure = nullptr,
            bool compress = false, PrStringView title = {}, PrStringView language = {}, PrTaskPool* PR_NULLABLE tasks = nullptr,
            PrDrawRenderer* PR_NULLABLE rasterizer = nullptr, bool archival = false) {
        codec = prCompressCodecSetCreateDefault();
        PrDrawWriterOptions options = prDrawWriterOptionsDefault();
        options.compress = compress ? codec : nullptr;
        options.tasks = tasks;
        options.rasterizer = rasterizer != nullptr ? rasterizer : harnessRasterizer();
        options.archival = archival;
        PrDrawWriter* writer = prDrawPdfCreate(&options);
        PrDrawDocumentDesc desc{
            .write = collect,
            .context = &bytes,
            .semantics = structure,
            .title = title,
            .language = language,
        };
        prDrawWriterWrite(writer, &desc, pages, count);
        prDrawWriterDestroy(writer);
        read();
        validate();
    }

    ~Pdf() {
        prPdfFileDestroy(file);
        prPdfDiagnosticsDestroy(diagnostics);
        prCompressCodecSetDestroy(codec);
    }

    Pdf(const Pdf&) = delete;
    Pdf& operator=(const Pdf&) = delete;

    // Reads every object of the document with lib/pdf, and decodes every stream, which must add no diagnostic.
    void read() {
        CHECK(prStringStartsWith(bytes, "%PDF-2.0\n"));
        CHECK(prStringEndsWith(bytes, "%%EOF\n"));
        diagnostics = prPdfDiagnosticsCreate();
        PrPdfFileOptions options = prPdfFileOptionsDefault();
        options.diagnostics = diagnostics;
        const PrBlob* blob = prBlobCopy(prStringBytes(bytes));
        REQUIRE(prPdfFileCreate(blob, codec, &options, &file) == PrStatus_Ok);
        prBlobRelease(blob);
        trailer = written(prPdfFileTrailer(file));
        uint32_t count = prPdfFileObjects(file, nullptr, 0);
        REQUIRE(count != 0);
        Array<PrPdfReference> objects(count);
        prPdfFileObjects(file, objects.data(), count);
        bodies = Array<String>(objects[count - 1].number + 1);
        for (const PrPdfReference& reference : objects) {
            PrPdfValue value = prPdfFileObject(file, reference);
            if (value.kind != PrPdfKind_Stream) {
                bodies[reference.number] = written(value);
                continue;
            }
            bodies[reference.number] = written(value.stream->dictionary);
            PrPdfStreamData data{};
            CHECK(prPdfStreamDecode(file, &value, &data) == PrStatus_Ok);
            prBlobRelease(data.data);
        }
        for (uint32_t i = 0; i < prPdfDiagnosticCount(diagnostics); ++i) {
            PrPdfDiagnostic diagnostic = prPdfDiagnostic(diagnostics, i);
            FAIL_CHECK(format("{}: object {}: {}", prPdfDiagnosticKindName(diagnostic.kind), diagnostic.object.number,
                diagnostic.detail));
        }
    }

    // Validates the document against the Arlington PDF Model, which must find nothing.
    void validate() const {
        PrPdfValidation* validation = prPdfValidationCreate(file, nullptr);
        for (uint32_t i = 0; i < prPdfValidationFindingCount(validation); ++i) {
            PrPdfFinding finding = prPdfValidationFinding(validation, i);
            FAIL_CHECK(format("{}: object {}{} ({}) {}: {}", prPdfFindingKindName(finding.kind), finding.object.number,
                finding.path, finding.type, finding.key, finding.detail));
        }
        prPdfValidationDestroy(validation);
    }

    // Returns the body of object `object`: its value, or a stream's dictionary.
    String object(size_t object) const {
        REQUIRE(object < bodies.count());
        return bodies[uint32_t(object)];
    }

    // Returns the object that the reference after `entry` in `text` names, as "/Key N 0 R".
    size_t referenced(PrStringView text, PrStringView entry) const {
        size_t at = prStringFind(text, entry);
        REQUIRE(at != text.size);
        at += entry.size;
        while (at < text.size && (text.data[at] == ' ' || text.data[at] == '['))
            ++at;
        return integerAt(text, at);
    }

    // Returns the number of the first object whose body contains `part`, or zero.
    size_t find(PrStringView part) const {
        for (uint32_t i = 1; i < bodies.count(); ++i) {
            if (prStringContains(bodies[i], part))
                return i;
        }
        return 0;
    }

    // Returns the decoded data of the stream `object`.
    String stream(size_t object) const {
        PrPdfValue value = prPdfFileObject(file, PrPdfReference{uint32_t(object), 0});
        REQUIRE(value.kind == PrPdfKind_Stream);
        PrPdfStreamData data{};
        REQUIRE(prPdfStreamDecode(file, &value, &data) == PrStatus_Ok);
        String decoded(prStringFromBytes(prBlobBytes(data.data)));
        prBlobRelease(data.data);
        return decoded;
    }

    // Returns the content stream of the first page.
    String pageContent() const {
        size_t page = find("/Type /Page ");
        REQUIRE(page != 0);
        return stream(referenced(object(page), "/Contents"));
    }
};

bool contains(PrStringView text, PrStringView part) {
    return prStringContains(text, part);
}

// Returns true if every byte of `text` is an uppercase hexadecimal digit.
bool upperHex(PrStringView text) {
    for (char c : text) {
        if (!prAsciiIsDigit(c) && (c < 'A' || c > 'F'))
            return false;
    }
    return true;
}

// Appends the text of the glyph runs that `list` draws, and of the lists that it embeds, in order.
void appendText(const PrDrawList* list, String& out) {
    const PrDrawCommand* commands = prDrawListCommands(list);
    for (uint32_t i = 0; i < prDrawListCommandCount(list); ++i) {
        if (commands[i].kind == PrDrawCommandKind_Glyphs)
            out.append(commands[i].glyphs->text);
        else if (commands[i].kind == PrDrawCommandKind_Embed)
            appendText(commands[i].embed.list, out);
    }
}

// Returns the text of the glyph runs that lib/pdf draws for the first page of `pdf`.
String readText(const Pdf& pdf) {
    PrPdfDocument* document = nullptr;
    REQUIRE(prPdfDocumentCreate(pdf.file, nullptr, &document) == PrStatus_Ok);
    PrDrawList* list = prDrawListCreate();
    PrPdfDrawOptions options = prPdfDrawOptionsDefault();
    prPdfPageDraw(document, 0, &options, list);
    String text;
    appendText(list, text);
    prDrawListRelease(list);
    prPdfDocumentDestroy(document);
    return text;
}

const PrFont* notoSans() {
    const PrFont* font = nullptr;
    REQUIRE(prFontCreate(openFile(PR_FONTS_DIR "/NotoSans[wdth,wght].ttf"), 0, nullptr, &font) == PrStatus_Ok);
    return font;
}

// Appends the glyph runs that `list` draws, and those of the lists that it embeds, in order.
void appendRuns(const PrDrawList* list, Array<const PrFontGlyphRun*>& out) {
    const PrDrawCommand* commands = prDrawListCommands(list);
    for (uint32_t i = 0; i < prDrawListCommandCount(list); ++i) {
        if (commands[i].kind == PrDrawCommandKind_Glyphs)
            out.push(commands[i].glyphs);
        else if (commands[i].kind == PrDrawCommandKind_Embed)
            appendRuns(commands[i].embed.list, out);
    }
}

// Returns true if the glyph `glyph` of `font` shows anything: an outline, or a color glyph's paint or image.
bool showsInk(const PrFont* font, uint16_t glyph) {
    PrFontGlyphImage image{};
    if (prFontGlyphHasColor(font, glyph) || prFontGlyphImage(font, glyph, 32, &image))
        return true;
    PrPath* path = prPathCreate();
    bool outlined = prFontGlyphOutline(font, glyph, 32, prAffine2Identity(), path) && prPathVerbCount(path) != 0;
    prPathDestroy(path);
    return outlined;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the PDF writer's header compiles as C") {
    CHECK(prTestDrawPdfCApi() == 0);
}

TEST_CASE("a page's content is in px with y down, scaled to points") {
    PrDrawList* list = prDrawListCreate();
    prDrawListRect(list, PrRect{10, 10, 30, 20}, {.color = PrColor{1, 0, 0, 1}});
    PrDrawPage page{.list = list, .extent = PrVec2{200, 100}};
    Pdf pdf(&page, 1);
    String pageObject = pdf.object(pdf.find("/Type /Page "));
    CHECK(contains(pageObject, "/MediaBox [0 0 150 75]"));
    String content = pdf.pageContent();
    CHECK(prStringStartsWith(content, "0.75 0 0 -0.75 0 75 cm\n"));
    CHECK(contains(content, "1 0 0 rg\n10 10 20 10 re\nf\n"));
    String catalog = pdf.object(1);
    CHECK(contains(catalog, "/Type /Catalog /Pages 2 0 R"));
    CHECK(!contains(catalog, "/StructTreeRoot"));
    prDrawListRelease(list);
}

TEST_CASE("a page writes its bleed and trim boxes in points with y up, if they differ from its media box") {
    PrDrawList* list = prDrawListCreate();
    PrDrawPage pages[3] = {
        {.list = list, .extent = PrVec2{200, 100}, .bleed = PrRect{8, 8, 192, 92}, .trim = PrRect{16, 12, 184, 92}},
        {.list = list, .extent = PrVec2{200, 100}, .bleed = PrRect{0, 0, 200, 100}, .trim = PrRect{8, 8, 192, 92}},
        {.list = list, .extent = PrVec2{200, 100}},
    };
    Pdf pdf(pages, 3);
    // The pages' objects, in the order of the pages.
    Array<String> objects;
    for (const String& body : pdf.bodies) {
        if (contains(body, "/Type /Page /Parent"))
            objects.push(body);
    }
    REQUIRE(objects.count() == 3);
    CHECK(contains(objects[0], "/MediaBox [0 0 150 75] /BleedBox [6 6 144 69] /TrimBox [12 6 138 66]"));
    // A box that is the media box is left out, since a missing box defaults to it, and so is an empty box.
    CHECK(!contains(objects[1], "/BleedBox"));
    CHECK(contains(objects[1], "/TrimBox [6 6 144 69]"));
    CHECK(!contains(objects[2], "/BleedBox"));
    CHECK(!contains(objects[2], "/TrimBox"));
    prDrawListRelease(list);
}

TEST_CASE("streams are compressed with the writer's codec") {
    PrDrawList* list = prDrawListCreate();
    for (int i = 0; i < 20; ++i)
        prDrawListRect(list, PrRect{float(i), 0, float(i) + 1, 10}, {.color = PrColor{0, 0, 0, 1}});
    PrDrawPage page{.list = list, .extent = PrVec2{100, 100}};
    Pdf pdf(&page, 1, nullptr, true);
    size_t pageObject = pdf.find("/Type /Page ");
    String raw = pdf.object(pdf.referenced(pdf.object(pageObject), "/Contents"));
    CHECK(contains(raw, "/Filter /FlateDecode"));
    CHECK(contains(pdf.pageContent(), "19 0 1 10 re\nf\n"));
    // The objects that are not streams are compressed in object streams, which a cross-reference stream finds.
    CHECK(contains(pdf.object(1), "/Type /Catalog"));
    CHECK(!contains(pdf.bytes, "/Type /Catalog"));
    CHECK(contains(pdf.trailer, "/Root 1 0 R"));
    CHECK(contains(pdf.trailer, "/ID [<"));
    prDrawListRelease(list);
}

TEST_CASE("a writer with a pool compresses streams on its threads, and writes the same file") {
    Array<PrDrawList*> lists;
    Array<PrDrawPage> pages;
    for (int i = 0; i < 150; ++i) {
        PrDrawList* list = prDrawListCreate();
        for (int k = 0; k < 20; ++k)
            prDrawListRect(list, PrRect{float(k), float(i), float(k) + 1, 10}, {.color = PrColor{0, 0, 0, 1}});
        lists.push(list);
        pages.push(PrDrawPage{.list = list, .extent = PrVec2{100, 100}});
    }
    PrTaskPool* tasks = prTaskPoolCreate(PrTaskPoolBackend_Default, 3);
    Pdf alone(pages.data(), pages.count(), nullptr, true);
    Pdf pooled(pages.data(), pages.count(), nullptr, true, {}, {}, tasks);
    // The streams are compressed together but written in order, so the files are the same.
    CHECK(pooled.bytes == alone.bytes);
    prTaskPoolDestroy(tasks);
    for (PrDrawList* list : lists)
        prDrawListRelease(list);
}

TEST_CASE("a document has an identifier made from its content") {
    PrDrawList* list = prDrawListCreate();
    prDrawListRect(list, PrRect{0, 0, 10, 10}, {.color = PrColor{0, 0, 0, 1}});
    PrDrawPage page{.list = list, .extent = PrVec2{100, 100}};
    Pdf first(&page, 1);
    Pdf second(&page, 1);
    size_t at = prStringFind(first.trailer, "/ID [<");
    REQUIRE(at != first.trailer.count());
    String id = prStringHead(prStringFrom(first.trailer, at + 6), 32);
    CHECK(upperHex(id));
    CHECK(contains(first.trailer, format("/ID [<{}> <{}>]", id, id)));
    CHECK(first.bytes == second.bytes);
    prDrawListRect(list, PrRect{0, 0, 20, 20}, {.color = PrColor{0, 0, 0, 1}});
    Pdf third(&page, 1);
    CHECK(!contains(third.trailer, id));
    prDrawListRelease(list);
}

TEST_CASE("an archival document is PDF/A-4: sRGB is its output intent, its metadata claims it, its images are as given") {
    PrDrawList* list = prDrawListCreate();
    PrDrawShadow shadow{.shape = {.rect = PrRect{4, 4, 12, 12}}, .sigma = 2};
    prDrawListDropShadow(list, &shadow, {.color = PrColor{0, 0, 0, 1}});
    PrDrawPage page{.list = list, .extent = PrVec2{16, 16}};
    {
        Pdf pdf(&page, 1, nullptr, true, "Doc", "en", nullptr, nullptr, true);
        String catalog = pdf.object(1);
        size_t intent = pdf.referenced(catalog, "/OutputIntents");
        String intentObject = pdf.object(intent);
        CHECK(contains(intentObject, "/Type /OutputIntent /S /GTS_PDFA1 /OutputConditionIdentifier (sRGB)"));
        // The profile is lib/color's of sRGB, which reads back as sRGB.
        size_t profile = pdf.referenced(intentObject, "/DestOutputProfile");
        CHECK(contains(pdf.object(profile), "/N 3"));
        String bytes = pdf.stream(profile);
        PrColorProfile* read = nullptr;
        REQUIRE(prColorProfileCreate(prStringBytes(bytes), &read) == PrStatus_Ok);
        CHECK(prColorProfileNamedSpace(read) == PrColorSpace_Srgb);
        prColorProfileDestroy(read);
        String metadata = pdf.stream(pdf.referenced(catalog, "/Metadata"));
        CHECK(contains(metadata, "<pdfaid:part>4</pdfaid:part>\n<pdfaid:rev>2020</pdfaid:rev>"));
        CHECK(!contains(metadata, "pdfaid:conformance"));
        // A reader decides how to scale an image up.
        size_t image = pdf.find("/Subtype /Image /ColorSpace /DeviceRGB");
        REQUIRE(image != 0);
        CHECK(!contains(pdf.object(image), "/Interpolate"));
    }
    // A document that is not archival claims nothing of PDF/A.
    Pdf pdf(&page, 1);
    CHECK(!contains(pdf.object(1), "/OutputIntents"));
    CHECK(!contains(pdf.stream(pdf.referenced(pdf.object(1), "/Metadata")), "pdfaid:part"));
    CHECK(contains(pdf.object(pdf.find("/Subtype /Image /ColorSpace /DeviceRGB")), "/Interpolate true"));
    prDrawListRelease(list);
}

TEST_CASE("groups are transparency groups and alpha is a graphics state") {
    PrDrawList* list = prDrawListCreate();
    PrDrawGroup group = prDrawGroupDefault();
    group.opacity = 0.5f;
    group.blendMode = PrDrawBlendMode_Multiply;
    prDrawListPushGroup(list, &group);
    prDrawListRect(list, PrRect{0, 0, 10, 10}, {.color = PrColor{0, 0, 1, 0.25f}});
    prDrawListPopGroup(list);
    PrDrawPage page{.list = list, .extent = PrVec2{20, 20}};
    Pdf pdf(&page, 1);
    size_t form = pdf.find("/Subtype /Form");
    REQUIRE(form != 0);
    CHECK(contains(pdf.object(form), "/Group << /S /Transparency >>"));
    CHECK(contains(pdf.stream(form), "/G0 gs"));
    CHECK(contains(pdf.object(pdf.find("/Type /ExtGState /ca 0.25")), "/CA 1"));
    CHECK(pdf.find("/Type /ExtGState /ca 0.5 /CA 0.5 /BM /Multiply") != 0);
    CHECK(contains(pdf.pageContent(), "/X0 Do"));
    prDrawListRelease(list);
}

TEST_CASE("gradients are shading patterns") {
    PrDrawList* list = prDrawListCreate();
    PrDrawColorStop stops[2] = {
        {.offset = 0, .color = PrColor{1, 0, 0, 1}},
        {.offset = 1, .color = PrColor{0, 0, 1, 1}},
    };
    PrDrawBrush brush = prDrawBrushRadial(PrVec2{5, 5}, 0, PrVec2{10, 10}, 10, stops, 2);
    prDrawListRect(list, PrRect{0, 0, 20, 20}, {.brush = &brush});
    PrDrawPage page{.list = list, .extent = PrVec2{20, 20}};
    Pdf pdf(&page, 1);
    size_t pattern = pdf.find("/PatternType 2");
    REQUIRE(pattern != 0);
    String body = pdf.object(pattern);
    CHECK(contains(body, "/ShadingType 3 /Coords [5 5 0 10 10 10]"));
    CHECK(contains(body, "/C0 [1 0 0] /C1 [0 0 1]"));
    CHECK(contains(body, "/Extend [true true]"));
    CHECK(contains(pdf.pageContent(), "/Pattern cs\n/P0 scn\n"));
    prDrawListRelease(list);
}

TEST_CASE("what PDF cannot draw is rasterized into an image with a soft mask") {
    PrDrawList* list = prDrawListCreate();
    PrDrawShadow shadow{.shape = {.rect = PrRect{4, 4, 12, 12}}, .sigma = 2};
    prDrawListDropShadow(list, &shadow, {.color = PrColor{0, 0, 0, 1}});
    PrDrawPage page{.list = list, .extent = PrVec2{16, 16}};
    Pdf pdf(&page, 1);
    size_t image = pdf.find("/Subtype /Image /ColorSpace /DeviceRGB");
    REQUIRE(image != 0);
    size_t mask = pdf.referenced(pdf.object(image), "/SMask");
    CHECK(contains(pdf.object(mask), "/ColorSpace /DeviceGray"));
    CHECK(contains(pdf.pageContent(), "/I0 Do"));
    prDrawListRelease(list);
}

TEST_CASE("a page writes its rasterizer's textures as images, among the images of what it rasterizes again and again") {
    const uint8_t texels[8] = {255, 0, 0, 255, 0, 0, 255, 255};
    const PrTextureSource* image =
        prTextureSourceCreateCopy(PrPixelView{texels, 8, {2, 1}}, PrPixelFormat_Rgba8, PrTextureAlpha_Straight);
    PrDrawList* list = prDrawListCreate();
    // The texture is on the memory device that the rasterizer renders on, whose texels the writer reads in place.
    PrDrawBrush brush = prDrawBrushImage(harnessMemoryImage(image, PrRect{0, 0, 2, 1}), PrRect{0, 0, 8, 4},
        PrDrawSampling_Nearest);
    prDrawListRect(list, PrRect{0, 0, 8, 4}, {.brush = &brush});
    prTextureSourceRelease(image);
    // Each shadow is rasterized on its own, into the walk's scratch pixels.
    PrDrawShadow first{.shape = {.rect = PrRect{4, 8, 12, 16}}, .sigma = 2};
    PrDrawShadow second{.shape = {.rect = PrRect{20, 8, 28, 16}}, .sigma = 2};
    prDrawListDropShadow(list, &first, {.color = PrColor{0, 0, 0, 1}});
    prDrawListDropShadow(list, &second, {.color = PrColor{0, 0, 0, 1}});
    PrDrawPage page{.list = list, .extent = PrVec2{32, 24}};
    Pdf pdf(&page, 1);
    String content = pdf.pageContent();
    CHECK(contains(content, "/I0 Do"));
    CHECK(contains(content, "/I1 Do"));
    CHECK(contains(content, "/I2 Do"));
    // The texture's image is its 2 by 1 texels, as they are, with no soft mask.
    size_t texture = pdf.find("/Width 2 /Height 1");
    REQUIRE(texture != 0);
    CHECK_FALSE(contains(pdf.object(texture), "/SMask"));
    prDrawListRelease(list);
}

TEST_CASE("text is a subset font that maps back to the run's characters") {
    const PrFont* font = notoSans();
    uint16_t h = prFontCodePointGlyph(font, 'H');
    uint16_t i = prFontCodePointGlyph(font, 'i');
    PrFontGlyph glyphs[2] = {{h, PrVec2{0, 0}}, {i, PrVec2{12, 0}}};
    uint32_t clusters[2] = {0, 1};
    PrFontGlyphRun run{.font = font, .size = 20, .glyphs = glyphs, .glyphCount = 2, .text = "Hi", .clusters = clusters};
    PrDrawList* list = prDrawListCreate();
    prDrawListGlyphs(list, &run, PrVec2{4, 30}, {.color = PrColor{0, 0, 0, 1}});
    PrDrawPage page{.list = list, .extent = PrVec2{60, 40}};
    Pdf pdf(&page, 1, nullptr, true);
    size_t type0 = pdf.find("/Subtype /Type0");
    REQUIRE(type0 != 0);
    String fontObject = pdf.object(type0);
    CHECK(contains(fontObject, "/Encoding /Identity-H"));
    String cid = pdf.object(pdf.referenced(fontObject, "/DescendantFonts"));
    CHECK(contains(cid, "/Subtype /CIDFontType2"));
    CHECK(contains(cid, "/CIDToGIDMap /Identity"));
    // The font is named by its PostScript name, after the subset's tag.
    CHECK(contains(cid, "/BaseFont /AAAAAA+NotoSans-Regular"));
    String descriptor = pdf.object(pdf.referenced(cid, "/FontDescriptor"));
    size_t file = pdf.referenced(descriptor, "/FontFile2");
    String subset = pdf.stream(file);
    CHECK(subset.count() < prFontData(font).size / 4);
    const PrFont* reopened = nullptr;
    CHECK(prFontCreate(BlobRef::adopt(prBlobCopy(prStringBytes(subset))), 0, nullptr, &reopened) == PrStatus_Ok);
    prFontRelease(reopened);
    String toUnicode = pdf.stream(pdf.referenced(fontObject, "/ToUnicode"));
    CHECK(contains(toUnicode, format("<{:04X}> <0048>", h)));
    CHECK(contains(toUnicode, format("<{:04X}> <0069>", i)));
    // The run is one text object at the run's size, whose TJ array moves `i` back from where the width of `h` leaves
    // it, in thousandths of an em.
    String content = pdf.pageContent();
    CHECK(contains(content, "BT\n/F0 20 Tf\n1 0 0 -1 4 30 Tm\n"));
    long back = long(prF32Round(prFontGlyphAdvance(font, h, 0) * 1000 - 12.0f / 20 * 1000));
    CHECK(contains(content, format("[<{:04X}>{}<{:04X}>]TJ\nET\n", h, back, i)));
    CHECK(!contains(content, "/ActualText"));
    prDrawListRelease(list);
    prFontRelease(font);
}

TEST_CASE("runs of text share a text object, which starts each line by Td") {
    const PrFont* font = notoSans();
    uint16_t a = prFontCodePointGlyph(font, 'a');
    float width = prFontGlyphAdvance(font, a, 0) * 10;
    // Two glyphs where the font's width places them, and a third raised off the line, as a superscript is.
    PrFontGlyph glyphs[3] = {{a, PrVec2{0, 0}}, {a, PrVec2{width, 0}}, {a, PrVec2{2 * width, -4}}};
    PrFontGlyphRun run{.font = font, .size = 10, .glyphs = glyphs, .glyphCount = 3};
    PrDrawList* list = prDrawListCreate();
    prDrawListGlyphs(list, &run, PrVec2{5, 20}, {.color = PrColor{0, 0, 0, 1}});
    run.glyphCount = 1;
    prDrawListGlyphs(list, &run, PrVec2{5, 34}, {.color = PrColor{0, 0, 0, 1}});
    PrDrawPage page{.list = list, .extent = PrVec2{60, 60}};
    Pdf pdf(&page, 1);
    String content = pdf.pageContent();
    CHECK(contains(content, format("0 0 0 rg\nBT\n/F0 10 Tf\n1 0 0 -1 5 20 Tm\n[<{:04X}{:04X}>]TJ\n", a, a)));
    // The raised glyph and the next run each start a line, and the font and the color are not selected again.
    PrStringView after = prStringFrom(content, prStringFind(content, "]TJ\n") + 4);
    CHECK(contains(after, " 4 Td\n["));
    CHECK(contains(after, " -18 Td\n["));
    CHECK(!contains(after, "Tf"));
    CHECK(!contains(after, "rg"));
    CHECK(prStringFind(content, "ET\n") == prStringFindLast(content, "ET\n"));
    prDrawListRelease(list);
    prFontRelease(font);
}

TEST_CASE("lib/pdf reads the text of the runs back from the glyphs that their fonts embed") {
    const PrFont* font = notoSans();
    auto glyph = [&](uint32_t codePoint) { return prFontCodePointGlyph(font, codePoint); };
    // "Hello" set glyph by glyph, then a ligature that stands for two characters, then a cluster of two glyphs.
    PrFontGlyph hello[5] = {
        {glyph('H'), PrVec2{0, 0}}, {glyph('e'), PrVec2{14, 0}}, {glyph('l'), PrVec2{25, 0}},
        {glyph('l'), PrVec2{30, 0}}, {glyph('o'), PrVec2{35, 0}},
    };
    uint32_t helloClusters[5] = {0, 1, 2, 3, 4};
    PrFontGlyphRun run{
        .font = font,
        .size = 20,
        .glyphs = hello,
        .glyphCount = 5,
        .text = "Hello",
        .clusters = helloClusters,
    };
    PrDrawList* list = prDrawListCreate();
    prDrawListGlyphs(list, &run, PrVec2{4, 30}, {.color = PrColor{0, 0, 0, 1}});
    PrFontGlyph ligature[1] = {{glyph('f'), PrVec2{0, 0}}};
    uint32_t ligatureClusters[1] = {0};
    run = PrFontGlyphRun{
        .font = font,
        .size = 20,
        .glyphs = ligature,
        .glyphCount = 1,
        .text = "fi",
        .clusters = ligatureClusters,
    };
    prDrawListGlyphs(list, &run, PrVec2{4, 60}, {.color = PrColor{0, 0, 0, 1}});
    PrDrawPage page{.list = list, .extent = PrVec2{100, 80}};
    Pdf pdf(&page, 1, nullptr, true);
    CHECK(readText(pdf) == "Hellofi");
    prDrawListRelease(list);
    prFontRelease(font);
}

TEST_CASE("a run whose glyphs do not map back to its text carries it as replacement text") {
    const PrFont* font = notoSans();
    uint16_t f = prFontCodePointGlyph(font, 'f');
    // One glyph shaped from two characters, as a ligature is.
    PrFontGlyph glyphs[1] = {{f, PrVec2{0, 0}}};
    uint32_t clusters[1] = {0};
    PrFontGlyphRun run{.font = font, .size = 20, .glyphs = glyphs, .glyphCount = 1, .text = "fi", .clusters = clusters};
    PrDrawList* list = prDrawListCreate();
    prDrawListGlyphs(list, &run, PrVec2{4, 30}, {.color = PrColor{0, 0, 0, 1}});
    // A second run shows the same glyph as the one character it is.
    run.text = "f";
    prDrawListGlyphs(list, &run, PrVec2{30, 30}, {.color = PrColor{0, 0, 0, 1}});
    PrDrawPage page{.list = list, .extent = PrVec2{60, 40}};
    Pdf pdf(&page, 1);
    String content = pdf.pageContent();
    CHECK(!contains(content, "/Span<</ActualText(fi)>>BDC"));
    CHECK(contains(content, "/Span<</ActualText(f)>>BDC"));
    prDrawListRelease(list);
    prFontRelease(font);
}

TEST_CASE("a character that no font has is the outline of .notdef, which no text refers to, and its run reads back whole") {
    const PrFont* font = notoSans();
    uint16_t h = prFontCodePointGlyph(font, 'H');
    uint16_t i = prFontCodePointGlyph(font, 'i');
    PrFontGlyph glyphs[3] = {{h, PrVec2{0, 0}}, {0, PrVec2{15, 0}}, {i, PrVec2{27, 0}}};
    uint32_t clusters[3] = {0, 1, 3};
    PrFontGlyphRun run{
        .font = font,
        .size = 20,
        .glyphs = glyphs,
        .glyphCount = 3,
        .text = "H\xC2\x9Di",
        .clusters = clusters,
    };
    PrDrawPaint black{.color = PrColor{0, 0, 0, 1}};
    PrDrawPaint stroked = black;
    PrDrawStroke stroke = prDrawStrokeDefault();
    stroked.stroke = &stroke;
    // The run filled and stroked, among glyphs that the font has, and a run of nothing else, on a page of its own.
    PrDrawList* lists[3] = {prDrawListCreate(), prDrawListCreate(), prDrawListCreate()};
    prDrawListGlyphs(lists[0], &run, PrVec2{4, 30}, black);
    prDrawListGlyphs(lists[1], &run, PrVec2{4, 30}, stroked);
    run.glyphs = &glyphs[1];
    run.glyphCount = 1;
    run.text = "\xC2\x9D";
    run.clusters = clusters;
    prDrawListGlyphs(lists[2], &run, PrVec2{4, 30}, black);
    const PrStringView paints[3] = {"\nf\n", "\nS\n", "\nf\n"};
    for (uint32_t k = 0; k < 3; ++k) {
        CAPTURE(k);
        PrDrawPage page{.list = lists[k], .extent = PrVec2{60, 40}};
        Pdf pdf(&page, 1);
        String content = pdf.pageContent();
        CHECK(!contains(content, "0000"));
        CHECK(contains(content, format("<{:04X}>", h)) == (k != 2));
        CHECK(contains(content, format("<{:04X}>", i)) == (k != 2));
        // The outline is a path after the text object, within the span that carries the run's text.
        size_t span = prStringFind(content, "/Span<</ActualText");
        size_t path = prStringFind(content, paints[k]);
        REQUIRE(path < content.count());
        CHECK(span < path);
        CHECK(prStringFind(prStringSlice(content, path, content.count()), "EMC") < content.count() - path);
        // lib/pdf reads the text of the glyphs that a page shows, and the last page shows none.
        if (k != 2)
            CHECK(readText(pdf) == "H\xC2\x9Di");
        CHECK((pdf.find("/Subtype /Type0") != 0) == (k != 2));
        prDrawListRelease(lists[k]);
    }
    prFontRelease(font);
}

TEST_CASE("a tagged document joins its marks to its structure") {
    PrDrawList* list = prDrawListCreate();
    prDrawListRect(list, PrRect{0, 0, 100, 100}, {.color = PrColor{0.5f, 0.5f, 0.5f, 1}});
    prDrawListPushMark(list, 101);
    prDrawListRect(list, PrRect{10, 10, 90, 20}, {.color = PrColor{0, 0, 0, 1}});
    prDrawListPopMark(list);
    prDrawListPushMark(list, 102);
    prDrawListRect(list, PrRect{10, 30, 50, 40}, {.color = PrColor{0, 0, 0, 1}});
    prDrawListPopMark(list);
    prDrawListPushMark(list, 999);
    prDrawListRect(list, PrRect{10, 50, 50, 60}, {.color = PrColor{0, 0, 0, 1}});
    prDrawListPopMark(list);
    PrDrawPage page{.list = list, .extent = PrVec2{100, 100}};
    PrSemanticTree* structure = prSemanticTreeCreate(nullptr);
    PrSemanticNodeDesc heading = structureDesc(PrSemanticStructure_Hn);
    heading.level = 1;
    heading.title = "Title";
    PrSemanticNode h1 = prSemanticTreeAppendNode(structure, kPrSemanticRoot, &heading);
    prSemanticTreeAppendKey(structure, h1, 101, {}, 0, PrRect{});
    PrSemanticNodeDesc paragraph = structureDesc(PrSemanticStructure_P);
    PrSemanticNode p = prSemanticTreeAppendNode(structure, kPrSemanticRoot, &paragraph);
    PrSemanticNodeDesc link = structureDesc(PrSemanticStructure_Link);
    link.uri = "https://example.com/";
    PrSemanticNode a = prSemanticTreeAppendNode(structure, p, &link);
    prSemanticTreeAppendKey(structure, a, 102, {}, 0, PrRect{});
    Pdf pdf(&page, 1, structure, false, "Doc", "en");
    String content = pdf.pageContent();
    // The background and the mark that no node names are artifacts.
    CHECK(contains(content, "/Artifact BMC\n0.5 0.5 0.5 rg"));
    CHECK(contains(content, "/H1<</MCID 0>>BDC\n"));
    CHECK(contains(content, "/Link<</MCID 1>>BDC\n"));
    CHECK(!contains(content, "/MCID 2"));
    String catalog = pdf.object(1);
    CHECK(contains(catalog, "/Lang (en)"));
    CHECK(contains(catalog, "/MarkInfo << /Marked true >>"));
    CHECK(contains(catalog, "/ViewerPreferences << /DisplayDocTitle true >>"));
    // The metadata gives the title and claims PDF/UA-2, as an XMP packet that is not compressed.
    size_t metadataObject = pdf.referenced(catalog, "/Metadata");
    CHECK(contains(pdf.object(metadataObject), "/Type /Metadata /Subtype /XML"));
    CHECK(!contains(pdf.object(metadataObject), "/Filter"));
    String metadata = pdf.stream(metadataObject);
    CHECK(contains(metadata, "<dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">Doc</rdf:li></rdf:Alt></dc:title>"));
    CHECK(contains(metadata, "<pdfuaid:part>2</pdfuaid:part>"));
    String root = pdf.object(pdf.referenced(catalog, "/StructTreeRoot"));
    CHECK(contains(root, "/ParentTree << /Nums [0 ["));
    String document = pdf.object(pdf.referenced(root, "/K"));
    CHECK(contains(document, "/S /Document"));
    String h1Element = pdf.object(pdf.find("/S /H1"));
    CHECK(contains(h1Element, "/K [0]"));
    CHECK(contains(h1Element, "/T (Title)"));
    String linkElement = pdf.object(pdf.find("/S /Link"));
    CHECK(contains(linkElement, "/Type /OBJR"));
    size_t annotation = pdf.find("/Subtype /Link");
    REQUIRE(annotation != 0);
    String annotationObject = pdf.object(annotation);
    CHECK(contains(annotationObject, "/URI (https://example.com/)"));
    CHECK(contains(annotationObject, "/Rect ["));
    CHECK(contains(annotationObject, "/StructParent 1"));
    String pageObject = pdf.object(pdf.find("/Type /Page "));
    CHECK(contains(pageObject, "/Annots ["));
    CHECK(contains(pageObject, "/StructParents 0"));
    CHECK(contains(pageObject, "/Tabs /S"));
    String outline = pdf.object(pdf.referenced(catalog, "/Outlines"));
    CHECK(contains(outline, "/Count 1"));
    CHECK(pdf.find("/Title (Title) /Parent") != 0);
    prSemanticTreeDestroy(structure);
    prDrawListRelease(list);
}

TEST_CASE("a table's summary and its cells' headers are attributes, and headings keep levels past six") {
    PrDrawList* first = prDrawListCreate();
    PrDrawList* second = prDrawListCreate();
    for (uint64_t key = 1; key <= 4; ++key) {
        prDrawListPushMark(first, key);
        prDrawListRect(first, PrRect{0, float(key) * 10, 10, float(key) * 10 + 5}, {.color = PrColor{0, 0, 0, 1}});
        prDrawListPopMark(first);
    }
    prDrawListPushMark(second, 5);
    prDrawListRect(second, PrRect{0, 0, 10, 10}, {.color = PrColor{0, 0, 0, 1}});
    prDrawListPopMark(second);
    PrDrawPage pages[2] = {{.list = first, .extent = PrVec2{100, 100}}, {.list = second, .extent = PrVec2{100, 100}}};
    PrSemanticTree* structure = prSemanticTreeCreate(nullptr);
    PrSemanticNodeDesc heading = structureDesc(PrSemanticStructure_Hn);
    heading.level = 9;
    PrSemanticNode h9 = prSemanticTreeAppendNode(structure, kPrSemanticRoot, &heading);
    prSemanticTreeAppendKey(structure, h9, 1, {}, 0, PrRect{});
    PrSemanticNodeDesc table = structureDesc(PrSemanticStructure_Table);
    table.description = "Sales";
    PrSemanticNode t = prSemanticTreeAppendNode(structure, kPrSemanticRoot, &table);
    PrSemanticNodeDesc row = structureDesc(PrSemanticStructure_TR);
    PrSemanticNode tr = prSemanticTreeAppendNode(structure, t, &row);
    PrSemanticNodeDesc header = structureDesc(PrSemanticStructure_TH);
    header.headerScope = PrSemanticScope_Column;
    PrSemanticNode th = prSemanticTreeAppendNode(structure, tr, &header);
    prSemanticTreeAppendKey(structure, th, 2, {}, 0, PrRect{});
    PrSemanticNodeDesc cell = structureDesc(PrSemanticStructure_TD);
    PrSemanticNode td = prSemanticTreeAppendNode(structure, tr, &cell);
    prSemanticTreeAppendKey(structure, td, 3, {}, 0, PrRect{});
    prSemanticTreeNodeSetHeaders(structure, td, &th, 1);
    // A link to a point of the second page.
    PrSemanticNodeDesc link = structureDesc(PrSemanticStructure_Link);
    link.destination.page = 2;
    link.destination.point = PrVec2{kPrF32Nan, 25};
    PrSemanticNode a = prSemanticTreeAppendNode(structure, kPrSemanticRoot, &link);
    prSemanticTreeAppendKey(structure, a, 4, {}, 0, PrRect{});
    PrSemanticNodeDesc paragraph = structureDesc(PrSemanticStructure_P);
    PrSemanticNode p = prSemanticTreeAppendNode(structure, kPrSemanticRoot, &paragraph);
    prSemanticTreeAppendKey(structure, p, 5, {}, 0, PrRect{});
    Pdf pdf(pages, 2, structure);
    CHECK(pdf.find("/S /H9") != 0);
    CHECK(contains(pdf.object(pdf.find("/S /Table")), "/A << /O /Table /Summary (Sales) >>"));
    String th1 = pdf.object(pdf.find("/S /TH"));
    CHECK(contains(th1, "/ID (h0000000004)"));
    CHECK(contains(pdf.object(pdf.find("/S /TD")), "/Headers [(h0000000004)]"));
    String root = pdf.object(pdf.find("/Type /StructTreeRoot"));
    CHECK(contains(root, "/IDTree << /Names [(h0000000004) "));
    // The page's top is 75 pt above the point, which is 25 px down.
    String annotation = pdf.object(pdf.find("/Subtype /Link"));
    CHECK(contains(annotation, " /XYZ null 56.25 null]"));
    prSemanticTreeDestroy(structure);
    prDrawListRelease(first);
    prDrawListRelease(second);
}

TEST_CASE("a list's content that no item holds is an item's body, and a quotation that holds a list is a block") {
    PrDrawList* list = prDrawListCreate();
    for (uint64_t key = 1; key <= 3; ++key) {
        prDrawListPushMark(list, key);
        prDrawListRect(list, PrRect{0, float(key) * 10, 10, float(key) * 10 + 5}, {.color = PrColor{0, 0, 0, 1}});
        prDrawListPopMark(list);
    }
    PrDrawPage page{.list = list, .extent = PrVec2{100, 100}};
    PrSemanticTree* structure = prSemanticTreeCreate(nullptr);
    auto append = [&](PrSemanticNode parent, PrSemanticStructure type) {
        PrSemanticNodeDesc desc = structureDesc(type);
        return prSemanticTreeAppendNode(structure, parent, &desc);
    };
    PrSemanticNode loose = append(kPrSemanticRoot, PrSemanticStructure_L);
    prSemanticTreeAppendKey(structure, loose, 1, {}, 0, PrRect{});
    prSemanticTreeAppendKey(structure, append(append(loose, PrSemanticStructure_LI), PrSemanticStructure_LBody), 2, {},
        0, PrRect{});
    PrSemanticNode quote = append(kPrSemanticRoot, PrSemanticStructure_Quote);
    PrSemanticNode quoted = append(append(quote, PrSemanticStructure_L), PrSemanticStructure_LI);
    prSemanticTreeAppendKey(structure, append(quoted, PrSemanticStructure_LBody), 3, {}, 0, PrRect{});
    {
        Pdf pdf(&page, 1, structure, false, "Doc", "en");
        // The loose content's body is in an item of the list, which holds no content of its own.
        size_t body = pdf.find("/MCID 0");
        REQUIRE(body != 0);
        String held = pdf.object(body);
        CHECK(contains(held, "/S /LBody"));
        String item = pdf.object(pdf.referenced(held, "/P"));
        CHECK(contains(item, "/S /LI"));
        String owner = pdf.object(pdf.referenced(item, "/P"));
        CHECK(contains(owner, "/S /L "));
        CHECK(!contains(owner, "/K [0"));
        CHECK(pdf.find("/S /BlockQuote") != 0);
        CHECK(pdf.find("/S /Quote") == 0);
    }
    prSemanticTreeDestroy(structure);
    prDrawListRelease(list);
}

TEST_CASE("tagged output takes the forms that PDF/UA-2 requires, and claims it if its content gives what it needs") {
    PrDrawList* list = prDrawListCreate();
    for (uint64_t key = 1; key <= 9; ++key) {
        prDrawListPushMark(list, key);
        prDrawListRect(list, PrRect{0, float(key) * 10, 10, float(key) * 10 + 5}, {.color = PrColor{0, 0, 0, 1}});
        prDrawListPopMark(list);
    }
    PrDrawPage page{.list = list, .extent = PrVec2{100, 100}};
    PrSemanticTree* structure = prSemanticTreeCreate(nullptr);
    auto append = [&](PrSemanticNode parent, PrSemanticStructure type, uint64_t key = 0) {
        PrSemanticNodeDesc desc = structureDesc(type);
        PrSemanticNode node = prSemanticTreeAppendNode(structure, parent, &desc);
        if (key != 0)
            prSemanticTreeAppendKey(structure, node, key, {}, 0, PrRect{});
        return node;
    };
    // A table whose first row's cell spans two columns, and whose second row has one cell, which its row's end pads.
    PrSemanticNode table = append(kPrSemanticRoot, PrSemanticStructure_Table);
    PrSemanticNode row = append(table, PrSemanticStructure_TR);
    PrSemanticNodeDesc wide = structureDesc(PrSemanticStructure_TD);
    wide.columnSpan = 2;
    wide.rowSpan = 5;
    prSemanticTreeAppendKey(structure, prSemanticTreeAppendNode(structure, row, &wide), 1, {}, 0, PrRect{});
    append(append(table, PrSemanticStructure_TR), PrSemanticStructure_TD, 2);
    // A description list, whose terms are labels.
    PrSemanticNode list1 = append(kPrSemanticRoot, PrSemanticStructure_L);
    PrSemanticNodeDesc term = structureDesc(PrSemanticStructure_LI);
    term.role = PrSemanticRole_Term;
    PrSemanticNode item = prSemanticTreeAppendNode(structure, list1, &term);
    append(item, PrSemanticStructure_Lbl, 3);
    // A checked checkbox whose label is within it, which its field's element holds.
    PrSemanticNodeDesc checkbox = structureDesc(PrSemanticStructure_Form);
    checkbox.role = PrSemanticRole_Checkbox;
    checkbox.states = PrSemanticStateFlag_Checkable | PrSemanticStateFlag_Checked;
    checkbox.name = "Agree";
    PrSemanticNode field = prSemanticTreeAppendNode(structure, kPrSemanticRoot, &checkbox);
    prSemanticTreeAppendKey(structure, field, 4, {}, 0, PrRect{});
    append(field, PrSemanticStructure_P, 5);
    // A heading without a level, a note, and a link to the heading.
    append(kPrSemanticRoot, PrSemanticStructure_H, 6);
    append(kPrSemanticRoot, PrSemanticStructure_Note, 7);
    PrSemanticNodeDesc link = structureDesc(PrSemanticStructure_Link);
    link.destination.key = 6;
    PrSemanticNode a = prSemanticTreeAppendNode(structure, kPrSemanticRoot, &link);
    prSemanticTreeAppendKey(structure, a, 8, {}, 0, PrRect{});
    {
        Pdf pdf(&page, 1, structure, false, "Doc", "en");
        // The wide cell's rows end with the table's, so the second row's cell is in the third column, and the first row
        // ends with an empty cell.
        String wideCell = pdf.object(pdf.find("/K [0]"));
        CHECK(contains(wideCell, "/A << /O /Table /RowSpan 2 /ColSpan 2 >>"));
        size_t padding = 0;
        for (uint32_t i = 1; i < pdf.bodies.count() && padding == 0; ++i) {
            if (contains(pdf.bodies[i], "/S /TD") && !contains(pdf.bodies[i], "/K"))
                padding = i;
        }
        REQUIRE(padding != 0);
        CHECK(contains(pdf.object(pdf.referenced(wideCell, "/P")), format("{} 0 R]", padding)));
        CHECK(contains(pdf.object(pdf.find("/S /L ")), "/A << /O /List /ListNumbering /Description >>"));
        // The field holds its content, and says what it is.
        String form = pdf.object(pdf.find("/S /Form"));
        CHECK(contains(form, "/A << /O /PrintField /Role /cb /Checked /on /Desc (Agree) >>"));
        CHECK(contains(form, "/K [3 4]"));
        CHECK(pdf.find("/S /P ") == 0);
        CHECK(pdf.find("/S /H2") != 0);
        CHECK(pdf.find("/S /FENote") != 0);
        CHECK(pdf.find("/S /H ") == 0);
        // The link leads to the heading's element as well as to its page.
        String annotation = pdf.object(pdf.find("/Subtype /Link"));
        CHECK(contains(annotation, "/S /GoTo"));
        CHECK(contains(annotation, format("/SD [{} 0 R /XYZ", pdf.find("/S /H2"))));
        CHECK(contains(pdf.stream(pdf.referenced(pdf.object(1), "/Metadata")), "<pdfuaid:part>2</pdfuaid:part>"));
    }
    // A document without a language, or with a figure that has no alternate text, is tagged without the claim.
    {
        Pdf pdf(&page, 1, structure, false, "Doc", {});
        CHECK(contains(pdf.object(1), "/StructTreeRoot"));
        CHECK(!contains(pdf.stream(pdf.referenced(pdf.object(1), "/Metadata")), "pdfuaid:part"));
    }
    append(kPrSemanticRoot, PrSemanticStructure_Figure, 9);
    {
        Pdf pdf(&page, 1, structure, false, "Doc", "en");
        CHECK(!contains(pdf.stream(pdf.referenced(pdf.object(1), "/Metadata")), "pdfuaid:part"));
    }
    prSemanticTreeDestroy(structure);
    prDrawListRelease(list);
}

TEST_CASE("a node's content may span pages") {
    PrDrawList* first = prDrawListCreate();
    prDrawListPushMark(first, 7);
    prDrawListRect(first, PrRect{0, 0, 10, 10}, {.color = PrColor{0, 0, 0, 1}});
    prDrawListPopMark(first);
    PrDrawList* second = prDrawListCreate();
    prDrawListPushMark(second, 7);
    prDrawListRect(second, PrRect{0, 0, 10, 10}, {.color = PrColor{0, 0, 0, 1}});
    prDrawListPopMark(second);
    PrDrawPage pages[2] = {{.list = first, .extent = PrVec2{20, 20}}, {.list = second, .extent = PrVec2{20, 20}}};
    PrSemanticTree* structure = prSemanticTreeCreate(nullptr);
    PrSemanticNodeDesc paragraph = structureDesc(PrSemanticStructure_P);
    PrSemanticNode p = prSemanticTreeAppendNode(structure, kPrSemanticRoot, &paragraph);
    prSemanticTreeAppendKey(structure, p, 7, {}, 0, PrRect{});
    Pdf pdf(pages, 2, structure);
    String element = pdf.object(pdf.find("/S /P"));
    CHECK(contains(element, "/K [0 << /Type /MCR /Pg "));
    prSemanticTreeDestroy(structure);
    prDrawListRelease(first);
    prDrawListRelease(second);
}

TEST_CASE("a rasterized group's image takes the place of its first mark's content") {
    PrDrawList* list = prDrawListCreate();
    PrDrawGroup group = prDrawGroupDefault();
    group.blendMode = PrDrawBlendMode_HardMix;
    prDrawListPushGroup(list, &group);
    prDrawListPushMark(list, 5);
    prDrawListRect(list, PrRect{2, 2, 10, 10}, {.color = PrColor{0, 0, 0, 1}});
    prDrawListPopMark(list);
    prDrawListPopGroup(list);
    PrDrawPage page{.list = list, .extent = PrVec2{12, 12}};
    PrSemanticTree* structure = prSemanticTreeCreate(nullptr);
    PrSemanticNodeDesc figure = structureDesc(PrSemanticStructure_Figure);
    figure.name = "A square";
    PrSemanticNode f = prSemanticTreeAppendNode(structure, kPrSemanticRoot, &figure);
    prSemanticTreeAppendKey(structure, f, 5, {}, 0, PrRect{});
    Pdf pdf(&page, 1, structure);
    String content = pdf.pageContent();
    size_t mark = prStringFind(content, "/Figure<</MCID 0>>BDC\n");
    size_t image = prStringFind(content, "/I0 Do");
    REQUIRE(mark != content.count());
    REQUIRE(image != content.count());
    CHECK(mark < image);
    CHECK(prStringFindFrom(content, "EMC", image) != content.count());
    CHECK(contains(pdf.object(pdf.find("/S /Figure")), "/Alt (A square)"));
    prSemanticTreeDestroy(structure);
    prDrawListRelease(list);
}

TEST_CASE("glyphs that letter spacing places past the font's widths show with character spacing") {
    const PrFont* font = notoSans();
    uint16_t a = prFontCodePointGlyph(font, 'a');
    float width = prFontGlyphAdvance(font, a, 0) * 10;
    // Each glyph is 2 px past where the width of the one before it leaves the pen, which is 200 thousandths of the
    // size.
    PrFontGlyph glyphs[4] = {
        {a, PrVec2{0, 0}}, {a, PrVec2{width + 2, 0}}, {a, PrVec2{2 * width + 4, 0}}, {a, PrVec2{3 * width + 6, 0}},
    };
    PrFontGlyphRun run{.font = font, .size = 10, .glyphs = glyphs, .glyphCount = 4};
    PrDrawList* list = prDrawListCreate();
    prDrawListGlyphs(list, &run, PrVec2{5, 20}, {.color = PrColor{0, 0, 0, 1}});
    // A run whose glyphs the widths place resets the spacing.
    glyphs[1].position.x = width;
    run.glyphCount = 2;
    prDrawListGlyphs(list, &run, PrVec2{5, 40}, {.color = PrColor{0, 0, 0, 1}});
    PrDrawPage page{.list = list, .extent = PrVec2{60, 60}};
    Pdf pdf(&page, 1);
    String content = pdf.pageContent();
    CHECK(contains(content, format("2 Tc\n[<{:04X}{:04X}{:04X}{:04X}>]TJ\n", a, a, a, a)));
    CHECK(contains(content, format("0 Tc\n[<{:04X}{:04X}>]TJ\n", a, a)));
    prDrawListRelease(list);
    prFontRelease(font);
}

TEST_CASE("text in a font with synthetic bold is text of a CFF font that holds the emboldened outlines") {
    const PrFont* font = notoSans();
    PrFontDerivation bold = prFontDerivationDefault();
    bold.embolden = 0.02f;
    const PrFont* derived = prFontCreateDerived(font, &bold);
    uint16_t h = prFontCodePointGlyph(font, 'H');
    PrFontGlyph glyphs[1] = {{h, PrVec2{0, 0}}};
    uint32_t clusters[1] = {0};
    PrFontGlyphRun run{
        .font = derived,
        .size = 20,
        .glyphs = glyphs,
        .glyphCount = 1,
        .text = "H",
        .clusters = clusters,
    };
    PrDrawList* list = prDrawListCreate();
    prDrawListGlyphs(list, &run, PrVec2{4, 30}, {.color = PrColor{0, 0, 0, 1}});
    PrDrawPage page{.list = list, .extent = PrVec2{60, 40}};
    Pdf pdf(&page, 1);
    String fontObject = pdf.object(pdf.find("/Subtype /Type0"));
    String cid = pdf.object(pdf.referenced(fontObject, "/DescendantFonts"));
    CHECK(contains(cid, "/Subtype /CIDFontType0"));
    String descriptor = pdf.object(pdf.referenced(cid, "/FontDescriptor"));
    CHECK(contains(pdf.object(pdf.referenced(descriptor, "/FontFile3")), "/Subtype /CIDFontType0C"));
    CHECK(contains(pdf.stream(pdf.referenced(fontObject, "/ToUnicode")), format("<{:04X}> <0048>", h)));
    String content = pdf.pageContent();
    CHECK(contains(content, format("[<{:04X}>]TJ", h)));
    CHECK(!contains(content, "/ActualText"));
    prDrawListRelease(list);
    prFontRelease(derived);
    prFontRelease(font);
}

TEST_CASE("lib/pdf draws every glyph of text in each kind of font that the writer embeds") {
    // TrueType, CFF, CID-keyed CFF and CFF2 outlines, an instance of a variable font, and synthetic bold and oblique,
    // which the writer embeds as fonts, and the color glyphs of COLRv1, CBDT and sbix, which it draws as images. Each
    // face is a run of its own line.
    struct Face {
        const char* file;
        PrFontDerivation derivation;
        const char* text;
        bool color;
    };
    PrFontVariation bold{.tag = 'w' << 24 | 'g' << 16 | 'h' << 8 | 't', .value = 700};
    PrFontDerivation heavy = prFontDerivationDefault();
    heavy.variations = &bold;
    heavy.variationCount = 1;
    PrFontDerivation synthetic = prFontDerivationDefault();
    synthetic.embolden = 0.02f;
    synthetic.oblique = 0.2f;
    const Face faces[] = {
        {"Tinos-Regular.ttf", prFontDerivationDefault(), "Serif", false},
        {"Tinos-Bold.ttf", prFontDerivationDefault(), "Bold", false},
        {"Tinos-Italic.ttf", prFontDerivationDefault(), "Italic", false},
        {"Cousine-Regular.ttf", prFontDerivationDefault(), "Mono", false},
        {"SFNT-CFF-Reference.otf", prFontDerivationDefault(), "PF", false},
        {"NotoSansCJKkr-Regular-subset.otf", prFontDerivationDefault(), "\xec\x95\x88\xeb\x85\x95", false},
        {"TestCFF2VF.otf", heavy, "AT$", false},
        {"NotoSans[wdth,wght].ttf", heavy, "Heavy", false},
        {"NotoSans[wdth,wght].ttf", synthetic, "Synthetic", false},
        {"Nabla.ttf", prFontDerivationDefault(), "NAB", true},
        {"NotoColorEmoji.subset.multiple_size_tables.ttf", prFontDerivationDefault(), "89\xc2\xae", true},
        {"TwemojiSmileySbix.ttf", prFontDerivationDefault(), "\xe2\x98\xba\xf0\x9f\x98\x81", true},
    };
    constexpr uint32_t kLine = 30;      // the distance between baselines, in px
    PrDrawList* list = prDrawListCreate();
    Array<const PrFont*> fonts;
    String outlineText;                 // the text of the faces that the writer embeds, in order
    uint32_t outlineGlyphs = 0;
    for (uint32_t line = 0; line < countOf(faces); ++line) {
        const Face& face = faces[line];
        const PrFont* font = nullptr;
        REQUIRE(prFontCreate(openFile(format("{}/{}", PR_FONTS_DIR, face.file)), 0, &face.derivation, &font) ==
            PrStatus_Ok);
        fonts.push(font);
        PrStringView text(face.text);
        Array<PrFontGlyph> glyphs;
        Array<uint32_t> clusters;
        float x = 0;
        for (size_t at = 0; at < text.size;) {
            uint32_t codePoint = 0;
            uint32_t size = prUtf8Decode(text, at, &codePoint);
            uint16_t glyph = prFontCodePointGlyph(font, codePoint);
            REQUIRE_MESSAGE(glyph != 0, String(face.file));
            REQUIRE_MESSAGE(showsInk(font, glyph), String(face.file));
            glyphs.push(PrFontGlyph{glyph, PrVec2{x, 0}});
            clusters.push(uint32_t(at));
            x += prFontGlyphAdvance(font, glyph, 0) * 20;
            at += size;
        }
        if (!face.color) {
            outlineText.append(text);
            outlineGlyphs += glyphs.count();
        }
        PrFontGlyphRun run{
            .font = font,
            .size = 20,
            .glyphs = glyphs.data(),
            .glyphCount = glyphs.count(),
            .text = text,
            .clusters = clusters.data(),
        };
        prDrawListGlyphs(list, &run, PrVec2{4, float(kLine * (line + 1))}, {.color = PrColor{0, 0, 0, 1}});
    }
    uint32_t width = 200;
    uint32_t height = kLine * uint32_t(countOf(faces) + 1);
    PrDrawPage page{.list = list, .extent = PrVec2{float(width), float(height)}};
    // The writer rasterizes the color glyphs with a renderer that decodes bitmap and SVG glyphs, as an application's
    // does.
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);
    PrDrawGlyphDecoder* decoder = prSvgGlyphDecoderCreate(images, compress, harnessMemoryTextures());
    PrDrawCpuOptions cpu = prDrawCpuOptionsDefault();
    cpu.glyphDecoder = decoder;
    PrDrawRenderer* rasterizer = prDrawCpuCreate(harnessMemoryDevice(), &cpu);
    Pdf pdf(&page, 1, nullptr, true, {}, {}, nullptr, rasterizer);
    prDrawRendererDestroy(rasterizer);
    prDrawGlyphDecoderDestroy(decoder);
    prImageCodecSetDestroy(images);
    prCompressCodecSetDestroy(compress);

    // lib/pdf draws the glyphs of every embedded font, each of which shows ink, with their text. It draws the page in
    // points, which the list scales to px.
    PrPdfDocument* document = nullptr;
    REQUIRE(prPdfDocumentCreate(pdf.file, nullptr, &document) == PrStatus_Ok);
    PrDrawList* drawn = prDrawListCreate();
    prDrawListClearRect(drawn, PrRect{0, 0, float(width), float(height)}, prColor16FromColor(PrColor{1, 1, 1, 1}));
    prDrawListPushTransformAffine2(drawn, prAffine2Scale(PrVec2{4.0f / 3, 4.0f / 3}));
    PrPdfDrawOptions options = prPdfDrawOptionsDefault();
    options.textures = harnessMemoryTextures();
    options.diagnostics = pdf.diagnostics;
    prPdfPageDraw(document, 0, &options, drawn);
    prDrawListPopTransform(drawn);
    Array<const PrFontGlyphRun*> runs;
    appendRuns(drawn, runs);
    String text;
    uint32_t glyphs = 0;
    for (const PrFontGlyphRun* run : runs) {
        text.append(run->text);
        glyphs += run->glyphCount;
        for (uint32_t i = 0; i < run->glyphCount; ++i)
            CHECK(showsInk(run->font, run->glyphs[i].id));
    }
    CHECK(text == outlineText);
    CHECK(glyphs == outlineGlyphs);
    CHECK(prPdfDiagnosticCount(pdf.diagnostics) == 0);

    // Each line shows ink where its glyphs are, the images of color glyphs among them.
    Array<uint8_t> rgba(width * height * 4);
    PrDrawRenderer* renderer = harnessMemoryRenderer();
    REQUIRE(prDrawRendererRenderPixels(renderer, drawn, PrPixels{rgba.data(), size_t(width) * 4, {width, height}},
        PrPixelFormat_Rgba8) == PrStatus_Ok);
    prDrawRendererDestroy(renderer);
    for (uint32_t line = 0; line < countOf(faces); ++line) {
        uint32_t inked = 0;
        uint32_t baseline = kLine * (line + 1);
        for (uint32_t y = baseline - 20; y < baseline + 4; ++y) {
            for (uint32_t x = 0; x < width; ++x) {
                const uint8_t* p = &rgba[(y * width + x) * 4];
                inked += p[0] < 128 || p[1] < 128 || p[2] < 128;
            }
        }
        CHECK_MESSAGE(inked > 20, String(faces[line].file));
    }
    prDrawListRelease(drawn);
    prPdfDocumentDestroy(document);
    prDrawListRelease(list);
    for (const PrFont* font : fonts)
        prFontRelease(font);
}
