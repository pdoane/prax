// pdf.js's reftests (suite_pdfjs.h), as their runner, tools/suite/reftest.py, selects them, which `./dev.sh viewer`
// lists before the viewer starts, in the build's suites directory, once the pdfjs comparison has captured pdf.js's
// images of their pages: a line for each entry of pdf.js's manifest, its id, its PDF file, the password that opens it
// or nothing, `print` for an entry that draws its pages as they print or nothing, and the image of each of its pages
// from the first, or nothing for a page that the suite does not draw, separated by tabs. Each entry is a document of
// two inputs: the PDF, every page of it, drawn by lib/pdf as its suite renders it (suites/pdfjs/render.txt), and
// pdf.js's images of its pages, which the suite compares each page with, shown as pages (pagesPage). A page without an
// image is blank, so that the images line up with the PDF's pages.

#include "tools/viewer/suite_pdfjs.h"

#include "pr/compress_select.h"
#include "pr/image.h"
#include "pr/image_select.h"

namespace viewer {

namespace {

namespace fs = std::filesystem;

constexpr const char* kSuites = PR_SUITES_DIR;
constexpr const char* kSuitesBuild = PR_SUITES_BUILD_DIR;

fs::path listing() {
    return fs::path(kSuitesBuild) / "pdfjs" / "entries.txt";
}

// Returns the fields of `line`, which tabs separate.
std::vector<std::string> fields(const std::string& line) {
    std::vector<std::string> out;
    for (size_t at = 0;;) {
        size_t tab = line.find('\t', at);
        out.push_back(line.substr(at, tab == std::string::npos ? std::string::npos : tab - at));
        if (tab == std::string::npos)
            return out;
        at = tab + 1;
    }
}

std::vector<Document> entries() {
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* codecs = prImageCodecSetCreateDefault(compress);
    PrImageDecoder* decoder = prImageDecoderCreate(codecs);
    fs::path settings = fs::path(kSuites) / "pdfjs" / "render.txt";
    std::vector<Document> documents;
    std::string text = readFile(listing());
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos)
            end = text.size();
        std::vector<std::string> line = fields(text.substr(at, end - at));
        at = end + 1;
        if (line.size() < 5)
            continue;
        // pdf.js draws a page at a pixel to the point, so its images show at the size of the pages they show. A blank
        // page is the size of the image before it, or before the first image, of the first image.
        std::vector<std::pair<fs::path, PrVec2>> pages;
        PrVec2 shown{0, 0};
        for (size_t i = 4; i < line.size(); ++i) {
            if (!line[i].empty()) {
                PrUVec2 extent = imageExtent(decoder, line[i]);
                shown = PrVec2{float(extent.x) * kCssPxPerPoint, float(extent.y) * kCssPxPerPoint};
                for (std::pair<fs::path, PrVec2>& blank : pages) {
                    if (blank.second.x == 0)
                        blank.second = shown;
                }
            }
            pages.emplace_back(fs::path(line[i]), shown);
        }
        Source pdf = fileSource(line[1], settings);
        pdf.password = line[2];
        pdf.printed = line[3] == "print";
        Document d{
            line[0], "pdf.js's reftests, against pdf.js's images of their pages",
            {formatInput(pdf), Input{"pdf.js pages", pagesPage(pages)}},
        };
        documents.push_back(std::move(d));
    }
    prImageDecoderDestroy(decoder);
    prImageCodecSetDestroy(codecs);
    prCompressCodecSetDestroy(compress);
    return documents;
}

} // namespace

std::vector<Collection> pdfjsCollections() {
    std::error_code error;
    if (!fs::exists(listing(), error))
        return {};
    // A US letter page in CSS pixels, the largest page that most of the tests draw.
    Collection collection{"pdf.js", 816, 1056, entries};
    collection.panes[0] = Pipeline{.input = "PDF"};
    collection.panes[1] = Pipeline{.input = "pdf.js pages"};
    return {collection};
}

} // namespace viewer
