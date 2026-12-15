// resvg's tests (suite_svg.h), selected as their runner, tools/suite/reftest.py, selects them. A test renders as the
// suite's settings specify (suites/resvg/render.txt).

#include "tools/viewer/suite_svg.h"

#include <algorithm>

namespace viewer {

namespace {

namespace fs = std::filesystem;

constexpr const char* kThirdParty = PR_THIRD_PARTY_DIR;
constexpr const char* kSuites = PR_SUITES_DIR;

// Returns the suite's render settings.
fs::path settingsOf(const char* suite) {
    return fs::path(kSuites) / suite / "render.txt";
}

// Returns every file under `root` with the extension, in path order, excluding `support` and `resources` directories.
std::vector<fs::path> filesUnder(const fs::path& root, const char* extension) {
    std::vector<fs::path> files;
    std::error_code error;
    for (fs::recursive_directory_iterator it(root, error), end; it != end; it.increment(error)) {
        if (error)
            break;
        std::string name = it->path().filename().string();
        if (it->is_directory() && (name == "support" || name == "resources")) {
            it.disable_recursion_pending();
            continue;
        }
        if (it->is_regular_file() && it->path().extension() == extension)
            files.push_back(it->path());
    }
    std::sort(files.begin(), files.end());
    return files;
}

// Returns true if the resvg test's title marks its behavior as undefined. The test's PNG then shows that, rather than
// what the test should draw.
bool undefinedBehavior(const std::string& text) {
    size_t title = text.find("<title>");
    size_t end = text.find("</title>", title);
    return title != std::string::npos && end != std::string::npos &&
        text.substr(title, end - title).find("(UB)") != std::string::npos;
}

// Returns the directory of resvg's tests, fonts and resources, as resvg's repository holds them.
fs::path resvgRoot() {
    return fs::path(kThirdParty) / "resvg" / "crates" / "resvg" / "tests";
}

// Returns resvg's tests, each a document of two inputs: its SVG, and its PNG, resvg's render of it.
std::vector<Document> resvg() {
    std::vector<Document> documents;
    fs::path root = resvgRoot() / "tests";
    for (const fs::path& svg : filesUnder(root, ".svg")) {
        fs::path png = svg;
        png.replace_extension(".png");
        if (!fs::exists(png) || undefinedBehavior(readFile(svg)))
            continue;
        // Each test shows as an image, as its runner draws it (suites/resvg/render.txt), with its text in the suite's
        // fonts.
        Document d{
            fs::relative(svg, root).string(), "the resvg test suite, against its PNG",
            {
                formatInput(Source{.format = Format_Svg, .path = svg, .settings = settingsOf("resvg"), .fitted = true}),
                Input{"resvg PNG", fileSource(png)},
            },
        };
        documents.push_back(std::move(d));
    }
    return documents;
}

} // namespace

std::vector<Collection> svgCollections() {
    std::vector<Collection> collections;
    if (fs::exists(resvgRoot())) {
        Collection collection{"resvg", 500, 500, resvg};
        collection.panes[0] = Pipeline{.input = "SVG"};
        collection.panes[1] = Pipeline{.input = "resvg PNG"};
        collections.push_back(collection);
    }
    return collections;
}

} // namespace viewer
