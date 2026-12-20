// PDFium's pixel tests (suite_pdfium.h), selected as their runner, tools/suite/reftest.py, selects them: each file of
// the tests, outside the tests of XFA forms, that PDFium rendered a page of. A test that PDFium writes as a template
// (`.in`) is the PDF file that the runner expands it into under the build's suites directory, which `./dev.sh viewer`
// expands before the viewer starts, as a run of the suite does. Each test is a document of two inputs: the PDF, every
// page of it, drawn by lib/pdf as its suite renders it (suites/pdfium/render.txt), and the images of its pages that
// PDFium's AGG renderer drew, which the suite compares each page with, shown as pages (pagesPage).

#include "tools/viewer/suite_pdfium.h"

#include "pr/compress_select.h"
#include "pr/image.h"
#include "pr/image_select.h"

#include <algorithm>

namespace viewer {

namespace {

namespace fs = std::filesystem;

constexpr const char* kThirdParty = PR_THIRD_PARTY_DIR;
constexpr const char* kSuites = PR_SUITES_DIR;
constexpr const char* kSuitesBuild = PR_SUITES_BUILD_DIR;

// The directory of the tests that need an XFA build, which the suite leaves out.
constexpr const char* kXfa = "xfa_specific";

fs::path pixelRoot() {
    return fs::path(kThirdParty) / "pdfium" / "testing" / "resources" / "pixel";
}

// Returns PDFium's render of page `page` of the test whose path without its extension is `stem`, on no platform in
// particular, or empty if it has none (reftest.py's pdfium_reference).
fs::path referenceOf(const fs::path& stem, uint32_t page) {
    for (const char* suffix : {"_expected_agg", "_expected"}) {
        fs::path png = stem.string() + suffix + ".pdf." + std::to_string(page) + ".png";
        if (fs::exists(png))
            return png;
    }
    return {};
}

std::vector<Document> tests() {
    std::vector<fs::path> files;
    std::error_code error;
    for (fs::recursive_directory_iterator it(pixelRoot(), error), end; it != end; it.increment(error)) {
        if (error)
            break;
        if (it->is_directory() && it->path().filename() == kXfa) {
            it.disable_recursion_pending();
            continue;
        }
        fs::path extension = it->path().extension();
        if (it->is_regular_file() && (extension == ".in" || extension == ".pdf"))
            files.push_back(it->path());
    }
    std::sort(files.begin(), files.end());

    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);
    PrImageDecoder* decoder = prImageDecoderCreate(images);
    fs::path settings = fs::path(kSuites) / "pdfium" / "render.txt";
    std::vector<Document> documents;
    for (const fs::path& file : files) {
        fs::path stem = fs::path(file).replace_extension();
        // PDFium renders a page at a pixel to the point, so its renders show at the size of the pages they show.
        std::vector<std::pair<fs::path, PrVec2>> pages;
        for (fs::path png; !(png = referenceOf(stem, uint32_t(pages.size()))).empty();) {
            PrUVec2 extent = imageExtent(decoder, png);
            pages.emplace_back(png, PrVec2{float(extent.x) * kCssPxPerPoint, float(extent.y) * kCssPxPerPoint});
        }
        if (pages.empty())
            continue;
        fs::path relative = fs::relative(file, pixelRoot());
        fs::path pdf = file;
        if (file.extension() == ".in")
            pdf = (fs::path(kSuitesBuild) / "pdfium" / relative).replace_extension(".pdf");
        Document d{
            relative.generic_string(), "PDFium's pixel tests, against PDFium's renders",
            {formatInput(fileSource(pdf, settings)), Input{"PDFium pages", pagesPage(pages)}},
        };
        documents.push_back(std::move(d));
    }
    prImageDecoderDestroy(decoder);
    prImageCodecSetDestroy(images);
    prCompressCodecSetDestroy(compress);
    return documents;
}

} // namespace

std::vector<Collection> pdfiumCollections() {
    std::error_code error;
    if (!fs::exists(pixelRoot(), error))
        return {};
    // A US letter page in CSS pixels, the largest page that most of the tests draw.
    Collection collection{"PDFium", 816, 1056, tests};
    collection.panes[0] = Pipeline{.input = "PDF"};
    collection.panes[1] = Pipeline{.input = "PDFium pages"};
    return {collection};
}

} // namespace viewer
