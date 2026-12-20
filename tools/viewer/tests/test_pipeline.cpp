// Tests of pipelines (pipeline.h): what each format offers at each stage, reference documents as inputs, the command
// line's names, and Prax's conversions (conversions.h).

#include "pr/draw_list.h"

#include "tools/harness/harness_textures.h"
#include "tools/harness/wait.h"
#include "tools/viewer/conversions.h"
#include "tools/viewer/pipeline.h"

#include "tools/harness/test.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

using namespace harness;
using namespace viewer;

namespace {

// The rasterizer that conversions write with: a renderer in memory, as the viewer's reference configuration is, which a
// page printed afresh requires.
Rasterizer inMemory() {
    return Rasterizer{.renderer = harnessRasterizer(), .textures = harnessMemoryTextures()};
}

namespace fs = std::filesystem;

// Writes `text` to a file of its own, and returns its path.
fs::path writeFile(const char* name, const std::string& text) {
    fs::path path = fs::temp_directory_path() / name;
    std::ofstream(path, std::ios::binary) << text;
    return path;
}

// Returns the names of the stages.
template <typename Stage>
std::vector<std::string> namesOf(const std::vector<Stage>& stages) {
    std::vector<std::string> out;
    for (const Stage& stage : stages)
        out.push_back(stage.name);
    return out;
}

// Returns true if the stages hold one named `name`.
template <typename Stage>
bool offers(const std::vector<Stage>& stages, const char* name) {
    for (const Stage& stage : stages) {
        if (stage.name == name)
            return true;
    }
    return false;
}

// Returns the converter that an input of `format` offers named `name`.
Converter converterOf(Format format, const char* name) {
    for (const Converter& converter : convertersOf(format)) {
        if (converter.name == name)
            return converter;
    }
    return Converter{};
}

// Waits until the conversion is done, and returns whether it is.
bool finished(const Conversion& conversion) {
    waitUntil([&] { return conversion.done(); });
    return conversion.done();
}

// Draws the source in a viewport of `width` by `height` until it has loaded. Returns the bounds of its last draw.
PrRect drawLoaded(Loaded& source, float width, float height) {
    PrDrawList* list = prDrawListCreate();
    waitUntil([&] {
        update(source, 0);
        prDrawListClear(list);
        draw(source, list, width, height, prAppDisplayDefault(), prAppUserPreferencesDefault());
        return loaded(source);
    });
    PrRect bounds = prDrawListBounds(list);
    prDrawListRelease(list);
    return bounds;
}

// A Lottie animation of 100 by 100 pixels, a green square filling it.
constexpr const char* kSquare = R"({"v": "5.7.0", "w": 100, "h": 100, "fr": 30, "ip": 0, "op": 30, "layers": [{"ty": 4,
    "ip": 0, "op": 30, "st": 0, "ks": {}, "shapes": [{"ty": "rc", "p": {"k": [50, 50]}, "s": {"k": [100, 100]},
    "r": {"k": 0}}, {"ty": "fl", "c": {"k": [0, 0.5, 0, 1]}, "o": {"k": 100}}]}]})";

} // namespace

TEST_CASE("each format offers the converters and renderers that take it") {
    struct Offers {
        Source source;
        std::vector<std::string> converters;
        bool browser;
    };
    const std::vector<std::string> prax = {"None", "Prax → PDF", "Prax → PDF/A", "Prax → SVG"};
    const std::vector<std::string> printed = {"None", "Prax → PDF", "Prax → PDF/A", "Prax → SVG", "Browser → PDF"};
    const Offers formats[] = {
        {fileSource("page.html"), printed, true},
        {fileSource("page.md"), prax, false},
        {fileSource("drawing.svg"), printed, true},
        {fileSource("animation.json"), prax, false},
        {fileSource("document.pdf"), prax, true},
        {fileSource("image.png"), prax, true},
    };
    for (const Offers& expected : formats) {
        Format format = expected.source.format;
        CAPTURE(expected.source.path.string());
        CHECK(namesOf(convertersOf(format)) == expected.converters);
        CHECK(converterOf(format, "Prax → PDF/A").archival);
        CHECK(!converterOf(format, "Prax → PDF").archival);
        std::vector<Renderer> renderers = renderersOf(format, Converter{.output = format});
        REQUIRE(!renderers.empty());
        CHECK(renderers[0].name == "Prax");
        CHECK(offers(renderers, "Browser") == expected.browser);
        // Only an animation offers the players, where they are fetched.
        for (const Renderer& renderer : renderers)
            CHECK((renderer.kind == RendererKind_Player) <= (format == Format_Lottie));
        // A conversion's output renders by its own format: Prax and the browser show PDF and SVG.
        for (const char* converter : {"Prax → PDF", "Prax → PDF/A", "Prax → SVG"})
            CHECK(namesOf(renderersOf(format, converterOf(format, converter))) ==
                std::vector<std::string>{"Prax", "Browser"});
    }
}

TEST_CASE("a document's inputs each offer as their own formats do") {
    Document document{"sample", "", {formatInput(fileSource("sample.pdf"))}};
    CHECK(inputsOf(document) == std::vector<std::string>{"PDF"});
    // A document of one input names no input in its pipelines' names.
    CHECK(pipelineName(document, resolve(document, Pipeline{}, Pipeline{})) == "Prax");
    document.inputs.push_back(Input{"PDFium pages", fileSource("pdfium.png")});
    document.inputs.push_back(formatInput(fileSource("example.md")));
    CHECK(inputsOf(document) == std::vector<std::string>{"PDF", "PDFium pages", "Markdown"});
    CHECK(document.inputs[1].source.format == Format_Image);

    // Each input goes through the pipelines that its format offers: the image converts and shows in the browser, which
    // does not print it, and the Markdown page has no browser, though its PDF has.
    Resolved image = resolve(document,
        Pipeline{.input = "pdfium-pages", .converter = "prax-svg", .renderer = "browser"}, Pipeline{});
    CHECK(image.input == 1);
    CHECK(image.converter.name == "Prax → SVG");
    CHECK(image.renderer.kind == RendererKind_Browser);
    CHECK(pipelineName(document, image) == "PDFium pages → Prax → SVG → Browser");
    CHECK(resolve(document, Pipeline{.input = "PDFium pages", .converter = "Browser → PDF"}, Pipeline{})
        .converter.name == "None");
    Resolved markdown = resolve(document, Pipeline{.input = "markdown", .renderer = "Browser"}, Pipeline{});
    CHECK(markdown.input == 2);
    CHECK(markdown.renderer.name == "Prax");
    CHECK(resolve(document, Pipeline{.input = "markdown", .converter = "prax-pdf", .renderer = "Browser"},
        Pipeline{}).renderer.name == "Browser");
    // A pipeline that names no input shows the first.
    CHECK(resolve(document, Pipeline{}, Pipeline{}).input == 0);
    CHECK(pipelineName(document, resolve(document, Pipeline{}, Pipeline{})) == "PDF → Prax");

    // Prax converts any input as it converts any file of its format.
    Source page = fileSource(writeFile("viewer-reference.html",
        "<style>body { margin: 0 } div { height: 50px; background: green }</style><div></div>"));
    Document reftest{"test", "", {Input{"Test", fileSource("test.html")}, Input{"Reference", page}}};
    Resolved converted = resolve(reftest, Pipeline{.input = "reference", .converter = "prax-pdf"}, Pipeline{});
    const Source& input = reftest.inputs[converted.input].source;
    CHECK(input == page);
    fs::path out = fs::temp_directory_path() / "viewer-reference.pdf";
    REQUIRE(convert(input, PrDrawWriterBackend_Pdf, ConversionSettings{.media = Media_Print}, inMemory(), out) ==
        PrStatus_Ok);
    std::shared_ptr<Loaded> shown = load(writtenSource(out, PrDrawWriterBackend_Pdf, true), TextBackends{},
        Media_Screen, nullptr, nullptr);
    CHECK(drawLoaded(*shown, 600, 800).right >= 816);
}

TEST_CASE("a pane shows what it chose where the document offers it, and else the collection's pipeline") {
    Document document{
        "sample", "", {Input{"Test", fileSource("sample.html")}, Input{"Reference", fileSource("reference.png")}},
    };
    Pipeline fallback{.converter = "Prax → PDF"};

    // Names match as file names.
    Resolved chosen = resolve(document, Pipeline{.input = "reference", .renderer = "browser"}, fallback);
    CHECK(chosen.input == 1);
    CHECK(chosen.converter.name == "None");
    CHECK(chosen.renderer.kind == RendererKind_Browser);
    CHECK(pipelineName(document, chosen) == "Reference → Browser");

    // A stage that the document does not offer falls back to the collection's, and then to the first offered.
    Resolved fellBack = resolve(document, Pipeline{
        .input = "PDFium",
        .converter = "Skia → PDF",
        .renderer = "PDFium",
    }, fallback);
    CHECK(fellBack.input == 0);
    CHECK(fellBack.converter.name == "Prax → PDF");
    CHECK(fellBack.renderer.name == "Prax");
    CHECK(pipelineName(document, fellBack) == "Test → Prax → PDF → Prax");
}

TEST_CASE("the command line names a pipeline by its stages") {
    Pipeline pipeline;
    REQUIRE(parsePipeline("prax", &pipeline));
    CHECK(pipeline.input.empty());
    CHECK(pipeline.converter == "None");
    CHECK(pipeline.renderer == "prax");
    REQUIRE(parsePipeline("prax-pdf/browser", &pipeline));
    CHECK(pipeline.input.empty());
    CHECK(pipeline.converter == "prax-pdf");
    CHECK(pipeline.renderer == "browser");
    // Two stages are an input and a renderer unless the first is a converter.
    REQUIRE(parsePipeline("pdfium-pages/prax", &pipeline));
    CHECK(pipeline.input == "pdfium-pages");
    CHECK(pipeline.converter == "None");
    REQUIRE(parsePipeline("reference/prax-svg/browser", &pipeline));
    CHECK(pipeline.input == "reference");
    CHECK(pipeline.converter == "prax-svg");
    CHECK(!parsePipeline("", &pipeline));
    CHECK(!parsePipeline("prax-pdf//prax", &pipeline));
    CHECK(!parsePipeline("a/b/c", &pipeline));
    CHECK(!parsePipeline("document/none/prax/prax", &pipeline));
    CHECK(fileNameOf("Prax → PDF") == "prax-pdf");
    CHECK(fileNameOf("lottie-ios (Core Animation)") == "lottie-ios-core-animation");
}

TEST_CASE("Prax converts a Lottie animation into an SVG that renders") {
    Source animation = fileSource(writeFile("viewer-square.json", kSquare));
    Converter svg = converterOf(Format_Lottie, "Prax → SVG");
    CHECK(svg.kind == ConverterKind_Prax);
    // The animation converts into one page of its viewport, where it is fitted and centered.
    ConversionSettings settings{.time = 0.5, .viewport = PrVec2{200, 100}};
    fs::path out = fs::temp_directory_path() / "viewer-square.svg";
    REQUIRE(convert(animation, PrDrawWriterBackend_Svg, settings, inMemory(), out) == PrStatus_Ok);
    std::string text = readFile(out);
    CHECK(text.find("<svg") != std::string::npos);
    CHECK(text.find("width=\"200\"") != std::string::npos);
    Source written = writtenSource(out, PrDrawWriterBackend_Svg, convertsPaged(Format_Lottie, Media_Screen));
    CHECK(written.format == Format_Svg);
    CHECK(written.path == out);
    // Prax renders the SVG as a document, and the browser shows its file.
    std::shared_ptr<Loaded> rendered = load(written, TextBackends{}, Media_Screen, nullptr, nullptr);
    PrRect drawn = drawLoaded(*rendered, 200, 100);
    CHECK(loaded(*rendered));
    CHECK(drawn.right >= 200);
    CHECK(drawn.bottom >= 100);
    CHECK(browserUrl(written) == fileUrl(out));
}

TEST_CASE("a conversion is made once for its input, converter and settings") {
    Source animation = fileSource(writeFile("viewer-cached.json", kSquare));
    Converter pdf = converterOf(Format_Lottie, "Prax → PDF");
    Conversions conversions{inMemory()};
    ConversionSettings settings{.time = 0, .viewport = PrVec2{100, 100}};
    std::shared_ptr<Conversion> first = conversions.get(animation, pdf, settings);
    REQUIRE(finished(*first));
    CHECK(first->status() == PrStatus_Ok);
    CHECK(fs::exists(first->path()));
    CHECK(first->output().format == Format_Pdf);
    // The same request, and one whose settings the format does not read, return the conversion made. Its file is not
    // written again.
    fs::remove(first->path());
    CHECK(conversions.get(animation, pdf, settings) == first);
    ConversionSettings unread = settings;
    unread.media = Media_Screen;
    CHECK(conversions.get(animation, pdf, unread) == first);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(!fs::exists(first->path()));
    // Another time of the animation, or another converter, is another conversion.
    ConversionSettings later = settings;
    later.time = 0.5;
    std::shared_ptr<Conversion> other = conversions.get(animation, pdf, later);
    CHECK(other != first);
    CHECK(other->path() != first->path());
    std::shared_ptr<Conversion> svg = conversions.get(animation, converterOf(Format_Lottie, "Prax → SVG"), settings);
    CHECK(svg != first);
    REQUIRE(finished(*other));
    REQUIRE(finished(*svg));
    CHECK(fs::exists(other->path()));
    // The browser's conversion is its caller's to make.
    Source page = fileSource(writeFile("viewer-browser.html", "<p>page</p>"));
    Converter printed = converterOf(Format_Html, "Browser → PDF");
    bool created = false;
    std::shared_ptr<Conversion> browser = conversions.get(page, printed, settings, &created);
    CHECK(created);
    CHECK(!browser->done());
    CHECK(conversions.get(page, printed, settings, &created) == browser);
    CHECK(!created);
    browser->finish(PrStatus_Cancelled);
}
