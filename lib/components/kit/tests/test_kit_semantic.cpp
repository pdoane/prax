#include "pr/array.h"
#include "pr/kit_box.h"
#include "pr/kit_button.h"
#include "pr/kit_choice.h"
#include "pr/kit_collection.h"
#include "pr/kit_input.h"
#include "pr/semantic.h"
#include "pr/string.h"
#include "pr/text_edit.h"

#include "tools/harness/kit_fixture.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

// Returns each node of the tree that the fixture's committed round declared, in reading order, as its role and its
// name.
Array<String> rolesOf(KitFixture& f) {
    PrSemanticTree* tree = prSemanticTreeCreate(nullptr);
    prUiSemanticAppend(f.ui, kPrUiViewportMain, tree, kPrSemanticRoot);
    Array<String> roles;
    for (PrSemanticNode node = 1; node < prSemanticTreeNodeCount(tree); ++node) {
        PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(tree, node);
        String role(prSemanticRoleName(desc.role));
        if (desc.name.size != 0)
            formatTo(role, " \"{}\"", desc.name);
        roles.push(move(role));
    }
    prSemanticTreeDestroy(tree);
    return roles;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("kit semantic: Kit's controls declare their roles, names and states") {
    KitFixture f;
    bool sound = true;
    bool snap = false;
    float volume = 0.25f;
    f.build = [&](PrLayoutNode root) {
        prKitButton(f.kit, root, {.text = "Save"}, {});
        prKitButton(f.kit, root, {.icon = PrIconKind_Close}, {});
        prKitCheckbox(f.kit, root, {.value = &sound, .label = "Sound"}, {});
        prKitToggle(f.kit, root, {.value = &snap, .label = "Snap"}, {});
        prKitSlider(f.kit, root, {.value = prKitScalarF32(&volume), .min = 0, .max = 1}, {});
    };
    f.frame();
    CHECK(rolesOf(f) == Array<String>({
        "button \"Save\"", "button \"close\"", "checkbox \"Sound\"", "switch \"Snap\"",
        "slider",
    }));
}

TEST_CASE("kit semantic: an action changes a control's value as the user's input would") {
    KitFixture f;
    bool sound = false;
    float volume = 0.5f;
    PrLayoutNode check = kPrLayoutNodeNone;
    PrLayoutNode slider = kPrLayoutNodeNone;
    f.build = [&](PrLayoutNode root) {
        check = prKitCheckbox(f.kit, root, {.value = &sound, .label = "Sound"}, {});
        slider = prKitSlider(f.kit, root, {.value = prKitScalarF32(&volume), .min = 0, .max = 1}, {});
    };
    f.frame();
    REQUIRE(prUiSemanticAct(f.ui, prUiSemanticId(f.ui, check), PrSemanticActionFlag_Press, ""));
    f.frame();
    CHECK(sound);
    REQUIRE(prUiSemanticAct(f.ui, prUiSemanticId(f.ui, slider), PrSemanticActionFlag_Increment, ""));
    f.frame();
    CHECK(volume > 0.5f);
    REQUIRE(prUiSemanticAct(f.ui, prUiSemanticId(f.ui, slider), PrSemanticActionFlag_Decrement, ""));
    REQUIRE(prUiSemanticAct(f.ui, prUiSemanticId(f.ui, slider), PrSemanticActionFlag_Decrement, ""));
    f.frame();
    CHECK(volume < 0.5f);
}

TEST_CASE("kit semantic: a new value replaces a text field's text, as typing over its selected text would") {
    KitFixture f;
    String text("draft");
    PrLayoutNode field = kPrLayoutNodeNone;
    f.build = [&](PrLayoutNode root) {
        field = prKitTextField(f.kit, root, {.text = text, .placeholder = "Title"}, {});
        PrStringView changed{};
        if (prKitTextChanged(f.kit, field, &changed))
            text.assign(changed);
        // A row's label names the field in it, whose placeholder then describes it.
        PrLayoutNode row = prKitInspectorRow(f.kit, root, {.key = 1, .label = "Width"}, {});
        prKitTextField(f.kit, row, {.key = 2, .placeholder = "auto"}, {});
    };
    f.frame();
    PrSemanticTree* tree = prSemanticTreeCreate(nullptr);
    prUiSemanticAppend(f.ui, kPrUiViewportMain, tree, kPrSemanticRoot);
    REQUIRE(prSemanticTreeNodeCount(tree) == 3);
    // A field is named by its placeholder when nothing else names it.
    PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(tree, 1);
    CHECK(desc.role == PrSemanticRole_Textbox);
    CHECK(desc.name == "Title");
    CHECK(desc.value == "draft");
    desc = prSemanticTreeNodeDesc(tree, 2);
    CHECK(desc.name == "Width");
    CHECK(desc.description == "auto");
    prSemanticTreeDestroy(tree);
    REQUIRE(prUiSemanticAct(f.ui, prUiSemanticId(f.ui, field), PrSemanticActionFlag_SetValue, "final"));
    f.frame();
    CHECK(text == "final");
}

TEST_CASE("kit semantic: names name a field, a list, a tree, a row and a tile where nothing that shows does") {
    KitFixture f;
    PrKitTreeItem items[] = {{.depth = 0, .hasChildren = false, .open = false}};
    f.build = [&](PrLayoutNode root) {
        PrKitTextField page{.text = "12", .placeholder = "Page", .name = "Current page"};
        prKitTextField(f.kit, root, page, {});
        // A field's own name names it in place of the label of the row that holds it.
        PrLayoutNode size = prKitInspectorRow(f.kit, root, {.key = 4, .label = "Size"}, {});
        prKitTextField(f.kit, size, {.key = 5, .name = "Width"}, {});
        PrKitListViewStyle rows{.rowHeight = 24, .place = {.height = prKitPx(60)}};
        PrLayoutNode list = prKitListView(f.kit, root, {.key = 1, .count = 1, .name = "Pages"}, rows);
        prKitBox(f.kit, prKitListRow(f.kit, list, {.index = 0, .item = 1, .name = "Page 1"}), {}, {});
        PrLayoutNode tree = prKitTreeView(f.kit, root, {.key = 2, .count = 1, .items = items, .name = "Outline"}, rows);
        prKitRowLabel(f.kit, prKitTreeRow(f.kit, tree, {.index = 0, .item = 1}), {.text = "Introduction"}, {});
        PrKitListViewStyle tiles{.rowHeight = 60, .tileWidth = 60, .place = {.height = prKitPx(60)}};
        PrLayoutNode grid = prKitListView(f.kit, root, {.key = 3, .count = 1, .name = "Thumbnails"}, tiles);
        prKitListTile(f.kit, grid, {.index = 0, .item = 1, .selected = true, .name = "Page 2"});
    };
    f.frame();
    Array<String> roles = rolesOf(f);
    REQUIRE(roles.count() >= 5);
    // The name names the field, and the placeholder then describes it.
    CHECK(roles[0] == "textbox \"Current page\"");
    CHECK(roles.contains(String("textbox \"Width\"")));
    CHECK(roles.contains(String("listbox \"Pages\"")));
    CHECK(roles.contains(String("option \"Page 1\"")));
    CHECK(roles.contains(String("tree \"Outline\"")));
    CHECK(roles.contains(String("treeitem \"Introduction\"")));
    CHECK(roles.contains(String("listbox \"Thumbnails\"")));
    CHECK(roles.contains(String("option \"Page 2\"")));
}

TEST_CASE("kit semantic: an inspector group is a group that its header discloses, and its rows' labels name their fields") {
    KitFixture f;
    bool open = true;
    f.build = [&](PrLayoutNode root) {
        PrLayoutNode rows = prKitInspectorGroup(f.kit, root, {.key = 1, .name = "Layout", .open = &open});
        if (rows == kPrLayoutNodeNone)
            return;
        PrLayoutNode row = prKitInspectorRow(f.kit, rows, {.key = 2, .label = "Width"}, {});
        prKitTextField(f.kit, row, {.key = 3, .text = "120"}, {});
    };
    f.frame();
    CHECK(rolesOf(f) == Array<String>({"group \"Layout\"", "button \"Layout\"", "textbox \"Width\""}));
    PrSemanticTree* tree = prSemanticTreeCreate(nullptr);
    prUiSemanticAppend(f.ui, kPrUiViewportMain, tree, kPrSemanticRoot);
    PrSemanticNodeDesc button = prSemanticTreeNodeDesc(tree, 2);
    CHECK((button.states & (PrSemanticStateFlag_Expandable | PrSemanticStateFlag_Expanded)) ==
        (PrSemanticStateFlag_Expandable | PrSemanticStateFlag_Expanded));
    prSemanticTreeDestroy(tree);
    // A press of the header closes the group, whose rows go.
    REQUIRE(prUiSemanticAct(f.ui, button.key, PrSemanticActionFlag_Press, ""));
    f.frame();
    f.frame();
    CHECK_FALSE(open);
    CHECK(rolesOf(f) == Array<String>({"group \"Layout\"", "button \"Layout\""}));
}
