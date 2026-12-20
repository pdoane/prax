// Tests of PDFs as the viewer shows them (source_pdf.h), through its documents (documents.h), and of the pages that
// show images of a PDF's pages beside it (pagesPage).

#include "pr/draw_list.h"

#include "tools/harness/wait.h"
#include "tools/viewer/documents.h"
#include "tools/viewer/source_pdf.h"

#include "tools/harness/test.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

using namespace harness;
using namespace viewer;

namespace {

namespace fs = std::filesystem;

// Writes `text` to a file of its own, and returns its path.
fs::path writeFile(const char* name, const std::string& text) {
    fs::path path = fs::temp_directory_path() / name;
    std::ofstream(path, std::ios::binary) << text;
    return path;
}

// Writes a PDF of a page of 300 by 150 points and a page of 600 by 75 points, each filled green, and returns its path.
// The pages show at 400 by 200 and 800 by 100 CSS pixels.
fs::path twoPages() {
    const char* content = "0 1 0 rg 0 0 600 150 re f";
    std::vector<std::string> objects = {
        "<< /Type /Catalog /Pages 2 0 R >>",
        "<< /Type /Pages /Kids [3 0 R 4 0 R] /Count 2 >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 150] /Contents 5 0 R >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 600 75] /Contents 5 0 R >>",
        "<< /Length " + std::to_string(std::string(content).size()) + " >>\nstream\n" + content + "\nendstream",
    };
    std::string text = "%PDF-1.7\n";
    std::vector<size_t> offsets;
    for (size_t i = 0; i < objects.size(); ++i) {
        offsets.push_back(text.size());
        text += std::to_string(i + 1) + " 0 obj\n" + objects[i] + "\nendobj\n";
    }
    size_t xref = text.size();
    text += "xref\n0 " + std::to_string(objects.size() + 1) + "\n0000000000 65535 f \n";
    for (size_t offset : offsets) {
        char entry[24];
        std::snprintf(entry, sizeof(entry), "%010zu 00000 n \n", offset);
        text += entry;
    }
    text += "trailer\n<< /Size " + std::to_string(objects.size() + 1) + " /Root 1 0 R >>\nstartxref\n" +
        std::to_string(xref) + "\n%%EOF\n";
    return writeFile("viewer-two-pages.pdf", text);
}

// Draws the source in a viewport of `width` by `height`, as the viewer's frames do, until it has loaded. Returns the
// bounds of its last draw.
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

} // namespace

TEST_CASE("a PDF shows its pages down the viewport, centered, and draws only the pages that show") {
    fs::path path = twoPages();
    Source source = fileSource(path);
    CHECK(source.format == Format_Pdf);
    std::shared_ptr<Loaded> pdf = load(source, TextBackends{}, Media_Screen, nullptr, nullptr);
    // The second page is the widest, 800 px, so the stack is wider than the viewport and starts at its left. The first
    // page is centered across it, and the second is the gap below it. A list's bounds reach two pixels past what it
    // draws.
    PrRect drawn = drawLoaded(*pdf, 600, 800);
    CHECK(contentWidth(*pdf) == 800);
    CHECK(drawn.left <= 0);
    CHECK(drawn.right >= 800);
    CHECK(drawn.right <= 802);
    CHECK(drawn.bottom >= 200 + kPageGap + 100);
    CHECK(drawn.bottom <= 200 + kPageGap + 102);
    // The stack scrolls across as far as its width, and not down, since it is shorter than the viewport.
    scrollTo(*pdf, PrVec2{1000, 1000});
    CHECK(scroll(*pdf).x == 200);
    CHECK(scroll(*pdf).y == 0);
    // A short viewport shows the first page alone, and scrolled past it, the second alone.
    scrollTo(*pdf, PrVec2{0, 0});
    drawn = drawLoaded(*pdf, 600, 90);
    CHECK(drawn.left >= 198);
    CHECK(drawn.bottom <= 202);
    scrollTo(*pdf, PrVec2{0, 200 + kPageGap});
    CHECK(scroll(*pdf).y == 200 + kPageGap);
    drawn = drawLoaded(*pdf, 600, 90);
    CHECK(drawn.top >= -2);
    CHECK(drawn.bottom <= 102);
    CHECK(drawn.right >= 800);
}

TEST_CASE("a written PDF shows as a PDF does, and a file that does not open draws nothing, and says why") {
    std::shared_ptr<Loaded> written = load(writtenSource(twoPages(), PrDrawWriterBackend_Pdf, true), TextBackends{},
        Media_Screen, nullptr, nullptr);
    drawLoaded(*written, 600, 800);
    CHECK(contentWidth(*written) == 800);
    CHECK(loadFailure(*written).status == PrStatus_Ok);
    Source broken = fileSource(writeFile("viewer-broken.pdf", "not a PDF"));
    std::shared_ptr<Loaded> nothing = load(broken, TextBackends{}, Media_Screen, nullptr, nullptr);
    drawLoaded(*nothing, 600, 800);
    CHECK(contentWidth(*nothing) == 600);
    CHECK(loadFailure(*nothing).status == PrStatus_InvalidData);
    CHECK(loadFailure(*nothing).reason.starts_with("Not a PDF"));

    // A file encrypted by a handler that lib/pdf does not decrypt says so.
    std::string text = "%PDF-1.7\n1 0 obj\n<< /Type /Catalog >>\nendobj\n2 0 obj\n<< /Filter /Adobe.PubSec /V 4 >>\n"
        "endobj\ntrailer\n<< /Size 3 /Root 1 0 R /Encrypt 2 0 R >>\n%%EOF\n";
    std::shared_ptr<Loaded> sealed = load(fileSource(writeFile("viewer-sealed.pdf", text)), TextBackends{},
        Media_Screen, nullptr, nullptr);
    CHECK(loadFailure(*sealed).status == PrStatus_NotSupported);
    CHECK(loadFailure(*sealed).reason.find("/Adobe.PubSec") != std::string::npos);
}

TEST_CASE("the browser shows a PDF's pages as Prax does, each the PDF of that page alone") {
    fs::path path = twoPages();
    std::vector<std::pair<fs::path, PrVec2>> pages = pdfPageFiles(path, "");
    REQUIRE(pages.size() == 2);
    CHECK(pages[0].second == PrVec2{400, 200});
    CHECK(pages[1].second == PrVec2{800, 100});
    CHECK(pdfPageFiles(path, "") == pages);
    // Each file is a PDF of its page alone.
    for (const auto& [file, extent] : pages) {
        std::shared_ptr<Loaded> page = load(fileSource(file), TextBackends{}, Media_Screen, nullptr, nullptr);
        drawLoaded(*page, 100, 100);
        CHECK(contentWidth(*page) == extent.x);
    }
    // The browser lays them out as the viewer lays out every document's pages (pagesPage).
    CHECK(browserUrl(fileSource(path)) == fileUrl(pagesPage(pages).path));
}

TEST_CASE("Prax converts a PDF page by page") {
    fs::path path = twoPages();
    // Into SVG, a PDF writes a file for each of its pages, which show as its pages do.
    fs::path out = fs::temp_directory_path() / "viewer-two-pages.svg";
    REQUIRE(convert(fileSource(path), PrDrawWriterBackend_Svg, ConversionSettings{}, Rasterizer{}, out) == PrStatus_Ok);
    Source written = writtenSource(out, PrDrawWriterBackend_Svg, true);
    std::shared_ptr<Loaded> pages = load(written, TextBackends{}, Media_Screen, nullptr, nullptr);
    drawLoaded(*pages, 600, 150);
    CHECK(contentWidth(*pages) == 800);
    scrollTo(*pages, PrVec2{1000, 1000});
    CHECK(scroll(*pages).y == 200 + kPageGap + 100 - 150);
}

TEST_CASE("images of a PDF's pages show as the PDF shows its pages") {
    fs::path first = writeFile("viewer-stack-1.svg",
        "<svg xmlns='http://www.w3.org/2000/svg' width='300' height='150'><rect width='300' height='150' "
            "fill='green'/></svg>");
    fs::path second = writeFile("viewer-stack-2.svg",
        "<svg xmlns='http://www.w3.org/2000/svg' width='600' height='75'><rect width='600' height='75' "
            "fill='green'/></svg>");
    Source pages = pagesPage({{first, PrVec2{400, 200}}, {second, PrVec2{800, 100}}});
    std::shared_ptr<Loaded> page = load(pages, TextBackends{}, Media_Screen, nullptr, nullptr);
    std::shared_ptr<Loaded> pdf = load(fileSource(twoPages()), TextBackends{}, Media_Screen, nullptr, nullptr);
    // Both scroll through the same extent: as wide as the widest page, and as tall as the pages and the gap.
    for (Loaded* shown : {page.get(), pdf.get()}) {
        PrRect drawn = drawLoaded(*shown, 600, 150);
        CHECK(drawn.left >= 198);
        CHECK(drawn.right <= 602);
        CHECK(contentWidth(*shown) == 800);
        scrollTo(*shown, PrVec2{1000, 1000});
        CHECK(scroll(*shown).x == 200);
        CHECK(scroll(*shown).y == 200 + kPageGap + 100 - 150);
    }
}

TEST_CASE("a printed page shows its pages in the boxes that its @page rules give") {
    fs::path path = writeFile("viewer-page-size.html", "<style>@page { size: 400px 200px; margin: 0 } html, body "
        "{ margin: 0 } div { height: 50px; background: green }</style><div></div>");
    std::shared_ptr<Loaded> page = load(fileSource(path), TextBackends{}, Media_Print, nullptr, nullptr);
    // The page is centered across the viewport. A list's bounds reach two pixels past what it draws.
    PrRect drawn = drawLoaded(*page, 600, 800);
    CHECK(drawn.left >= 98);
    CHECK(drawn.right <= 502);
    CHECK(drawn.bottom <= 202);
}
