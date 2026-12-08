#include "pr/draw_commands.h"
#include "pr/draw_list.h"
#include "pr/draw_select.h"
#include "pr/draw_writer.h"
#include "pr/semantic.h"
#include "pr/string.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// Returns a node of no particular role whose structure type is `type`.
PrSemanticNodeDesc structureDesc(PrSemanticStructure type) {
    PrSemanticNodeDesc desc = prSemanticNodeDescDefault(PrSemanticRole_Generic);
    desc.structure = type;
    return desc;
}

using namespace pr;

String text(PrRawString raw) {
    return String::adopt(raw);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("writer backends are named as a command line spells them") {
    for (PrDrawWriterBackend backend = 0; backend < PrDrawWriterBackend_Count; ++backend)
        CHECK(PrDrawWriterBackend(prBackendFromName(prDrawWriterSelectInterface(),
            prBackendName(prDrawWriterSelectInterface(), backend))) == backend);
    CHECK(PrDrawWriterBackend(prBackendFromName(prDrawWriterSelectInterface(), "SVG")) == PrDrawWriterBackend_Svg);
    CHECK(PrDrawWriterBackend(prBackendFromName(prDrawWriterSelectInterface(), "postscript")) ==
        PrDrawWriterBackend_Count);
    bool any = prBackendIsBuilt(prDrawWriterSelectInterface(), PrDrawWriterBackend_Svg) ||
        prBackendIsBuilt(prDrawWriterSelectInterface(), PrDrawWriterBackend_Pdf);
    CHECK(prBackendIsBuilt(prDrawWriterSelectInterface(), PrDrawWriterBackend_Default) == any);
    PrDrawWriter* writer = nullptr;
    PrStatus status = prDrawWriterCreate(PrDrawWriterBackend_Default, nullptr, &writer);
    CHECK((status == PrStatus_Ok) == any);
    CHECK((writer != nullptr) == any);
    prDrawWriterDestroy(writer);
}

TEST_CASE("marks nest with the other pushes and carry their keys") {
    PrDrawList* list = prDrawListCreate();
    prDrawListPushMark(list, 7);
    prDrawListPushTransformAffine2(list, prAffine2Translate(PrVec2{1, 2}));
    prDrawListRect(list, PrRect{0, 0, 4, 4}, {.color = PrColor{1, 0, 0, 1}});
    prDrawListPopTransform(list);
    CHECK(prDrawListDepth(list) == 1);
    prDrawListPopMark(list);
    CHECK(prDrawListDepth(list) == 0);
    CHECK(text(prDrawListDump(list)) == "push-mark 7\n"
        "push-transform-affine 1 0 0 1 1 2\n"
        "rect 0 0 4 4 color 1 0 0 1\n"
        "pop-transform\n"
        "pop-mark\n");
    // Marks cover nothing.
    PrDrawList* empty = prDrawListCreate();
    prDrawListPushMark(empty, 1);
    prDrawListPopMark(empty);
    CHECK(prRectIsEmpty(prDrawListBounds(empty)));
    prDrawListRelease(empty);
    prDrawListRelease(list);
}

TEST_CASE("commands of any list are bounded as a list of them is") {
    PrDrawList* source = prDrawListCreate();
    prDrawListPushTransformAffine2(source, prAffine2Translate(PrVec2{40, 0}));
    prDrawListRect(source, PrRect{0, 0, 10, 10}, {.color = PrColor{0, 0, 0, 1}});
    prDrawListPushClipRect(source, PrRect{0, 0, 4, 20}, PrDrawEdges_Snapped);
    prDrawListRect(source, PrRect{2, 2, 6, 6}, {.color = PrColor{0, 0, 0, 1}});
    prDrawListPopClip(source);
    prDrawListPopTransform(source);
    PrDrawList* alone = prDrawListCreate();
    prDrawListPushClipRect(alone, PrRect{0, 0, 4, 20}, PrDrawEdges_Snapped);
    prDrawListRect(alone, PrRect{2, 2, 6, 6}, {.color = PrColor{0, 0, 0, 1}});
    prDrawListPopClip(alone);
    PrRect part = prDrawCommandsBounds(prDrawListCommands(source) + 2, 3);
    PrRect whole = prDrawListBounds(alone);
    CHECK(part.left == whole.left);
    CHECK(part.top == whole.top);
    CHECK(part.right == whole.right);
    CHECK(part.bottom == whole.bottom);
    CHECK(prRectIsEmpty(prDrawCommandsBounds(nullptr, 0)));
    prDrawListRelease(source);
    prDrawListRelease(alone);
}

TEST_CASE("a structure holds its nodes and keys in reading order") {
    PrSemanticNodeDesc root = structureDesc(PrSemanticStructure_Document);
    root.language = "en";
    PrSemanticTree* structure = prSemanticTreeCreate(&root);
    PrSemanticNodeDesc heading = structureDesc(PrSemanticStructure_H1);
    heading.title = "Intro";
    PrSemanticNode h1 = prSemanticTreeAppendNode(structure, kPrSemanticRoot, &heading);
    prSemanticTreeAppendKey(structure, h1, 10, {}, PrRect{});
    PrSemanticNodeDesc paragraph = structureDesc(PrSemanticStructure_P);
    PrSemanticNode p = prSemanticTreeAppendNode(structure, kPrSemanticRoot, &paragraph);
    prSemanticTreeAppendKey(structure, p, 11, {}, PrRect{});
    PrSemanticNodeDesc link = structureDesc(PrSemanticStructure_Link);
    link.uri = "https://example.com/";
    PrSemanticNode a = prSemanticTreeAppendNode(structure, p, &link);
    prSemanticTreeAppendKey(structure, a, 12, {}, PrRect{});
    prSemanticTreeAppendKey(structure, p, 13, {}, PrRect{});
    PrSemanticNodeDesc figure = structureDesc(PrSemanticStructure_Figure);
    figure.name = "A chart";
    prSemanticTreeAppendNode(structure, p, &figure);
    CHECK(prSemanticTreeNodeCount(structure) == 5);
    CHECK(prSemanticTreeNodeParent(structure, a) == p);
    CHECK(prSemanticTreeNodeParent(structure, kPrSemanticRoot) == kPrSemanticNodeNone);
    CHECK(prSemanticTreeItemCount(structure, p) == 4);
    CHECK(prSemanticTreeNodeDesc(structure, a).uri == "https://example.com/");
    CHECK(prSemanticStructureHeadingLevel(PrSemanticStructure_H3) == 3);
    CHECK(prSemanticStructureHeadingLevel(PrSemanticStructure_P) == 0);
    CHECK(prSemanticStructureIsLegacy(PrSemanticStructure_Code));
    CHECK(!prSemanticStructureIsLegacy(PrSemanticStructure_Aside));
    CHECK(text(prSemanticTreeDump(structure)) == "generic/Document lang=\"en\"\n"
        "  generic/H1 title=\"Intro\"\n"
        "    key 10\n"
        "  generic/P\n"
        "    key 11\n"
        "    generic/Link uri=\"https://example.com/\"\n"
        "      key 12\n"
        "    key 13\n"
        "    generic/Figure name=\"A chart\"\n");
    prSemanticTreeDestroy(structure);
}
