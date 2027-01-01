#include "pr/compress_select.h"
#include "pr/dom.h"
#include "pr/draw_renderer.h"
#include "pr/draw_select.h"
#include "pr/draw_writer.h"
#include "pr/html.h"
#include "pr/html_page.h"
#include "pr/html_print.h"
#include "pr/image_select.h"
#include "pr/layout_page.h"
#include "pr/string_ops.h"
#include "pr/task_select.h"
#include "pr/text_builtin.h"
#include "pr/texture_cache.h"

#include "html/tests/support/html_test_fetch.h"
#include "tools/harness/harness_clock.h"
#include "tools/harness/harness_textures.h"
#include "tools/harness/test_files.h"
#include "tools/harness/wait.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

// A document with an image, which a test's fetcher serves, and what its pages share: fonts, codecs, and the agent that
// runs them, on a clock of the test's.
struct Printing {
    TestClock clock;
    PrFontSet* fonts = prFontSetCreate(nullptr);
    PrTextShaper* shaper = prTextBuiltinCreate();
    PrTextFont* font = nullptr;
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);
    PrDomAgent* agent = prDomAgentCreate(clock.get(), nullptr);
    Array<uint8_t> png;
    TestFetcher fetcher{clock.get()};

    Printing() {
        String path = format("{}/Tinos-Regular.ttf", PR_FONTS_DIR);
        const PrFont* face = nullptr;
        REQUIRE(prFontCreate(openFile(path), 0, nullptr, &face) == PrStatus_Ok);
        PrFontFaceDescriptor descriptor = prFontFaceDescriptorDefault();
        prFontSetAdd(fonts, &descriptor, face);
        prFontRelease(face);
        PrTextFontDesc fontDesc{.set = fonts, .style = prFontStyleDefault()};
        font = prTextFontCreate(&fontDesc);
        // A 4 by 2 red PNG.
        Array<uint8_t> red(4 * 2 * 4);
        for (uint32_t i = 0; i < red.count(); i += 4) {
            red[i] = 255;
            red[i + 3] = 255;
        }
        PrPixelView pixels{red.data(), 16, {4, 2}};
        size_t size = 0;
        REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, nullptr, 0, &size) == PrStatus_Ok);
        png.resize(uint32_t(size));
        REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, png.data(), size, &size) == PrStatus_Ok);
        fetcher.answer = [this](PrFetchInterceptRequest* request) {
            if (prStringEndsWith(request->desc.url, ".png"))
                fetcher.respondTo(request, PrByteView(png), 200, "image/png");
            else
                fetcher.respondTo(request, "<img id=i src=red.png style='width: 40px'>", 200, "text/html");
        };
    }

    ~Printing() {
        prDomAgentDestroy(agent);
        prImageCodecSetDestroy(images);
        prCompressCodecSetDestroy(compress);
        prTextFontRelease(font);
        prTextShaperDestroy(shaper);
        prFontSetDestroy(fonts);
    }

    // Returns the host of a page that presents with `renderer` and draws its images from `textures`.
    PrHtmlHost host(PrDrawRenderer* PR_NULLABLE renderer, PrTextureCache* PR_NULLABLE textures) {
        PrHtmlHost host = prHtmlHostDefault(clock.get());
        host.agent = agent;
        host.fetcher = fetcher.fetcher;
        host.font = font;
        host.shaper = shaper;
        host.images = images;
        host.renderer = renderer;
        host.textures = textures;
        return host;
    }
};

// What a print job told its host, and the document that the host then wrote.
struct Printed {
    PrDrawRenderer* rasterizer;
    PrStatus status = PrStatus_Count;
    bool written = false;
    String pdf;
};

void writePrint(void* PR_NULLABLE context, PrHtmlPrintJob* job, PrStatus status) {
    Printed& printed = *static_cast<Printed*>(context);
    printed.status = status;
    PrDrawWriterOptions options = prDrawWriterOptionsDefault();
    options.rasterizer = printed.rasterizer;
    PrDrawWriter* writer = nullptr;
    REQUIRE(prDrawWriterCreate(PrDrawWriterBackend_Pdf, &options, &writer) == PrStatus_Ok);
    printed.written = prHtmlPrintJobWrite(job, writer, [](void* PR_NULLABLE out, uint32_t, PrByteView data) {
        static_cast<String*>(out)->append(PrStringView{reinterpret_cast<const char*>(data.data), data.size});
    }, &printed.pdf);
    prDrawWriterDestroy(writer);
    prHtmlPrintJobDestroy(job);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a print job loads its document afresh, and writes it with its images once they arrive in memory") {
    Printing printing;
    // The page that the user sees presents through a renderer that does not render in memory, and its textures are
    // nowhere that a writer reads: its cache has no device. Its document changes after it loads.
    PrTextureCacheDesc shownDesc = prTextureCacheDescDefault(nullptr);
    PrTextureCache* shown = prTextureCacheCreate(&shownDesc);
    PrHtmlHost shownHost = printing.host(nullptr, shown);
    PrHtmlPage* page = prHtmlPageCreate(&shownHost);
    REQUIRE(prHtmlPageNavigate(page, "http://test/page.html") == PrStatus_Ok);
    printing.fetcher.settle(printing.agent);
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(page));
    PrDomElement* image = prDomNodeGetElementById(prDomDocumentAsNode(document), "i");
    REQUIRE(image != nullptr);
    prDomNodeRemove(prDomElementAsNode(image));

    // Such a page cannot be printed as it is.
    PrHtmlPrintJobDesc desc{.host = &shownHost, .url = "http://test/page.html", .paper = prLayoutPageBoxDefault()};
    PrHtmlPrintJob* refused = nullptr;
    CHECK(prHtmlPrintJobCreate(&desc, &refused) == PrStatus_NotAllowed);
    CHECK(refused == nullptr);

    // The print renders in memory, and its cache realizes the images on a pool, whose arrivals wake the agent.
    PrTaskPool* pool = prTaskPoolCreate(PrTaskPoolBackend_Builtin, 1);
    PrTextureCacheDesc texturesDesc = prTextureCacheDescDefault(harnessMemoryDevice());
    texturesDesc.tasks = pool;
    texturesDesc.arrived = [](void* PR_NULLABLE agent) { prDomAgentWake(static_cast<PrDomAgent*>(agent)); };
    texturesDesc.arrivedContext = printing.agent;
    PrTextureCache* textures = prTextureCacheCreate(&texturesDesc);
    PrDrawRenderer* renderer = harnessMemoryRenderer();
    REQUIRE(prDrawRendererRendersInMemory(renderer));
    PrHtmlHost printHost = printing.host(renderer, textures);
    Printed printed{.rasterizer = renderer};
    desc.host = &printHost;
    desc.ready = writePrint;
    desc.readyContext = &printed;
    PrHtmlPrintJob* job = nullptr;
    REQUIRE(prHtmlPrintJobCreate(&desc, &job) == PrStatus_Ok);
    // The job waits on the agent's runs, as a host's event loop runs them, while the pool decodes the image. The clock
    // steps to the agent's next timed task, as the rendering's.
    waitUntil([&] {
        printing.fetcher.settle(printing.agent);
        prDomAgentRun(printing.agent, 0);
        double delay = prDomAgentNextTaskDelay(printing.agent);
        if (delay > 0)
            prClockManualAdvance(printing.clock.get(), delay);
        return printed.status != PrStatus_Count;
    });
    CHECK(printed.status == PrStatus_Ok);
    CHECK(printed.written);
    // The document is the one that loaded, with its image, which the writer read in place on the memory device.
    CHECK(prStringStartsWith(printed.pdf, "%PDF-"));
    CHECK(prStringContains(printed.pdf, "/Subtype /Image"));
    // The page that the user sees is as they left it.
    CHECK(prDomNodeGetElementById(prDomDocumentAsNode(document), "i") == nullptr);

    prHtmlPageDestroy(page);
    prDrawRendererDestroy(renderer);
    prTextureCacheDestroy(textures);
    prTaskPoolDestroy(pool);
    prTextureCacheDestroy(shown);
}

TEST_CASE("a print job that is destroyed before it is ready never tells its host") {
    Printing printing;
    PrHtmlHost host = printing.host(harnessRasterizer(), harnessMemoryTextures());
    Printed printed{.rasterizer = harnessRasterizer()};
    PrHtmlPrintJobDesc desc{
        .host = &host,
        .url = "http://test/page.html",
        .paper = prLayoutPageBoxDefault(),
        .ready = writePrint,
        .readyContext = &printed,
    };
    PrHtmlPrintJob* job = nullptr;
    REQUIRE(prHtmlPrintJobCreate(&desc, &job) == PrStatus_Ok);
    prHtmlPrintJobDestroy(job);
    printing.fetcher.settle(printing.agent);
    prDomAgentRun(printing.agent, 0);
    CHECK(printed.status == PrStatus_Count);
}

TEST_CASE("a print job reads a document that names no charset in the charset that its host gives") {
    Printing printing;
    PrHtmlHost host = printing.host(harnessRasterizer(), harnessMemoryTextures());
    struct Case {
        PrCharset given;
        PrStringView read;
    };
    const Case cases[] = {{PrCharset_None, "windows-1252"}, {PrCharset_Utf8, "UTF-8"}};
    for (const Case& c : cases) {
        CAPTURE(c.read);
        PrHtmlPrintJobDesc desc{
            .host = &host,
            .url = "http://test/page.html",
            .paper = prLayoutPageBoxDefault(),
            .defaultCharset = c.given,
            .ready = [](void* PR_NULLABLE, PrHtmlPrintJob*, PrStatus) {},
        };
        PrHtmlPrintJob* job = nullptr;
        REQUIRE(prHtmlPrintJobCreate(&desc, &job) == PrStatus_Ok);
        printing.fetcher.settle(printing.agent);
        PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(prHtmlPrintJobPage(job)));
        CHECK(prDomDocumentCharacterSet(document) == c.read);
        prHtmlPrintJobDestroy(job);
    }
}
