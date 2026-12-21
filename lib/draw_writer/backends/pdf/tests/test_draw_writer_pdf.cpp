#include "pr/array.h"
#include "pr/ascii.h"
#include "pr/blob_ref.h"
#include "pr/color_profile.h"
#include "pr/compress.h"
#include "pr/compress_select.h"
#include "pr/construct.h"
#include "pr/count_of.h"
#include "pr/draw_cpu.h"
#include "pr/draw_glyph.h"
#include "pr/draw_glyph_bitmap.h"
#include "pr/draw_glyph_svg.h"
#include "pr/draw_items.h"
#include "pr/draw_renderer.h"
#include "pr/draw_writer_pdf.h"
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
#include "pr/task.h"
#include "pr/task_select.h"
#include "pr/utf8.h"

#include "draw_writer/tests/draw_writer_test.h"
#include "tools/harness/test_files.h"

#include "tools/harness/test.h"

extern "C" int prTestDrawWriterPdfCApi(void);

namespace pr_impl {

namespace {

// Returns a node of no particular role whose structure type is `type`.
PrSemanticNodeDesc structureDesc(PrSemanticStructure type) {
    PrSemanticNodeDesc desc = prSemanticNodeDescDefault(PrSemanticRole_Generic);
    desc.structure = type;
    return desc;
}

using namespace draw_writer_test;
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

    Pdf(const PrDrawWriterPage* pages, uint32_t count, const PrSemanticTree* PR_NULLABLE structure = nullptr,
            bool compress = false, PrStringView title = {}, PrStringView language = {},
            PrTaskPool* PR_NULLABLE tasks = nullptr, PrDrawRenderer* PR_NULLABLE rasterizing = nullptr, bool archival = false) {
        codec = prCompressCodecSetCreateDefault();
        PrDrawWriterOptions options = prDrawWriterOptionsDefault();
        options.compress = compress ? codec : nullptr;
        options.tasks = tasks;
        options.rasterizer = rasterizing != nullptr ? rasterizing : rasterizer();
        options.archival = archival;
        PrDrawWriter* writer = prDrawWriterPdfCreate(&options);
        PrDrawWriterDocumentDesc desc{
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

// Appends the glyph runs that `picture` draws, and those of the pictures that it embeds, in order. They point into the
// pictures.
void appendRuns(const PrDrawPicture* picture, Array<const PrFontGlyphRun*>& out) {
    harnessWalkPicture(picture, [&](PrDrawItem item, const PrDrawPlace&) {
        if (prDrawItemKind(item) == PrDrawItemKind_Glyphs)
            out.push(&prDrawItemGlyphs(item)->run);
    });
}

// Returns the text of the glyph runs that lib/pdf draws for the first page of `pdf`.
String readText(const Pdf& pdf) {
    PrPdfDocument* document = nullptr;
    REQUIRE(prPdfDocumentCreate(pdf.file, nullptr, &document) == PrStatus_Ok);
    Picture drawn([&](PrDrawRecorder* r) {
        PrPdfDrawOptions options = prPdfDrawOptionsDefault();
        prPdfPageDraw(document, 0, &options, r);
    });
    Array<const PrFontGlyphRun*> runs;
    appendRuns(drawn.picture, runs);
    String text;
    for (const PrFontGlyphRun* run : runs)
        text.append(run->text);
    prPdfDocumentDestroy(document);
    return text;
}

// Returns true if the marked content of a content stream is balanced, and no sequence with an id lies within another
// (ISO 32000-2, 14.6 and 14.7.5.2): what PDF/UA's checks of tagged content read.
bool markedContentValid(PrStringView content) {
    uint32_t depth = 0;
    uint32_t identified = 0;        // the depth of the open sequence with an id, or zero
    for (size_t at = 0; at < content.size;) {
        size_t end = prStringFindFrom(content, "\n", at);
        PrStringView line = prStringSlice(content, at, end - at);
        at = end + 1;
        if (prStringEndsWith(line, "BMC") || prStringEndsWith(line, "BDC")) {
            ++depth;
            if (prStringContains(line, "/MCID")) {
                if (identified != 0)
                    return false;
                identified = depth;
            }
        } else if (line == "EMC") {
            if (depth == 0)
                return false;
            if (identified == depth)
                identified = 0;
            --depth;
        }
    }
    return depth == 0;
}

// Records a mark of each key from `first` to `last`, each over a rect of its own, down the page.
void markRects(PrDrawRecorder* r, uint64_t first, uint64_t last) {
    for (uint64_t key = first; key <= last; ++key) {
        prDrawPushMark(r, key);
        rect(r, PrRect{0, float(key) * 10, 10, float(key) * 10 + 5}, PrColor{0, 0, 0, 1});
        prDrawPop(r);
    }
}

const PrFont* notoSans() {
    const PrFont* font = nullptr;
    REQUIRE(prFontCreate(openFile(PR_FONTS_DIR "/NotoSans[wdth,wght].ttf"), 0, nullptr, &font) == PrStatus_Ok);
    return font;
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
    CHECK(prTestDrawWriterPdfCApi() == 0);
}

TEST_CASE("a page's content is in px with y down, scaled to points") {
    Picture picture([](PrDrawRecorder* r) { rect(r, PrRect{10, 10, 30, 20}, PrColor{1, 0, 0, 1}); });
    PrDrawWriterPage page = picture.page(PrVec2{200, 100});
    Pdf pdf(&page, 1);
    String pageObject = pdf.object(pdf.find("/Type /Page "));
    CHECK(contains(pageObject, "/MediaBox [0 0 150 75]"));
    String content = pdf.pageContent();
    CHECK(prStringStartsWith(content, "0.75 0 0 -0.75 0 75 cm\n"));
    CHECK(contains(content, "1 0 0 rg\n10 10 20 10 re\nf\n"));
    String catalog = pdf.object(1);
    CHECK(contains(catalog, "/Type /Catalog /Pages 2 0 R"));
    CHECK(!contains(catalog, "/StructTreeRoot"));
}

TEST_CASE("a page writes its bleed and trim boxes in points with y up, if they differ from its media box") {
    Picture picture([](PrDrawRecorder*) {});
    PrDrawWriterPage pages[3] = {
        picture.page(PrVec2{200, 100}, PrRect{8, 8, 192, 92}, PrRect{16, 12, 184, 92}),
        picture.page(PrVec2{200, 100}, PrRect{0, 0, 200, 100}, PrRect{8, 8, 192, 92}),
        picture.page(PrVec2{200, 100}),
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
}

TEST_CASE("streams are compressed with the writer's codec") {
    Picture picture([](PrDrawRecorder* r) {
        for (int i = 0; i < 20; ++i)
            rect(r, PrRect{float(i), 0, float(i) + 1, 10}, PrColor{0, 0, 0, 1});
    });
    PrDrawWriterPage page = picture.page(PrVec2{100, 100});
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
}

TEST_CASE("a writer with a pool compresses streams on its threads, and writes the same file") {
    Array<Picture*> pictures;
    Array<PrDrawWriterPage> pages;
    for (int i = 0; i < 150; ++i) {
        pictures.push(create<Picture>([i](PrDrawRecorder* r) {
            for (int k = 0; k < 20; ++k)
                rect(r, PrRect{float(k), float(i), float(k) + 1, 10}, PrColor{0, 0, 0, 1});
        }));
        pages.push(pictures.last()->page(PrVec2{100, 100}));
    }
    PrTaskPool* tasks = prTaskPoolCreate(PrTaskPoolBackend_Default, 3);
    Pdf alone(pages.data(), pages.count(), nullptr, true);
    Pdf pooled(pages.data(), pages.count(), nullptr, true, {}, {}, tasks);
    // The streams are compressed together but written in order, so the files are the same.
    CHECK(pooled.bytes == alone.bytes);
    prTaskPoolDestroy(tasks);
    for (Picture* picture : pictures)
        destroy(picture);
}

TEST_CASE("a document has an identifier made from its content") {
    Picture picture([](PrDrawRecorder* r) { rect(r, PrRect{0, 0, 10, 10}, PrColor{0, 0, 0, 1}); });
    PrDrawWriterPage page = picture.page(PrVec2{100, 100});
    Pdf first(&page, 1);
    Pdf second(&page, 1);
    size_t at = prStringFind(first.trailer, "/ID [<");
    REQUIRE(at != first.trailer.count());
    String id = prStringHead(prStringFrom(first.trailer, at + 6), 32);
    CHECK(upperHex(id));
    CHECK(contains(first.trailer, format("/ID [<{}> <{}>]", id, id)));
    CHECK(first.bytes == second.bytes);
    Picture other([](PrDrawRecorder* r) { rect(r, PrRect{0, 0, 20, 20}, PrColor{0, 0, 0, 1}); });
    PrDrawWriterPage changed = other.page(PrVec2{100, 100});
    Pdf third(&changed, 1);
    CHECK(!contains(third.trailer, id));
}

TEST_CASE("an archival document is PDF/A-4: sRGB is its output intent, its metadata claims it, its images are as given") {
    Picture picture([](PrDrawRecorder* r) {
        PrDrawShadow shadow{.shape = {.rect = PrRect{4, 4, 12, 12}}, .sigma = 2};
        prDrawShadow(r, &shadow, PrDrawPaint{.color = PrColor{0, 0, 0, 1}});
    });
    PrDrawWriterPage page = picture.page(PrVec2{16, 16});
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
}

TEST_CASE("layers are transparency groups and alpha is a graphics state") {
    Picture picture([](PrDrawRecorder* r) {
        PrDrawLayer layer = prDrawLayerDefault();
        layer.opacity = 0.5f;
        layer.blendMode = PrDrawBlendMode_Multiply;
        prDrawPushLayer(r, &layer);
        rect(r, PrRect{0, 0, 10, 10}, PrColor{0, 0, 1, 0.25f});
        prDrawPop(r);
    });
    PrDrawWriterPage page = picture.page(PrVec2{20, 20});
    Pdf pdf(&page, 1);
    size_t form = pdf.find("/Subtype /Form");
    REQUIRE(form != 0);
    CHECK(contains(pdf.object(form), "/Group << /S /Transparency >>"));
    CHECK(contains(pdf.stream(form), "/G0 gs"));
    CHECK(contains(pdf.object(pdf.find("/Type /ExtGState /ca 0.25")), "/CA 1"));
    CHECK(pdf.find("/Type /ExtGState /ca 0.5 /CA 0.5 /BM /Multiply") != 0);
    CHECK(contains(pdf.pageContent(), "/X0 Do"));
}

TEST_CASE("gradients are shading patterns") {
    PrDrawColorStop stops[2] = {
        {.offset = 0, .color = PrColor{1, 0, 0, 1}},
        {.offset = 1, .color = PrColor{0, 0, 1, 1}},
    };
    PrDrawBrush brush = prDrawBrushRadial(PrVec2{5, 5}, 0, PrVec2{10, 10}, 10, stops, 2);
    Picture picture([&](PrDrawRecorder* r) {
        PrDrawGeometry g = prDrawGeometryRect(PrRect{0, 0, 20, 20});
        prDrawShape(r, g, PrDrawPaint{.brush = &brush});
    });
    PrDrawWriterPage page = picture.page(PrVec2{20, 20});
    Pdf pdf(&page, 1);
    size_t pattern = pdf.find("/PatternType 2");
    REQUIRE(pattern != 0);
    String body = pdf.object(pdf.referenced(pdf.object(pattern), "/Shading"));
    CHECK(contains(body, "/ShadingType 3 /ColorSpace /DeviceRGB /Coords [5 5 0 10 10 10]"));
    CHECK(contains(body, "/C0 [1 0 0] /C1 [0 0 1]"));
    CHECK(contains(body, "/Extend [true true]"));
    CHECK(contains(pdf.pageContent(), "/Pattern cs\n/P0 scn\n"));
}

TEST_CASE("what PDF cannot draw is rasterized into an image with a soft mask") {
    Picture picture([](PrDrawRecorder* r) {
        PrDrawShadow shadow{.shape = {.rect = PrRect{4, 4, 12, 12}}, .sigma = 2};
        prDrawShadow(r, &shadow, PrDrawPaint{.color = PrColor{0, 0, 0, 1}});
    });
    PrDrawWriterPage page = picture.page(PrVec2{16, 16});
    Pdf pdf(&page, 1);
    size_t image = pdf.find("/Subtype /Image /ColorSpace /DeviceRGB");
    REQUIRE(image != 0);
    size_t mask = pdf.referenced(pdf.object(image), "/SMask");
    CHECK(contains(pdf.object(mask), "/ColorSpace /DeviceGray"));
    CHECK(contains(pdf.pageContent(), "/I0 Do"));
}

TEST_CASE("a page writes its rasterizer's textures as images, among the images of what it rasterizes again and again") {
    const uint8_t texels[8] = {255, 0, 0, 255, 0, 0, 255, 255};
    const PrTextureSource* image =
        prTextureSourceCreateCopy(PrPixelView{texels, 8, {2, 1}}, PrPixelFormat_Rgba8, PrTextureAlpha_Straight);
    Picture picture([&](PrDrawRecorder* r) {
        // The texture is on the memory device that the rasterizer renders on, whose texels the writer reads in place.
        PrDrawBrush brush = prDrawBrushImage(harnessMemoryTexture(image, PrRect{0, 0, 2, 1}), PrRect{0, 0, 8, 4},
            PrDrawSampling_Nearest);
        prDrawShape(r, prDrawGeometryRect(PrRect{0, 0, 8, 4}), PrDrawPaint{.brush = &brush});
        // Each shadow is rasterized on its own, into the walk's scratch pixels.
        PrDrawShadow first{.shape = {.rect = PrRect{4, 8, 12, 16}}, .sigma = 2};
        PrDrawShadow second{.shape = {.rect = PrRect{20, 8, 28, 16}}, .sigma = 2};
        prDrawShadow(r, &first, PrDrawPaint{.color = PrColor{0, 0, 0, 1}});
        prDrawShadow(r, &second, PrDrawPaint{.color = PrColor{0, 0, 0, 1}});
    });
    prTextureSourceRelease(image);
    PrDrawWriterPage page = picture.page(PrVec2{32, 24});
    Pdf pdf(&page, 1);
    String content = pdf.pageContent();
    CHECK(contains(content, "/I0 Do"));
    CHECK(contains(content, "/I1 Do"));
    CHECK(contains(content, "/I2 Do"));
    // The texture's image is its 2 by 1 texels, as they are, with no soft mask.
    size_t texture = pdf.find("/Width 2 /Height 1");
    REQUIRE(texture != 0);
    CHECK_FALSE(contains(pdf.object(texture), "/SMask"));
}

TEST_CASE("text is a subset font that maps back to the run's characters") {
    const PrFont* font = notoSans();
    uint16_t h = prFontCodePointGlyph(font, 'H');
    uint16_t i = prFontCodePointGlyph(font, 'i');
    PrFontGlyph glyphs[2] = {{h, PrVec2{0, 0}}, {i, PrVec2{12, 0}}};
    uint32_t clusters[2] = {0, 1};
    PrFontGlyphRun run{.font = font, .size = 20, .glyphs = glyphs, .glyphCount = 2, .text = "Hi", .clusters = clusters};
    Picture picture([&](PrDrawRecorder* r) {
        prDrawGlyphs(r, &run, PrVec2{4, 30}, PrDrawPaint{.color = PrColor{0, 0, 0, 1}});
    });
    PrDrawWriterPage page = picture.page(PrVec2{60, 40});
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
    prFontRelease(font);
}

TEST_CASE("runs of text share a text object, which starts each line by Td") {
    const PrFont* font = notoSans();
    uint16_t a = prFontCodePointGlyph(font, 'a');
    float width = prFontGlyphAdvance(font, a, 0) * 10;
    // Two glyphs where the font's width places them, and a third raised off the line, as a superscript is.
    PrFontGlyph glyphs[3] = {{a, PrVec2{0, 0}}, {a, PrVec2{width, 0}}, {a, PrVec2{2 * width, -4}}};
    PrFontGlyphRun run{.font = font, .size = 10, .glyphs = glyphs, .glyphCount = 3};
    Picture picture([&](PrDrawRecorder* r) {
        prDrawGlyphs(r, &run, PrVec2{5, 20}, PrDrawPaint{.color = PrColor{0, 0, 0, 1}});
        PrFontGlyphRun first = run;
        first.glyphCount = 1;
        prDrawGlyphs(r, &first, PrVec2{5, 34}, PrDrawPaint{.color = PrColor{0, 0, 0, 1}});
    });
    PrDrawWriterPage page = picture.page(PrVec2{60, 60});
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
    PrFontGlyph ligature[1] = {{glyph('f'), PrVec2{0, 0}}};
    uint32_t ligatureClusters[1] = {0};
    PrFontGlyphRun fi{
        .font = font,
        .size = 20,
        .glyphs = ligature,
        .glyphCount = 1,
        .text = "fi",
        .clusters = ligatureClusters,
    };
    Picture picture([&](PrDrawRecorder* r) {
        prDrawGlyphs(r, &run, PrVec2{4, 30}, PrDrawPaint{.color = PrColor{0, 0, 0, 1}});
        prDrawGlyphs(r, &fi, PrVec2{4, 60}, PrDrawPaint{.color = PrColor{0, 0, 0, 1}});
    });
    PrDrawWriterPage page = picture.page(PrVec2{100, 80});
    Pdf pdf(&page, 1, nullptr, true);
    CHECK(readText(pdf) == "Hellofi");
    prFontRelease(font);
}

TEST_CASE("a run whose glyphs do not map back to its text carries it as replacement text") {
    const PrFont* font = notoSans();
    uint16_t f = prFontCodePointGlyph(font, 'f');
    // One glyph shaped from two characters, as a ligature is.
    PrFontGlyph glyphs[1] = {{f, PrVec2{0, 0}}};
    uint32_t clusters[1] = {0};
    PrFontGlyphRun run{.font = font, .size = 20, .glyphs = glyphs, .glyphCount = 1, .text = "fi", .clusters = clusters};
    Picture picture([&](PrDrawRecorder* r) {
        prDrawGlyphs(r, &run, PrVec2{4, 30}, PrDrawPaint{.color = PrColor{0, 0, 0, 1}});
        // A second run shows the same glyph as the one character it is.
        PrFontGlyphRun single = run;
        single.text = "f";
        prDrawGlyphs(r, &single, PrVec2{30, 30}, PrDrawPaint{.color = PrColor{0, 0, 0, 1}});
    });
    PrDrawWriterPage page = picture.page(PrVec2{60, 40});
    Pdf pdf(&page, 1);
    String content = pdf.pageContent();
    CHECK(!contains(content, "/Span<</ActualText(fi)>>BDC"));
    CHECK(contains(content, "/Span<</ActualText(f)>>BDC"));
    prFontRelease(font);
}

TEST_CASE("a tagged document joins its marks to its structure") {
    Picture picture([](PrDrawRecorder* r) {
        rect(r, PrRect{0, 0, 100, 100}, PrColor{0.5f, 0.5f, 0.5f, 1});
        prDrawPushMark(r, 101);
        rect(r, PrRect{10, 10, 90, 20}, PrColor{0, 0, 0, 1});
        prDrawPop(r);
        prDrawPushMark(r, 102);
        rect(r, PrRect{10, 30, 50, 40}, PrColor{0, 0, 0, 1});
        prDrawPop(r);
        prDrawPushMark(r, 999);
        rect(r, PrRect{10, 50, 50, 60}, PrColor{0, 0, 0, 1});
        prDrawPop(r);
    });
    PrDrawWriterPage page = picture.page(PrVec2{100, 100});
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
    // The annotation covers the link's content, in points with y up.
    CHECK(contains(annotationObject, "/Rect [7.5 45 37.5 52.5]"));
    CHECK(contains(annotationObject, "/StructParent 1"));
    String pageObject = pdf.object(pdf.find("/Type /Page "));
    CHECK(contains(pageObject, "/Annots ["));
    CHECK(contains(pageObject, "/StructParents 0"));
    CHECK(contains(pageObject, "/Tabs /S"));
    String outline = pdf.object(pdf.referenced(catalog, "/Outlines"));
    CHECK(contains(outline, "/Count 1"));
    CHECK(pdf.find("/Title (Title) /Parent") != 0);
    prSemanticTreeDestroy(structure);
}

TEST_CASE("a table's summary and its cells' headers are attributes, and headings keep levels past six") {
    Picture first([](PrDrawRecorder* r) { markRects(r, 1, 4); });
    Picture second([](PrDrawRecorder* r) {
        prDrawPushMark(r, 5);
        rect(r, PrRect{0, 0, 10, 10}, PrColor{0, 0, 0, 1});
        prDrawPop(r);
    });
    PrDrawWriterPage pages[2] = {first.page(PrVec2{100, 100}), second.page(PrVec2{100, 100})};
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
}

TEST_CASE("a list's content that no item holds is an item's body, and a quotation that holds a list is a block") {
    Picture picture([](PrDrawRecorder* r) { markRects(r, 1, 3); });
    PrDrawWriterPage page = picture.page(PrVec2{100, 100});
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
}

TEST_CASE("tagged output takes the forms that PDF/UA-2 requires, and claims it if its content gives what it needs") {
    Picture picture([](PrDrawRecorder* r) { markRects(r, 1, 9); });
    PrDrawWriterPage page = picture.page(PrVec2{100, 100});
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
}

TEST_CASE("a node's content may span pages") {
    Picture first([](PrDrawRecorder* r) {
        prDrawPushMark(r, 7);
        rect(r, PrRect{0, 0, 10, 10}, PrColor{0, 0, 0, 1});
        prDrawPop(r);
    });
    PrDrawWriterPage pages[2] = {first.page(PrVec2{20, 20}), first.page(PrVec2{20, 20})};
    PrSemanticTree* structure = prSemanticTreeCreate(nullptr);
    PrSemanticNodeDesc paragraph = structureDesc(PrSemanticStructure_P);
    PrSemanticNode p = prSemanticTreeAppendNode(structure, kPrSemanticRoot, &paragraph);
    prSemanticTreeAppendKey(structure, p, 7, {}, 0, PrRect{});
    Pdf pdf(pages, 2, structure);
    String element = pdf.object(pdf.find("/S /P"));
    CHECK(contains(element, "/K [0 << /Type /MCR /Pg "));
    prSemanticTreeDestroy(structure);
}

TEST_CASE("a rasterized layer's image takes the place of its first mark's content") {
    Picture picture([](PrDrawRecorder* r) {
        PrDrawLayer layer = prDrawLayerDefault();
        layer.blendMode = PrDrawBlendMode_HardMix;
        prDrawPushLayer(r, &layer);
        prDrawPushMark(r, 5);
        rect(r, PrRect{2, 2, 10, 10}, PrColor{0, 0, 0, 1});
        prDrawPop(r);
        prDrawPop(r);
    });
    PrDrawWriterPage page = picture.page(PrVec2{12, 12});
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
    PrFontGlyph placed[2] = {{a, PrVec2{0, 0}}, {a, PrVec2{width, 0}}};
    Picture picture([&](PrDrawRecorder* r) {
        PrFontGlyphRun run{.font = font, .size = 10, .glyphs = glyphs, .glyphCount = 4};
        prDrawGlyphs(r, &run, PrVec2{5, 20}, PrDrawPaint{.color = PrColor{0, 0, 0, 1}});
        // A run whose glyphs the widths place resets the spacing.
        run.glyphs = placed;
        run.glyphCount = 2;
        prDrawGlyphs(r, &run, PrVec2{5, 40}, PrDrawPaint{.color = PrColor{0, 0, 0, 1}});
    });
    PrDrawWriterPage page = picture.page(PrVec2{60, 60});
    Pdf pdf(&page, 1);
    String content = pdf.pageContent();
    CHECK(contains(content, format("2 Tc\n[<{:04X}{:04X}{:04X}{:04X}>]TJ\n", a, a, a, a)));
    CHECK(contains(content, format("0 Tc\n[<{:04X}{:04X}>]TJ\n", a, a)));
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
    Picture picture([&](PrDrawRecorder* r) {
        prDrawGlyphs(r, &run, PrVec2{4, 30}, PrDrawPaint{.color = PrColor{0, 0, 0, 1}});
    });
    PrDrawWriterPage page = picture.page(PrVec2{60, 40});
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
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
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
        prDrawGlyphs(recorder, &run, PrVec2{4, float(kLine * (line + 1))}, PrDrawPaint{.color = PrColor{0, 0, 0, 1}});
    }
    const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
    uint32_t width = 200;
    uint32_t height = kLine * uint32_t(countOf(faces) + 1);
    PrDrawWriterPage page{.play = {.picture = picture}, .extent = PrVec2{float(width), float(height)}};
    // The writer rasterizes the color glyphs with a renderer that decodes bitmap and SVG glyphs, as an application's
    // does.
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);
    PrDrawGlyphDecoder* decoders[] = {
        prDrawGlyphSvgCreate(compress, harnessMemoryTextures()),
        prDrawGlyphBitmapCreate(images, harnessMemoryTextures()),
    };
    PrDrawGlyphDecoderSet* glyphDecoders = prDrawGlyphDecoderSetCreate(decoders, 2);
    PrDrawRenderer* colorRasterizer = harnessCpuRenderer(glyphDecoders);
    REQUIRE(colorRasterizer != nullptr);
    Pdf pdf(&page, 1, nullptr, true, {}, {}, nullptr, colorRasterizer);
    prDrawRendererDestroy(colorRasterizer);
    prDrawGlyphDecoderSetDestroy(glyphDecoders);
    prImageCodecSetDestroy(images);
    prCompressCodecSetDestroy(compress);

    // lib/pdf draws the glyphs of every embedded font, each of which shows ink, with their text. It draws the page in
    // points, which the picture scales to px.
    PrPdfDocument* document = nullptr;
    REQUIRE(prPdfDocumentCreate(pdf.file, nullptr, &document) == PrStatus_Ok);
    Picture drawn([&](PrDrawRecorder* r) {
        rect(r, PrRect{0, 0, float(width), float(height)}, PrColor{1, 1, 1, 1});
        prDrawPushTransform(r, PrDrawTransform{.affine = PrDAffine2{4.0 / 3, 0, 0, 4.0 / 3, 0, 0}});
        PrPdfDrawOptions options = prPdfDrawOptionsDefault();
        options.textures = harnessMemoryTextures();
        options.diagnostics = pdf.diagnostics;
        prPdfPageDraw(document, 0, &options, r);
        prDrawPop(r);
    });
    Array<const PrFontGlyphRun*> runs;
    appendRuns(drawn.picture, runs);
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
    REQUIRE(harnessRenderPicture(drawn.picture, PrPixels{rgba.data(), size_t(width) * 4, {width, height}}) ==
        PrStatus_Ok);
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
    prPdfDocumentDestroy(document);
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
    for (const PrFont* font : fonts)
        prFontRelease(font);
}

TEST_CASE("an image of a texture is the texture's texels, written once however often it is drawn") {
    // A texture on the rasterizer's device, two texels of opaque red over two of half-transparent blue.
    uint8_t texels[16] = {255, 0, 0, 255, 255, 0, 0, 255, 0, 0, 128, 128, 0, 0, 128, 128};
    PrGpuDevice* device = prDrawRendererDevice(rasterizer());
    PrGpuFormat format = prGpuFormatFromPixelFormat(PrPixelFormat_Rgba8);
    PrGpuNativeTexture native{.kind = PrGpuNativeTextureKind_Pixels, .pixels = {{texels, 8, {2, 2}}, format}};
    PrGpuTextureDesc desc = prGpuTextureDesc2d(format, PrUVec2{2, 2}, PrGpuTextureUsageFlag_Sampled);
    PrGpuTexture texture{};
    REQUIRE(prGpuTextureAdopt(device, &native, &desc, nullptr, nullptr, &texture) == PrStatus_Ok);
    PrTextureView view = prTextureViewWhole(device, texture, PrTextureAlpha_Premultiplied);
    PrTexture* handle = prTextureCreate(device, &view, 0);
    PrDrawImageDraw image{
        .source = prDrawSourceTexture(handle, PrRect{0, 0, 2, 2}, 0),
        .destination = PrRect{0, 0, 20, 20},
    };
    PrDrawNineSlice slices{.slices = {1, 1, 1, 1}, .widths = {5, 5, 5, 5}, .center = true};
    Picture picture([&](PrDrawRecorder* r) {
        prDrawImage(r, &image, PrDrawPaint{.color = PrColor{1, 1, 1, 1}});
        PrDrawImageDraw moved = image;
        moved.destination = PrRect{30, 0, 50, 20};
        prDrawImage(r, &moved, PrDrawPaint{.color = PrColor{1, 1, 1, 0.5f}});
        // A nine-slice draws the image's pieces: its four corners, since the edges and center have no texels.
        moved.destination = PrRect{0, 30, 40, 70};
        moved.slices = &slices;
        prDrawImage(r, &moved, PrDrawPaint{.color = PrColor{1, 1, 1, 1}});
    });
    PrDrawWriterPage page = picture.page(PrVec2{100, 100});
    Pdf pdf(&page, 1);
    size_t object = pdf.find("/Subtype /Image /ColorSpace /DeviceRGB");
    REQUIRE(object != 0);
    CHECK(contains(pdf.object(object), "/Width 2 /Height 2 /SMask"));
    CHECK(pdf.find("/I1 ") == 0);
    String content = pdf.pageContent();
    CHECK(!contains(content, "/I1 Do"));
    uint32_t draws = 0;
    for (size_t at = prStringFind(content, "/I0 Do"); at != content.count(); at = prStringFindFrom(content, "/I0 Do", at + 1))
        ++draws;
    CHECK(draws == 6);
    CHECK(contains(content, "/G0 gs"));
    prTextureRelease(handle);
    prGpuTextureRelease(device, texture);
}

TEST_CASE("marked content is balanced in each stream, when a mark holds a layer that holds a mark") {
    Picture picture([](PrDrawRecorder* r) {
        prDrawPushMark(r, 1);
        rect(r, PrRect{0, 0, 10, 10}, PrColor{0, 0, 0, 1});
        PrDrawLayer layer = prDrawLayerDefault();
        layer.opacity = 0.5f;
        prDrawPushLayer(r, &layer);
        prDrawPushMark(r, 2);
        rect(r, PrRect{10, 10, 20, 20}, PrColor{0, 0, 0, 1});
        prDrawPop(r);
        rect(r, PrRect{20, 20, 30, 30}, PrColor{0, 0, 0, 1});
        prDrawPop(r);
        rect(r, PrRect{30, 30, 40, 40}, PrColor{0, 0, 0, 1});
        prDrawPop(r);
    });
    PrDrawWriterPage page = picture.page(PrVec2{50, 50});
    PrSemanticTree* structure = prSemanticTreeCreate(nullptr);
    PrSemanticNodeDesc paragraph = structureDesc(PrSemanticStructure_P);
    PrSemanticNode outer = prSemanticTreeAppendNode(structure, kPrSemanticRoot, &paragraph);
    prSemanticTreeAppendKey(structure, outer, 1, {}, 0, PrRect{});
    PrSemanticNodeDesc span = structureDesc(PrSemanticStructure_Span);
    prSemanticTreeAppendKey(structure, prSemanticTreeAppendNode(structure, outer, &span), 2, {}, 0, PrRect{});
    Pdf pdf(&page, 1, structure);
    String content = pdf.pageContent();
    CHECK(markedContentValid(content));
    size_t form = pdf.find("/Subtype /Form");
    REQUIRE(form != 0);
    String held = pdf.stream(form);
    CHECK(markedContentValid(held));
    // The outer mark's content in the form, before and after the inner mark, is in sequences of the form's own.
    CHECK(contains(held, "/P<</MCID 1>>BDC\n"));
    CHECK(contains(held, "/Span<</MCID 0>>BDC\n"));
    CHECK(contains(pdf.object(form), "/StructParents 1"));
    // The page paints the form outside any sequence.
    size_t paint = prStringFind(content, "/X0 Do");
    REQUIRE(paint != content.count());
    CHECK(markedContentValid(prStringHead(content, paint)));
    prSemanticTreeDestroy(structure);
}

TEST_CASE("a masked layer is a soft mask, and the text it holds stays text") {
    const PrFont* font = notoSans();
    uint16_t a = prFontCodePointGlyph(font, 'a');
    PrFontGlyph glyphs[1] = {{a, PrVec2{0, 0}}};
    PrFontGlyphRun run{.font = font, .size = 10, .glyphs = glyphs, .glyphCount = 1, .text = "a"};
    const uint32_t clusters[1] = {0};
    run.clusters = clusters;
    PrDrawColorStop stops[2] = {
        {.offset = 0, .color = PrColor{1, 1, 1, 1}},
        {.offset = 1, .color = PrColor{0, 0, 0, 1}},
    };
    PrDrawMask mask{
        .brush = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{20, 0}, stops, 2),
        .mode = PrDrawMaskMode_Luminance,
        .invert = true,
    };
    Picture picture([&](PrDrawRecorder* r) {
        PrDrawLayer layer = prDrawLayerDefault();
        layer.bounds = PrRect{0, 0, 20, 20};
        layer.mask = &mask;
        prDrawPushLayer(r, &layer);
        prDrawGlyphs(r, &run, PrVec2{2, 12}, PrDrawPaint{.color = PrColor{0, 0, 0, 1}});
        prDrawPop(r);
    });
    PrDrawWriterPage page = picture.page(PrVec2{20, 20});
    Pdf pdf(&page, 1);
    size_t state = pdf.find("/SMask << /Type /Mask /S /Luminosity /G ");
    REQUIRE(state != 0);
    String body = pdf.object(state);
    size_t group = pdf.referenced(body, "/G");
    CHECK(contains(pdf.object(group), "/Group << /S /Transparency /CS /DeviceRGB"));
    CHECK(contains(pdf.stream(group), "/Pattern cs"));
    CHECK(contains(pdf.object(pdf.referenced(body, "/TR")), "/C0 [1] /C1 [0]"));
    size_t layer = pdf.find("/Group << /S /Transparency >>");
    REQUIRE(layer != 0);
    CHECK(contains(pdf.stream(layer), "TJ"));
    CHECK(pdf.find("/Subtype /Image") == 0);
    prFontRelease(font);
}

TEST_CASE("equal gradients share a shading, and equal placements a pattern") {
    PrDrawColorStop stops[2] = {
        {.offset = 0, .color = PrColor{1, 0, 0, 1}},
        {.offset = 1, .color = PrColor{0, 0, 1, 1}},
    };
    PrDrawBrush brush = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{10, 0}, stops, 2);
    brush.space = PrDrawBrushSpace_Target;
    Picture picture([&](PrDrawRecorder* r) {
        rect(r, PrRect{0, 0, 10, 10}, PrColor{0, 0, 0, 1});
        PrDrawGeometry g = prDrawGeometryRect(PrRect{0, 0, 10, 10});
        prDrawShape(r, g, PrDrawPaint{.brush = &brush});
        g = prDrawGeometryRect(PrRect{10, 0, 20, 10});
        prDrawShape(r, g, PrDrawPaint{.brush = &brush});
        // Under a transform, a brush in user space moves with the shape.
        PrDrawBrush moved = brush;
        moved.space = PrDrawBrushSpace_User;
        PrDrawTransform shifted{.affine = prDAffine2Translate(5, 0)};
        prDrawPushTransform(r, shifted);
        prDrawShape(r, g, PrDrawPaint{.brush = &moved});
        prDrawPop(r);
    });
    PrDrawWriterPage page = picture.page(PrVec2{20, 10});
    Pdf pdf(&page, 1);
    uint32_t shadings = 0;
    uint32_t patterns = 0;
    for (const String& body : pdf.bodies) {
        shadings += contains(body, "/ShadingType 2") ? 1 : 0;
        patterns += contains(body, "/PatternType 2") ? 1 : 0;
    }
    CHECK(shadings == 1);
    CHECK(patterns == 2);
}

TEST_CASE("an image sampled by its nearest texels is not interpolated") {
    uint8_t texels[16] = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255};
    PrGpuDevice* device = prDrawRendererDevice(rasterizer());
    PrGpuFormat format = prGpuFormatFromPixelFormat(PrPixelFormat_Rgba8);
    PrGpuNativeTexture native{.kind = PrGpuNativeTextureKind_Pixels, .pixels = {{texels, 8, {2, 2}}, format}};
    PrGpuTextureDesc desc = prGpuTextureDesc2d(format, PrUVec2{2, 2}, PrGpuTextureUsageFlag_Sampled);
    PrGpuTexture texture{};
    REQUIRE(prGpuTextureAdopt(device, &native, &desc, nullptr, nullptr, &texture) == PrStatus_Ok);
    PrTextureView view = prTextureViewWhole(device, texture, PrTextureAlpha_Premultiplied);
    PrTexture* handle = prTextureCreate(device, &view, 0);
    PrDrawImageDraw image{
        .source = prDrawSourceTexture(handle, PrRect{0, 0, 2, 2}, 0),
        .destination = PrRect{0, 0, 20, 20},
        .sampling = PrDrawSampling_Nearest,
    };
    Picture picture([&](PrDrawRecorder* r) {
        prDrawImage(r, &image, PrDrawPaint{.color = PrColor{1, 1, 1, 1}});
        PrDrawImageDraw smooth = image;
        smooth.sampling = PrDrawSampling_Linear;
        smooth.destination = PrRect{20, 0, 40, 20};
        prDrawImage(r, &smooth, PrDrawPaint{.color = PrColor{1, 1, 1, 1}});
    });
    PrDrawWriterPage page = picture.page(PrVec2{40, 20});
    Pdf pdf(&page, 1);
    String sharp = pdf.object(pdf.find("/Subtype /Image /ColorSpace /DeviceRGB"));
    CHECK(!contains(sharp, "/Interpolate"));
    CHECK(pdf.find("/Interpolate true") != 0);
    prTextureRelease(handle);
    prGpuTextureRelease(device, texture);
}

TEST_CASE("an image holds what of its texture shows, at no more texels than the raster scale asks for") {
    // A texture of 64 by 64 texels, drawn into 16 by 16 px with only its left half showing.
    Array<uint8_t> texels(64 * 64 * 4);
    for (uint32_t i = 0; i < texels.count(); ++i)
        texels[i] = uint8_t(i % 4 == 3 ? 255 : (i * 7) & 255);
    PrGpuDevice* device = prDrawRendererDevice(rasterizer());
    PrGpuFormat format = prGpuFormatFromPixelFormat(PrPixelFormat_Rgba8);
    PrGpuNativeTexture native{.kind = PrGpuNativeTextureKind_Pixels, .pixels = {{texels.data(), 256, {64, 64}}, format}};
    PrGpuTextureDesc desc = prGpuTextureDesc2d(format, PrUVec2{64, 64}, PrGpuTextureUsageFlag_Sampled);
    PrGpuTexture texture{};
    REQUIRE(prGpuTextureAdopt(device, &native, &desc, nullptr, nullptr, &texture) == PrStatus_Ok);
    PrTextureView view = prTextureViewWhole(device, texture, PrTextureAlpha_Premultiplied);
    PrTexture* handle = prTextureCreate(device, &view, 0);
    PrDrawImageDraw image{
        .source = prDrawSourceTexture(handle, PrRect{0, 0, 64, 64}, 0),
        .destination = PrRect{0, 0, 16, 16},
    };
    Picture picture([&](PrDrawRecorder* r) {
        PrDrawClip clip{.geometry = prDrawGeometryRect(PrRect{0, 0, 8, 16})};
        prDrawPushClip(r, clip);
        prDrawImage(r, &image, PrDrawPaint{.color = PrColor{1, 1, 1, 1}});
        prDrawPop(r);
    });
    PrDrawWriterPage page = picture.page(PrVec2{16, 16});
    // At two target pixels per px, 4 texels per px is 2 per target pixel: one level down, at 2 texels per px, and the
    // left half of it, with a texel to filter past the edge.
    Pdf pdf(&page, 1);
    String body = pdf.object(pdf.find("/Subtype /Image /ColorSpace /DeviceRGB"));
    CHECK(contains(body, "/Width 17 /Height 32"));
    prTextureRelease(handle);
    prGpuTextureRelease(device, texture);
}

TEST_CASE("an image of text that is rasterized carries the text") {
    const PrFont* font = notoSans();
    uint16_t h = prFontCodePointGlyph(font, 'H');
    uint16_t i = prFontCodePointGlyph(font, 'i');
    PrFontGlyph glyphs[2] = {{h, PrVec2{0, 0}}, {i, PrVec2{8, 0}}};
    const uint32_t clusters[2] = {0, 1};
    PrFontGlyphRun run{.font = font, .size = 10, .glyphs = glyphs, .glyphCount = 2, .text = "Hi", .clusters = clusters};
    Picture picture([&](PrDrawRecorder* r) {
        // Hard mix, which PDF does not blend by.
        PrDrawLayer layer = prDrawLayerDefault();
        layer.blendMode = PrDrawBlendMode_HardMix;
        prDrawPushLayer(r, &layer);
        prDrawGlyphs(r, &run, PrVec2{2, 12}, PrDrawPaint{.color = PrColor{0, 0, 0, 1}});
        PrFontGlyphRun next = run;
        next.text = "there";
        prDrawGlyphs(r, &next, PrVec2{2, 30}, PrDrawPaint{.color = PrColor{0, 0, 0, 1}});
        prDrawPop(r);
    });
    PrDrawWriterPage page = picture.page(PrVec2{40, 40});
    Pdf pdf(&page, 1);
    CHECK(contains(pdf.pageContent(), "/Span<</ActualText(Hi there)>>BDC\nq\n"));
    CHECK(markedContentValid(pdf.pageContent()));
    prFontRelease(font);
}

TEST_CASE("a font's widths are arrays of consecutive glyphs") {
    const PrFont* font = notoSans();
    uint16_t a = prFontCodePointGlyph(font, 'a');
    uint16_t b = prFontCodePointGlyph(font, 'b');
    uint16_t z = prFontCodePointGlyph(font, 'z');
    REQUIRE(b == a + 1);
    PrFontGlyph glyphs[3] = {{a, PrVec2{0, 0}}, {b, PrVec2{6, 0}}, {z, PrVec2{12, 0}}};
    PrFontGlyphRun run{.font = font, .size = 10, .glyphs = glyphs, .glyphCount = 3};
    Picture picture([&](PrDrawRecorder* r) {
        prDrawGlyphs(r, &run, PrVec2{2, 12}, PrDrawPaint{.color = PrColor{0, 0, 0, 1}});
    });
    PrDrawWriterPage page = picture.page(PrVec2{40, 20});
    Pdf pdf(&page, 1);
    String cid = pdf.object(pdf.find("/Subtype /CIDFontType2"));
    CHECK(contains(cid, format("/W [{} [", a)));
    CHECK(contains(cid, format("] {} [", z)));
    CHECK(!contains(cid, format("{} [", b)));
    // A run without text maps its glyphs back through the font's character map.
    String toUnicode = pdf.stream(pdf.referenced(pdf.object(pdf.find("/Subtype /Type0")), "/ToUnicode"));
    CHECK(contains(toUnicode, format("<{:04X}> <0061>", a)));
    CHECK(contains(toUnicode, format("<{:04X}> <007A>", z)));
    prFontRelease(font);
}

TEST_CASE("the outline follows the headings in reading order") {
    Picture picture([](PrDrawRecorder* r) {
        for (uint64_t key = 1; key <= 2; ++key) {
            prDrawPushMark(r, key);
            rect(r, PrRect{0, float(key) * 10, 10, float(key) * 10 + 5}, PrColor{0, 0, 0, 1});
            prDrawPop(r);
        }
    });
    PrDrawWriterPage page = picture.page(PrVec2{40, 40});
    // The section holding the first heading is appended after the second heading, so the nodes' numbers are not the
    // reading order.
    PrSemanticTree* structure = prSemanticTreeCreate(nullptr);
    PrSemanticNodeDesc section = structureDesc(PrSemanticStructure_Sect);
    PrSemanticNode first = prSemanticTreeAppendNode(structure, kPrSemanticRoot, &section);
    PrSemanticNode second = prSemanticTreeAppendNode(structure, kPrSemanticRoot, &section);
    PrSemanticNodeDesc heading = structureDesc(PrSemanticStructure_Hn);
    heading.level = 1;
    heading.title = "Second";
    prSemanticTreeAppendKey(structure, prSemanticTreeAppendNode(structure, second, &heading), 2, {}, 0, PrRect{});
    heading.title = "First";
    prSemanticTreeAppendKey(structure, prSemanticTreeAppendNode(structure, first, &heading), 1, {}, 0, PrRect{});
    Pdf pdf(&page, 1, structure);
    String outline = pdf.object(pdf.referenced(pdf.object(1), "/Outlines"));
    CHECK(contains(pdf.object(pdf.referenced(outline, "/First")), "/Title (First)"));
    CHECK(contains(pdf.object(pdf.referenced(outline, "/Last")), "/Title (Second)"));
    prSemanticTreeDestroy(structure);
}
