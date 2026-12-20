// Tests of the semantic trees that a pane's panel lists (semantics.h), of the documents that the viewer loads
// (documents.h).

#include "pr/draw_list.h"

#include "tools/harness/harness_clock.h"
#include "tools/harness/harness_textures.h"
#include "tools/harness/wait.h"
#include "tools/viewer/documents.h"
#include "tools/viewer/semantics.h"

#include "tools/harness/test.h"

#include <filesystem>
#include <fstream>

using namespace harness;
using namespace viewer;

namespace {

// The rasterizer that conversions write with: a renderer in memory, as the viewer's reference configuration is, which a
// page printed afresh requires.
Rasterizer inMemory() {
    return Rasterizer{.renderer = harnessRasterizer(), .textures = harnessMemoryTextures()};
}

// Writes `html` to a file of its own, and returns its path.
std::filesystem::path pageFile(const char* name, const char* html) {
    std::filesystem::path path = std::filesystem::temp_directory_path() / name;
    std::ofstream(path) << html;
    return path;
}

// Runs the page and draws it in a 600 by 800 viewport, as the viewer's frames do, until it has loaded.
void drawLoaded(Loaded& page) {
    PrDrawList* list = prDrawListCreate();
    waitUntil([&] {
        update(page, 0);
        prDrawListClear(list);
        draw(page, list, 600, 800, prAppDisplayDefault(), prAppUserPreferencesDefault());
        return loaded(page);
    });
    prDrawListRelease(list);
}

// Returns the first node of the tree in `role`.
PrSemanticNode find(const PrSemanticTree* tree, PrSemanticRole role) {
    PrSemanticQuery query{.role = role, .name = PrStringView{}};
    PrSemanticNode found = kPrSemanticNodeNone;
    prSemanticTreeFind(tree, kPrSemanticRoot, &query, &found);
    return found;
}

const char* kPage = "<title>Semantics</title><style>body { margin: 0 } h1 { margin: 0; height: 40px } a { display: block; height: 20px }"
    "</style><main><h1>Title</h1><p>Some words</p><a href=\"#x\">Onward</a></main>";

} // namespace

TEST_CASE("a page offers its document's tree, with bounds in the viewport, and a point finds the node there") {
    std::shared_ptr<Loaded> page =
        load(fileSource(pageFile("viewer-semantics.html", kPage)), TextBackends{}, Media_Screen, nullptr, nullptr);
    drawLoaded(*page);
    SourceSemantics shown = semantics(*page);
    REQUIRE(shown);
    const PrSemanticTree* tree = shown.tree;
    PrSemanticNode heading = find(tree, PrSemanticRole_Heading);
    PrSemanticNode link = find(tree, PrSemanticRole_Link);
    REQUIRE(heading != kPrSemanticNodeNone);
    REQUIRE(link != kPrSemanticNodeNone);
    PrRect bounds = prSemanticTreeNodeDesc(tree, heading).bounds;
    CHECK(bounds.top == 0);
    CHECK(bounds.bottom == 40);
    CHECK(bounds.right == 600);
    CHECK(semanticLabel(tree, heading) == "heading 1 \"Title\"");
    CHECK(semanticLabel(tree, link) == "link \"Onward\" {focusable}");
    CHECK(prSemanticTreeNodeAt(tree, 0, PrVec2{300, 20}) == heading);

    // The outline lists the root's children and theirs, and a point selects the deepest node there, revealing it.
    SemanticOutline outline;
    outline.show(std::move(shown));
    REQUIRE(outline.tree() != nullptr);
    CHECK_FALSE(outline.rows().empty());
    CHECK(outline.rows()[0].depth == 0);
    uint64_t reveals = outline.reveals();
    PrSemanticNode main = find(outline.tree(), PrSemanticRole_Main);
    REQUIRE(main != kPrSemanticNodeNone);
    outline.setOpen(main, false);
    CHECK(outline.rowOf(heading) < 0);
    CHECK(outline.selectAt(PrVec2{300, 20}) == heading);
    CHECK(outline.selected() == heading);
    CHECK(outline.reveals() == reveals + 1);
    CHECK(outline.rowOf(heading) >= 0);
    CHECK(outline.selectAt(PrVec2{300, 2000}) == kPrSemanticNodeNone);

    // A new tree of the page keeps the selection and the open nodes, by the document's nodes.
    outline.select(link, true);
    outline.setOpen(main, false);
    outline.show(semantics(*page));
    CHECK(outline.selected() == find(outline.tree(), PrSemanticRole_Link));
    CHECK_FALSE(outline.isOpen(find(outline.tree(), PrSemanticRole_Main)));
    outline.clear();
    CHECK(outline.tree() == nullptr);
    CHECK(outline.rows().empty());
    CHECK(outline.selected() == kPrSemanticNodeNone);
}

TEST_CASE("a page's tree follows its scroll, and an action on a node acts on the page") {
    std::shared_ptr<Loaded> page = load(fileSource(pageFile("viewer-semantics-scroll.html",
        "<style>body { margin: 0 } div { height: 2000px }</style><h1>Top</h1><div></div>"
            "<button onclick=\"document.title = 'pressed'\">Go</button>")),
        TextBackends{}, Media_Screen, nullptr, nullptr);
    drawLoaded(*page);
    SourceSemantics before = semantics(*page);
    REQUIRE(before);
    PrRect top = prSemanticTreeNodeDesc(before.tree, find(before.tree, PrSemanticRole_Heading)).bounds;
    CHECK_FALSE(prRectIsEmpty(top));
    scrollTo(*page, PrVec2{0, 10});
    drawLoaded(*page);
    SourceSemantics after = semantics(*page);
    PrRect scrolled = prSemanticTreeNodeDesc(after.tree, find(after.tree, PrSemanticRole_Heading)).bounds;
    CHECK(scrolled.top == top.top - 10);
    PrSemanticNode button = find(after.tree, PrSemanticRole_Button);
    REQUIRE(button != kPrSemanticNodeNone);
    uint64_t key = prSemanticTreeNodeDesc(after.tree, button).key;
    CHECK(act(*page, key, PrSemanticActionFlag_ScrollIntoView, PrStringView{}, prClockNow(systemClock())));
    CHECK_FALSE(act(*page, 0, PrSemanticActionFlag_Press, PrStringView{}, prClockNow(systemClock())));
}

TEST_CASE("a PDF offers its own tree, where its pages show, and an animation none") {
    std::filesystem::path printed = std::filesystem::temp_directory_path() / "viewer-semantics.pdf";
    Source html = fileSource(pageFile("viewer-semantics-pdf.html", kPage));
    ConversionSettings settings{.media = Media_Print, .viewport = PrVec2{600, 800}};
    REQUIRE(convert(html, PrDrawWriterBackend_Pdf, settings, inMemory(), printed) == PrStatus_Ok);
    std::shared_ptr<Loaded> pdf =
        load(writtenSource(printed, PrDrawWriterBackend_Pdf, true), TextBackends{}, Media_Screen, nullptr, nullptr);
    drawLoaded(*pdf);
    // The printed page is tagged, so its tree is its structure, below its document, which the page's title names. The
    // tree is the source's own, shared and placed where the pages show, not copied.
    SourceSemantics shown = semantics(*pdf);
    REQUIRE(shown);
    const PrSemanticTree* tree = shown.tree;
    CHECK(prSemanticTreeNodeDesc(tree, kPrSemanticRoot).name == "Semantics");
    CHECK(shown.owned == nullptr);
    CHECK(semantics(*pdf).tree == tree);
    PrSemanticNode region = find(tree, PrSemanticRole_Region);
    REQUIRE(region != kPrSemanticNodeNone);
    PrSemanticNodeDesc section = prSemanticTreeNodeDesc(tree, region);
    CHECK(prSemanticNodeStructureName(&section) == "Sect");
    PrSemanticNode heading = find(tree, PrSemanticRole_Heading);
    REQUIRE(heading != kPrSemanticNodeNone);
    CHECK(prSemanticTreeNodeDesc(tree, heading).level == 1);
    CHECK(prSemanticTreeNodeParent(tree, heading) == region);
    // Its text shows where its page does: the heading's over the paragraph's and the link's, each found by a point
    // within it.
    CHECK(semanticLabel(tree, heading) == "heading 1 \"Title\"");
    PrSemanticNode link = find(tree, PrSemanticRole_Link);
    REQUIRE(link != kPrSemanticNodeNone);
    CHECK(semanticLabel(tree, link).starts_with("link \"Onward\""));
    PrRect title = shown.bounds(heading);
    PrRect onward = shown.bounds(link);
    REQUIRE_FALSE(prRectIsEmpty(title));
    REQUIRE_FALSE(prRectIsEmpty(onward));
    CHECK(title.bottom <= onward.top);
    for (auto [node, extent] : {std::pair{heading, title}, std::pair{link, onward}}) {
        PrVec2 center{(extent.left + extent.right) / 2, (extent.top + extent.bottom) / 2};
        PrSemanticNode at = shown.nodeAt(center);
        CHECK((at == node || prSemanticTreeNodeParent(tree, at) == node));
    }
    // A window's tree copies it where the window shows the viewport.
    OwnedSemanticTree window(prSemanticTreeCreate(nullptr));
    shown.appendTo(window.get(), kPrSemanticRoot,
        PrSemanticPlacement{.page = 0, .offset = PrVec2{10, 20}, .scale = 2, .clip = PrRect{0, 0, 10000, 10000}});
    PrRect placed = prSemanticTreeNodeExtent(window.get(), find(window.get(), PrSemanticRole_Heading), 0);
    CHECK(placed.left == doctest::Approx(10 + title.left * 2));
    CHECK(placed.top == doctest::Approx(20 + title.top * 2));
    std::shared_ptr<Loaded> lottie = load(fileSource(pageFile("viewer-semantics.json",
        "{\"v\":\"5.7.0\",\"fr\":30,\"ip\":0,\"op\":30,\"w\":100,\"h\":100,\"layers\":[]}")),
        TextBackends{}, Media_Screen, nullptr, nullptr);
    CHECK_FALSE(semantics(*lottie));
    SemanticOutline outline;
    outline.show(semantics(*lottie));
    CHECK(outline.tree() == nullptr);
    CHECK(outline.selectAt(PrVec2{1, 1}) == kPrSemanticNodeNone);
}
