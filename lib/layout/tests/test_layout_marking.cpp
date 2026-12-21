// Marks: a paint that marks content labels each text fragment's glyphs and each replaced box's content with its node's
// key, and gives each glyph run its text.

#include "pr/string_ops.h"

#include "layout/tests/layout_fixture.h"

namespace pr_impl {

namespace {

// A glyph run as a paint recorded it, with the key of the mark around it.
struct MarkedRun {
    uint64_t key;
    String text;
    Array<uint32_t> clusters;
};

void appendRuns(PrDrawItems items, Array<uint64_t>& keys, Array<MarkedRun>& out, uint32_t& marks) {
    for (PrDrawItem item : items) {
        PrDrawItemKind kind = prDrawItemKind(item);
        if (kind == PrDrawItemKind_Embed) {
            appendRuns(prDrawPictureItems(prDrawItemEmbed(item)->picture), keys, out, marks);
        } else if (kind == PrDrawItemKind_Mark) {
            keys.push(prDrawItemMark(item));
            ++marks;
            appendRuns(prDrawItemChildren(item), keys, out, marks);
            keys.pop();
        } else if (prDrawItemIsScope(item)) {
            appendRuns(prDrawItemChildren(item), keys, out, marks);
        } else if (kind == PrDrawItemKind_Glyphs) {
            const PrFontGlyphRun& glyphs = prDrawItemGlyphs(item)->run;
            MarkedRun run{keys.isEmpty() ? 0 : keys.last(), {}, {}};
            if (glyphs.text.data != nullptr)
                run.text.assign(glyphs.text);
            if (glyphs.clusters != nullptr)
                run.clusters.append(glyphs.clusters, glyphs.glyphCount);
            out.push(move(run));
        }
    }
}

Array<MarkedRun> paintedRuns(Fixture& f, uint32_t* marks) {
    Painting painted = paintTree(f.tree);
    Array<uint64_t> keys;
    Array<MarkedRun> runs;
    *marks = 0;
    appendRuns(prDrawPictureItems(painted.picture), keys, runs, *marks);
    return runs;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a paint marks text by its node's key only when the tree marks content") {
    Fixture f;
    PrLayoutFontStyle font = prLayoutFontStyleDefault();
    font.font = f.textFont(20);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block(), nullptr, nullptr, &font);
    PrLayoutNode text = f.text(root, "Hello\nworld");
    prLayoutNodeSetKey(f.tree, text, 42);
    f.layout(px(800, 600));
    uint32_t marks = 0;
    Array<MarkedRun> runs = paintedRuns(f, &marks);
    REQUIRE(!runs.isEmpty());
    CHECK(marks == 0);
    CHECK(runs[0].text.isEmpty());
    CHECK(runs[0].clusters.isEmpty());

    prLayoutTreeSetMarking(f.tree, PrLayoutMarking_Content);
    CHECK(prLayoutTreeMarking(f.tree) == PrLayoutMarking_Content);
    runs = paintedRuns(f, &marks);
    REQUIRE(runs.count() == 1);
    CHECK(marks == 1);
    CHECK(runs[0].key == 42);
    CHECK(runs[0].text == "Hello world");
    const uint32_t clusters[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    CHECK(runs[0].clusters == Array<uint32_t>(clusters));
    CHECK(verified(f.tree));

    prLayoutTreeSetMarking(f.tree, PrLayoutMarking_None);
    runs = paintedRuns(f, &marks);
    CHECK(marks == 0);
}

TEST_CASE("each line of a marked text node is its own mark, with the text of that line") {
    Fixture f;
    PrLayoutFontStyle font = prLayoutFontStyleDefault();
    font.font = f.textFont(20);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block(), nullptr, nullptr, &font);
    PrLayoutNode text = f.text(root, "alpha beta gamma delta");
    prLayoutNodeSetKey(f.tree, text, 7);
    prLayoutTreeSetMarking(f.tree, PrLayoutMarking_Content);
    f.layout(px(80, 600));
    uint32_t marks = 0;
    Array<MarkedRun> runs = paintedRuns(f, &marks);
    REQUIRE(runs.count() >= 2);
    CHECK(marks == runs.count());
    String joined;
    for (const MarkedRun& run : runs) {
        CHECK(run.key == 7);
        joined.append(run.text);
    }
    CHECK(prStringStartsWith(joined, "alpha"));
    CHECK(prStringContains(joined, "delta"));
}
