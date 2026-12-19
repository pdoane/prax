// Tests of pages as the viewer shows them (source_html.h), through its documents (documents.h).

#include "pr/draw_list.h"
#include "pr/draw_renderer.h"
#include "pr/time.h"

#include "tools/harness/harness_clock.h"
#include "tools/harness/harness_textures.h"
#include "tools/harness/wait.h"
#include "tools/viewer/documents.h"

#include "tools/harness/test.h"

#include <filesystem>
#include <fstream>

using namespace harness;
using namespace viewer;

namespace {

// Writes `html` to a file of its own, and returns its path.
std::filesystem::path pageFile(const char* name, const char* html) {
    std::filesystem::path path = std::filesystem::temp_directory_path() / name;
    std::ofstream(path) << html;
    return path;
}

// Runs the page and draws it, as the viewer's frames do, until it has loaded or a few seconds pass. Returns the bounds
// of its last draw.
PrRect drawLoaded(Loaded& page) {
    PrDrawList* list = prDrawListCreate();
    waitUntil([&] {
        update(page, 0);
        prDrawListClear(list);
        draw(page, list, 600, 800, prAppDisplayDefault(), prAppUserPreferencesDefault());
        return loaded(page);
    });
    PrRect bounds = prDrawListBounds(list);
    prDrawListRelease(list);
    return bounds;
}

} // namespace

TEST_CASE("a page loads on its own clock and draws for the screen, and for print as sheets down the viewport") {
    std::filesystem::path path = pageFile("viewer-page.html",
        "<style>body { margin: 0 } div { height: 50px; background: green }</style><div></div>");
    Source source = fileSource(path);
    std::shared_ptr<Loaded> screen = load(source, TextBackends{}, Media_Screen, nullptr, nullptr);
    PrRect drawn = drawLoaded(*screen);
    CHECK(loaded(*screen));
    CHECK(drawn.right > 0);
    // A printed page shows on US letter paper, 816 px wide, which reaches past the viewport. A list's bounds reach a
    // pixel past what it draws.
    std::shared_ptr<Loaded> print = load(source, TextBackends{}, Media_Print, nullptr, nullptr);
    drawn = drawLoaded(*print);
    CHECK(loaded(*print));
    CHECK(drawn.right - drawn.left >= 816);
    CHECK(drawn.right - drawn.left <= 818);
    // A printed reference prints the document that the viewer shows, which then shows as it did.
    Reference reference{"Prax PDF", source};
    reference.printed = Printed{.path = std::filesystem::temp_directory_path() / "viewer-page.pdf"};
    std::filesystem::remove(reference.printed.path);
    CHECK(viewer::print(*screen, reference));
    CHECK(std::filesystem::file_size(reference.printed.path) > 0);
    CHECK(drawLoaded(*screen).right - drawLoaded(*screen).left < 816);
}

TEST_CASE("a printed page's images are read in memory from the device of the renderer that presents it") {
    // A red pixel, as a PNG.
    std::filesystem::path path = pageFile("viewer-image.html",
        "<style>body { margin: 0 } img { width: 40px; height: 40px }</style><img src='data:image/png;base64,"
            "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8DwHwAFBQIAX8jx0gAAAABJRU5ErkJggg=='>");
    Source source = fileSource(path);
    // As the viewer's reference configuration presents a page that it prints: a renderer in memory, and its cache.
    PrDrawRenderer* renderer = harnessRasterizer();
    REQUIRE(prDrawRendererRendersInMemory(renderer));
    std::shared_ptr<Loaded> page = load(source, TextBackends{}, Media_Screen, renderer, harnessMemoryTextures());
    drawLoaded(*page);
    REQUIRE(loaded(*page));
    Reference reference{"Prax PDF", source};
    reference.printed = Printed{.path = std::filesystem::temp_directory_path() / "viewer-image.pdf"};
    std::filesystem::remove(reference.printed.path);
    CHECK(viewer::print(*page, reference));
    std::ifstream in(reference.printed.path, std::ios::binary);
    std::string pdf((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(pdf.find("/Subtype /Image") != std::string::npos);
}

TEST_CASE("a page's capture answers what it loads from other origins from the capture's files") {
    // The page's sheet is on the web, and the capture holds a local copy of it, which colors the box green.
    std::filesystem::path path = pageFile("viewer-captured.html",
        "<link rel=stylesheet href='https://example.invalid/sheet.css'><div></div>");
    pageFile("viewer-captured-sheet.css", "body { margin: 0 } div { width: 700px; height: 50px; background: green }");
    std::filesystem::path capture = pageFile("viewer-captured.json",
        "{\"url\": \"about:blank\", \"resources\": [{\"url\": \"https://example.invalid/sheet.css\", "
            "\"file\": \"viewer-captured-sheet.css\", \"type\": \"text/css\"}]}");
    Source source = fileSource(path);
    source.capture = capture;
    std::shared_ptr<Loaded> page = load(source, TextBackends{}, Media_Screen, nullptr, nullptr);
    // The box is wider than the viewport only with the captured sheet.
    CHECK(drawLoaded(*page).right >= 600);
    CHECK(contentWidth(*page) == 700);
}
