#include "pr/raw_string.h"
#include "pr/semantic.h"
#include "pr/ui.h"

#include "tools/harness/ui_fixture.h"

using namespace harness;

namespace pr_impl {

namespace {

// Returns the tree of what the committed round declared.
PrSemanticTree* treeOf(UiFixture& f) {
    PrSemanticTree* tree = prSemanticTreeCreate(nullptr);
    prUiSemanticAppend(f.ui, kPrUiViewportMain, tree, kPrSemanticRoot);
    return tree;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("ui semantic: what nodes declare forms a tree, with the bounds, keys and states that the context knows") {
    UiFixture f;
    PrLayoutNode toolbar = kPrLayoutNodeNone;
    PrLayoutNode button = kPrLayoutNodeNone;
    f.build = [&] {
        toolbar = f.box(f.root, 0, 0, 400, 40);
        PrSemanticNodeDesc bar = prSemanticNodeDescDefault(PrSemanticRole_Toolbar);
        bar.name = "Main";
        prUiSetSemantics(f.ui, toolbar, &bar);
        // A node that declares nothing passes what is below it to the node above.
        PrLayoutNode group = f.box(toolbar, 10, 5, 120, 30);
        button = f.box(group, 0, 0, 80, 30, PrUiFlag_Pressable | PrUiFlag_Focusable);
        prLayoutTreeFrameText(f.tree, button, 0, "Save");
        PrSemanticNodeDesc save = prSemanticNodeDescDefault(PrSemanticRole_Button);
        save.actions = PrSemanticActionFlag_Press;
        prUiSetSemantics(f.ui, button, &save);
        PrLayoutNode off = f.box(toolbar, 200, 5, 80, 30, PrUiFlag_Pressable | PrUiFlag_Disabled);
        PrSemanticNodeDesc print = prSemanticNodeDescDefault(PrSemanticRole_Button);
        print.name = "Print";
        prUiSetSemantics(f.ui, off, &print);
    };
    f.frame();
    PrSemanticTree* tree = treeOf(f);
    REQUIRE(prSemanticTreeItemCount(tree, kPrSemanticRoot) == 1);
    PrSemanticNode bar = prSemanticTreeItem(tree, kPrSemanticRoot, 0).node;
    CHECK(prSemanticTreeNodeDesc(tree, bar).role == PrSemanticRole_Toolbar);
    CHECK(prSemanticTreeNodeDesc(tree, bar).name == "Main");
    REQUIRE(prSemanticTreeItemCount(tree, bar) == 2);
    PrSemanticNodeDesc save = prSemanticTreeNodeDesc(tree, prSemanticTreeItem(tree, bar, 0).node);
    CHECK(save.role == PrSemanticRole_Button);
    // A button that names nothing takes its name from its text.
    CHECK(save.name == "Save");
    CHECK(save.states == PrSemanticStateFlag_Focusable);
    CHECK(save.actions == PrSemanticActionFlag_Press);
    CHECK(save.bounds == PrRect{10, 5, 90, 35});
    CHECK(save.key == uint64_t(button));
    PrSemanticNodeDesc print = prSemanticTreeNodeDesc(tree, prSemanticTreeItem(tree, bar, 1).node);
    CHECK(print.name == "Print");
    CHECK((print.states & PrSemanticStateFlag_Disabled) != 0);
    prSemanticTreeDestroy(tree);

    // A node declares only in the rounds that declare it.
    f.build = [&] { toolbar = f.box(f.root, 0, 0, 400, 40); };
    f.frame();
    tree = treeOf(f);
    CHECK(prSemanticTreeItemCount(tree, kPrSemanticRoot) == 0);
    prSemanticTreeDestroy(tree);
}

TEST_CASE("ui semantic: an action reaches its node in the next round, as a user's input would") {
    UiFixture f;
    PrLayoutNode button = kPrLayoutNodeNone;
    PrLayoutNode field = kPrLayoutNodeNone;
    bool clicked = false;
    f.build = [&] {
        button = f.box(f.root, 10, 10, 80, 30, PrUiFlag_Pressable | PrUiFlag_Focusable);
        PrSemanticNodeDesc save = prSemanticNodeDescDefault(PrSemanticRole_Button);
        save.name = "Save";
        prUiSetSemantics(f.ui, button, &save);
        clicked = clicked || prUiClicked(f.ui, button, 0);
        field = f.box(f.root, 10, 60, 200, 30, PrUiFlag_Focusable);
        PrSemanticNodeDesc text = prSemanticNodeDescDefault(PrSemanticRole_Textbox);
        prUiSetSemantics(f.ui, field, &text);
    };
    f.frame();
    CHECK(prUiSemanticAct(f.ui, uint64_t(button), PrSemanticActionFlag_Press, ""));
    f.frame();
    CHECK(clicked);
    CHECK(prUiSemanticAct(f.ui, uint64_t(field), PrSemanticActionFlag_Focus, ""));
    f.frame();
    CHECK(prUiIsFocused(f.ui, field));
    // A key that names no node of the committed round does nothing.
    CHECK(!prUiSemanticAct(f.ui, 0, PrSemanticActionFlag_Press, ""));
    CHECK(!prUiSemanticAct(f.ui, uint64_t(f.root), PrSemanticActionFlag_Press, ""));
}

TEST_CASE("ui semantic: a window of one context describes the context, and acts by the addresses of its tree") {
    UiFixture f;
    PrLayoutNode button = kPrLayoutNodeNone;
    bool clicked = false;
    f.build = [&] {
        button = f.box(f.root, 10, 10, 80, 30, PrUiFlag_Pressable);
        PrSemanticNodeDesc save = prSemanticNodeDescDefault(PrSemanticRole_Button);
        save.name = "Save";
        prUiSetSemantics(f.ui, button, &save);
        clicked = clicked || prUiClicked(f.ui, button, 0);
    };
    f.frame();
    PrRawString dump{};
    prUiWindowSemantics(f.ui, [](void* PR_NULLABLE context, const PrSemanticTree* PR_NULLABLE tree) {
        REQUIRE(tree != nullptr);
        *static_cast<PrRawString*>(context) = prSemanticTreeDump(tree);
    }, &dump);
    String expected = format("application\n  button name=\"Save\" bounds=10,10,90,40 key={}\n", uint64_t(button));
    CHECK(String(prRawStringView(&dump)) == expected);
    prRawStringReset(&dump);
    // The context embeds no other producer, so an address through a scope names none of its nodes.
    PrSemanticAddress scoped{.scopes = {1}, .scopeCount = 1, .key = uint64_t(button)};
    auto acted = [](void* PR_NULLABLE context, bool did) { *static_cast<bool*>(context) = did; };
    bool did = true;
    prUiWindowAct(f.ui, &scoped, PrSemanticActionFlag_Press, "", acted, &did);
    CHECK_FALSE(did);
    PrSemanticAddress address{.key = uint64_t(button)};
    prUiWindowAct(f.ui, &address, PrSemanticActionFlag_Press, "", acted, &did);
    CHECK(did);
    f.frame();
    CHECK(clicked);
}

TEST_CASE("ui semantic: a declaration keeps copies of its strings, which later declarations leave as they were") {
    UiFixture f;
    f.build = [&] {
        // The caller's strings live only for the declaration.
        char language[] = "fr";
        char uri[] = "https://example.com/";
        PrLayoutNode link = f.box(f.root, 0, 0, 80, 20);
        PrSemanticNodeDesc desc = prSemanticNodeDescDefault(PrSemanticRole_Link);
        desc.name = "Ok";
        desc.language = language;
        desc.uri = uri;
        prUiSetSemantics(f.ui, link, &desc);
        language[0] = uri[0] = 'x';
        // More declarations than the context's table held grow it, which moves the declarations in it.
        for (uint32_t i = 0; i < 64; ++i) {
            PrLayoutNode item = f.box(f.root, 0, 30, 10, 10);
            PrSemanticNodeDesc other = prSemanticNodeDescDefault(PrSemanticRole_Button);
            other.name = "Go";
            prUiSetSemantics(f.ui, item, &other);
        }
    };
    f.frame();
    PrSemanticTree* tree = treeOf(f);
    PrSemanticNodeDesc link = prSemanticTreeNodeDesc(tree, prSemanticTreeItem(tree, kPrSemanticRoot, 0).node);
    CHECK(link.role == PrSemanticRole_Link);
    CHECK(link.name == "Ok");
    CHECK(link.language == "fr");
    CHECK(link.uri == "https://example.com/");
    prSemanticTreeDestroy(tree);
}
