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
        // A button's children are part of it, so an image in it adds no node.
        PrLayoutNode icon = f.box(button, 0, 0, 10, 10);
        PrSemanticNodeDesc image = prSemanticNodeDescDefault(PrSemanticRole_Image);
        image.name = "Disk";
        prUiSetSemantics(f.ui, icon, &image);
        PrLayoutNode off = f.box(toolbar, 200, 5, 80, 30, PrUiFlag_Pressable | PrUiFlag_Focusable | PrUiFlag_Disabled);
        PrSemanticNodeDesc print = prSemanticNodeDescDefault(PrSemanticRole_Button);
        print.name = "Print";
        print.actions = PrSemanticActionFlag_Press;
        prUiSetSemantics(f.ui, off, &print);
        // A hidden node adds nothing, neither its text nor what its descendants declare.
        PrLayoutNode shown = f.box(toolbar, 300, 5, 80, 30);
        prLayoutTreeFrameText(f.tree, shown, 0, "Shown");
        prUiHideSemantics(f.ui, shown);
        PrLayoutNode within = f.box(shown, 0, 0, 10, 10);
        prUiSetSemantics(f.ui, within, &image);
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
    CHECK(save.key == prUiSemanticId(f.ui, button));
    // Its text and the image in it are part of it, as its name.
    CHECK(prSemanticTreeItemCount(tree, prSemanticTreeItem(tree, bar, 0).node) == 0);
    PrSemanticNodeDesc print = prSemanticTreeNodeDesc(tree, prSemanticTreeItem(tree, bar, 1).node);
    CHECK(print.name == "Print");
    CHECK((print.states & PrSemanticStateFlag_Disabled) != 0);
    // A disabled node takes no focus and does none of its actions, so it declares neither.
    CHECK((print.states & PrSemanticStateFlag_Focusable) == 0);
    CHECK(print.actions == 0);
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
    CHECK(prUiSemanticAct(f.ui, prUiSemanticId(f.ui, button), PrSemanticActionFlag_Press, ""));
    f.frame();
    CHECK(clicked);
    CHECK(prUiSemanticAct(f.ui, prUiSemanticId(f.ui, field), PrSemanticActionFlag_Focus, ""));
    f.frame();
    CHECK(prUiIsFocused(f.ui, field));
    // A key that names no node of the committed round does nothing.
    CHECK(!prUiSemanticAct(f.ui, 0, PrSemanticActionFlag_Press, ""));
    CHECK(!prUiSemanticAct(f.ui, prUiSemanticId(f.ui, f.root), PrSemanticActionFlag_Press, ""));
}

TEST_CASE("ui semantic: a node keeps its id as layout makes it again, by its key or its place among its siblings") {
    UiFixture f;
    bool shown = true;
    bool after = false;
    PrLayoutNode keyed = kPrLayoutNodeNone;
    PrLayoutNode unkeyed = kPrLayoutNodeNone;
    bool clicked = false;
    f.build = [&] {
        if (shown) {
            keyed = f.box(f.root, 10, 10, 80, 30, PrUiFlag_Pressable, 1);
            PrSemanticNodeDesc save = prSemanticNodeDescDefault(PrSemanticRole_Button);
            prUiSetSemantics(f.ui, keyed, &save);
            clicked = clicked || prUiClicked(f.ui, keyed, 0);
        }
        unkeyed = f.box(f.root, 10, 60, 80, 30);
        // A keyed sibling after the unkeyed node leaves its place among the siblings.
        if (after)
            f.box(f.root, 200, 10, 20, 20, 0, 7);
        PrSemanticNodeDesc image = prSemanticNodeDescDefault(PrSemanticRole_Image);
        prUiSetSemantics(f.ui, unkeyed, &image);
    };
    f.frame();
    uint64_t keyedId = prUiSemanticId(f.ui, keyed);
    uint64_t unkeyedId = prUiSemanticId(f.ui, unkeyed);
    CHECK(keyedId != 0);
    CHECK(unkeyedId != 0);
    CHECK(keyedId != unkeyedId);
    // The keyed node goes, and comes back as a new node of layout.
    PrLayoutNode was = keyed;
    shown = false;
    f.frame();
    shown = true;
    after = true;
    f.frame();
    CHECK(keyed != was);
    CHECK(prUiSemanticId(f.ui, keyed) == keyedId);
    CHECK(prUiSemanticId(f.ui, unkeyed) == unkeyedId);
    CHECK(prUiSemanticAct(f.ui, keyedId, PrSemanticActionFlag_Press, ""));
    f.frame();
    CHECK(clicked);
    CHECK(!prUiSemanticAct(f.ui, 0, PrSemanticActionFlag_Press, ""));
}

TEST_CASE("ui semantic: a combobox expands and collapses by the keys that open and close its list") {
    UiFixture f;
    PrLayoutNode field = kPrLayoutNodeNone;
    bool opened = false;
    bool closed = false;
    bool clicked = false;
    f.build = [&] {
        field = f.box(f.root, 10, 10, 200, 30, PrUiFlag_Focusable | PrUiFlag_Pressable);
        PrSemanticNodeDesc combobox = prSemanticNodeDescDefault(PrSemanticRole_Combobox);
        prUiSetSemantics(f.ui, field, &combobox);
        opened = prUiKeyPressed(f.ui, field, PrAppKey_Down, PrAppModifierFlag_Alt) || opened;
        closed = prUiKeyPressed(f.ui, field, PrAppKey_Up, PrAppModifierFlag_Alt) || closed;
        clicked = prUiClicked(f.ui, field, 0) || clicked;
    };
    f.frame();
    CHECK(prUiSemanticAct(f.ui, prUiSemanticId(f.ui, field), PrSemanticActionFlag_Expand, ""));
    f.frame();
    CHECK(opened);
    CHECK(!closed);
    CHECK(prUiIsFocused(f.ui, field));
    CHECK(prUiSemanticAct(f.ui, prUiSemanticId(f.ui, field), PrSemanticActionFlag_Collapse, ""));
    f.frame();
    CHECK(closed);
    // Neither presses the field, which would only place a caret.
    CHECK(!clicked);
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
    String expected = format("application\n  button name=\"Save\" bounds=10,10,90,40 key={}\n", prUiSemanticId(f.ui, button));
    CHECK(String(prRawStringView(&dump)) == expected);
    prRawStringReset(&dump);
    // The context embeds no other producer, so an address through a scope names none of its nodes.
    PrSemanticAddress scoped{.scopes = {1}, .scopeCount = 1, .key = prUiSemanticId(f.ui, button)};
    auto acted = [](void* PR_NULLABLE context, bool did) { *static_cast<bool*>(context) = did; };
    bool did = true;
    prUiWindowAct(f.ui, &scoped, PrSemanticActionFlag_Press, "", acted, &did);
    CHECK_FALSE(did);
    PrSemanticAddress address{.key = prUiSemanticId(f.ui, button)};
    prUiWindowAct(f.ui, &address, PrSemanticActionFlag_Press, "", acted, &did);
    CHECK(did);
    f.frame();
    CHECK(clicked);
}

TEST_CASE("ui semantic: a node takes a description and what it opens from calls beside the declaration of what it means") {
    UiFixture f;
    f.build = [&] {
        PrLayoutNode list = f.box(f.root, 0, 0, 200, 100);
        PrSemanticNodeDesc desc = prSemanticNodeDescDefault(PrSemanticRole_List);
        desc.name = "Files";
        prUiSetSemantics(f.ui, list, &desc);
        prUiOpens(f.ui, list, PrSemanticPopup_Menu, true);
        PrLayoutNode item = f.box(list, 0, 0, 100, 20);
        PrSemanticNodeDesc row = prSemanticNodeDescDefault(PrSemanticRole_ListItem);
        row.name = "Notes";
        prUiSetSemantics(f.ui, item, &row);
        prUiDescribes(f.ui, item, "Edited today");
        prUiDescribes(f.ui, list, "In this folder");
    };
    for (uint32_t i = 0; i < 3; ++i) {
        f.frame();
        PrSemanticTree* tree = treeOf(f);
        PrSemanticNode list = prSemanticTreeItem(tree, kPrSemanticRoot, 0).node;
        PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(tree, list);
        CHECK(desc.role == PrSemanticRole_List);
        CHECK(desc.name == "Files");
        CHECK(desc.description == "In this folder");
        CHECK(desc.popup == PrSemanticPopup_Menu);
        CHECK((desc.states & PrSemanticStateFlag_Expanded) != 0);
        PrSemanticNodeDesc item = prSemanticTreeNodeDesc(tree, prSemanticTreeItem(tree, list, 0).node);
        CHECK(item.name == "Notes");
        CHECK(item.description == "Edited today");
        prSemanticTreeDestroy(tree);
    }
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

TEST_CASE("ui semantic: what a node opens and what describes it join its declaration, before or after it") {
    UiFixture f;
    PrLayoutNode trigger = kPrLayoutNodeNone;
    PrLayoutNode described = kPrLayoutNodeNone;
    bool expanded = true;
    f.build = [&] {
        trigger = f.box(f.root, 0, 0, 80, 30, PrUiFlag_Pressable | PrUiFlag_Focusable);
        PrSemanticNodeDesc button = prSemanticNodeDescDefault(PrSemanticRole_Button);
        button.name = "Share";
        prUiSetSemantics(f.ui, trigger, &button);
        prUiOpens(f.ui, trigger, PrSemanticPopup_Dialog, expanded);
        prUiDescribes(f.ui, trigger, "Sends a link");
        // A description before the declaration applies too, and follows the node's own description.
        described = f.box(f.root, 100, 0, 80, 30, PrUiFlag_Pressable | PrUiFlag_Focusable);
        prUiDescribes(f.ui, described, "Ctrl+S");
        PrSemanticNodeDesc save = prSemanticNodeDescDefault(PrSemanticRole_Button);
        save.name = "Save";
        save.description = "Writes the file";
        prUiSetSemantics(f.ui, described, &save);
    };
    f.frame();
    PrSemanticTree* tree = treeOf(f);
    REQUIRE(prSemanticTreeItemCount(tree, kPrSemanticRoot) == 2);
    PrSemanticNodeDesc share = prSemanticTreeNodeDesc(tree, prSemanticTreeItem(tree, kPrSemanticRoot, 0).node);
    CHECK((share.states & PrSemanticStateFlag_Expanded) != 0);
    CHECK(share.description == "Sends a link");
    CHECK(share.popup == PrSemanticPopup_Dialog);
    PrSemanticNodeDesc save = prSemanticTreeNodeDesc(tree, prSemanticTreeItem(tree, kPrSemanticRoot, 1).node);
    CHECK(save.description == "Writes the file Ctrl+S");
    prSemanticTreeDestroy(tree);

    // What a round says of a node holds for that round.
    expanded = false;
    f.frame();
    tree = treeOf(f);
    share = prSemanticTreeNodeDesc(tree, prSemanticTreeItem(tree, kPrSemanticRoot, 0).node);
    CHECK((share.states & PrSemanticStateFlag_Expandable) != 0);
    CHECK((share.states & PrSemanticStateFlag_Expanded) == 0);
    CHECK(share.popup == PrSemanticPopup_Dialog);
    prSemanticTreeDestroy(tree);
}

TEST_CASE("ui semantic: a node that offers a context menu declares that it shows one, unless it is disabled") {
    UiFixture f;
    bool disabled = false;
    f.build = [&] {
        PrUiFlags flags = PrUiFlag_ContextMenu | (disabled ? PrUiFlag_Disabled : 0);
        PrLayoutNode list = f.box(f.root, 0, 0, 200, 200, flags);
        PrSemanticNodeDesc desc = prSemanticNodeDescDefault(PrSemanticRole_List);
        prUiSetSemantics(f.ui, list, &desc);
    };
    f.frame();
    PrSemanticTree* tree = treeOf(f);
    PrSemanticNodeDesc list = prSemanticTreeNodeDesc(tree, prSemanticTreeItem(tree, kPrSemanticRoot, 0).node);
    CHECK(list.actions == PrSemanticActionFlag_ShowMenu);
    prSemanticTreeDestroy(tree);
    disabled = true;
    f.frame();
    tree = treeOf(f);
    list = prSemanticTreeNodeDesc(tree, prSemanticTreeItem(tree, kPrSemanticRoot, 0).node);
    CHECK(list.actions == 0);
    prSemanticTreeDestroy(tree);
}

TEST_CASE("ui semantic: a node names the nodes that it controls and that are active in it, if they declare") {
    UiFixture f;
    PrLayoutNode field = kPrLayoutNodeNone;
    PrLayoutNode list = kPrLayoutNodeNone;
    PrLayoutNode option = kPrLayoutNodeNone;
    PrLayoutNode other = kPrLayoutNodeNone;
    bool declares = true;
    bool amend = false;
    f.build = [&] {
        field = f.box(f.root, 0, 0, 200, 30, PrUiFlag_Focusable);
        list = f.box(f.root, 0, 40, 200, 100);
        option = f.box(list, 0, 0, 200, 30, PrUiFlag_Pressable);
        PrSemanticNodeDesc combobox = prSemanticNodeDescDefault(PrSemanticRole_Combobox);
        combobox.name = "Fruit";
        combobox.controls = uint64_t(list);
        combobox.activeDescendant = uint64_t(option);
        prUiSetSemantics(f.ui, field, &combobox);
        PrSemanticNodeDesc listbox = prSemanticNodeDescDefault(PrSemanticRole_Listbox);
        prUiSetSemantics(f.ui, list, &listbox);
        if (declares) {
            PrSemanticNodeDesc apple = prSemanticNodeDescDefault(PrSemanticRole_Option);
            apple.name = "Apple";
            prUiSetSemantics(f.ui, option, &apple);
        }
        other = f.box(list, 0, 30, 200, 30, PrUiFlag_Pressable);
        PrSemanticNodeDesc pear = prSemanticNodeDescDefault(PrSemanticRole_Option);
        pear.name = "Pear";
        prUiSetSemantics(f.ui, other, &pear);
        if (amend) {
            prUiControls(f.ui, field, other);
            prUiActiveDescendant(f.ui, field, other);
        }
    };
    f.frame();
    PrSemanticTree* tree = treeOf(f);
    PrSemanticNodeDesc combobox = prSemanticTreeNodeDesc(tree, prSemanticTreeItem(tree, kPrSemanticRoot, 0).node);
    CHECK(combobox.controls == prUiSemanticId(f.ui, list));
    CHECK(combobox.activeDescendant == prUiSemanticId(f.ui, option));
    prSemanticTreeDestroy(tree);
    // What another widget says is controlled or active takes the place of what the node declares.
    amend = true;
    f.frame();
    tree = treeOf(f);
    combobox = prSemanticTreeNodeDesc(tree, prSemanticTreeItem(tree, kPrSemanticRoot, 0).node);
    CHECK(combobox.controls == prUiSemanticId(f.ui, other));
    CHECK(combobox.activeDescendant == prUiSemanticId(f.ui, other));
    prSemanticTreeDestroy(tree);
    amend = false;
    // An option that declares nothing has no node to name.
    declares = false;
    f.frame();
    tree = treeOf(f);
    combobox = prSemanticTreeNodeDesc(tree, prSemanticTreeItem(tree, kPrSemanticRoot, 0).node);
    CHECK(combobox.controls == prUiSemanticId(f.ui, list));
    CHECK(combobox.activeDescendant == 0);
    prSemanticTreeDestroy(tree);
}
