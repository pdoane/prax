#include "pr/float.h"
#include "pr/raw_string.h"
#include "pr/semantic.h"
#include "pr/string.h"

#include "tools/harness/test.h"

extern "C" int prTestSemanticCApi(void);

namespace pr_impl {

using namespace pr;

namespace {

String dump(const PrSemanticTree* tree) {
    PrRawString text = prSemanticTreeDump(tree);
    String result(prRawStringView(&text));
    prRawStringReset(&text);
    return result;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("semantic: the public header compiles as C") {
    CHECK(prTestSemanticCApi() == 0);
}

TEST_CASE("semantic: roles and structure types have their standards' names, and a role gives a structure type") {
    CHECK(prSemanticRoleName(PrSemanticRole_ColumnHeader) == "columnheader");
    CHECK(prSemanticRoleFromName("menuitemcheckbox") == PrSemanticRole_MenuItemCheckbox);
    CHECK(prSemanticRoleFromName("presentation") == PrSemanticRole_Count);
    for (uint32_t role = 0; role < PrSemanticRole_Count; ++role)
        CHECK(prSemanticRoleFromName(prSemanticRoleName(PrSemanticRole(role))) == role);
    CHECK(prSemanticStructureName(PrSemanticStructure_LBody) == "LBody");
    CHECK(prSemanticStructureName(PrSemanticStructure_None).isEmpty());
    CHECK(prSemanticStructureIsLegacy(PrSemanticStructure_TOCI));
    CHECK(!prSemanticStructureIsLegacy(PrSemanticStructure_Artifact));
    CHECK(prSemanticStructureHeadingLevel(PrSemanticStructure_H3) == 3);

    PrSemanticNodeDesc heading = prSemanticNodeDescDefault(PrSemanticRole_Heading);
    CHECK(prSemanticNodeStructure(&heading) == PrSemanticStructure_H2);
    heading.level = 4;
    CHECK(prSemanticNodeStructure(&heading) == PrSemanticStructure_H4);
    heading.level = 9;
    CHECK(prSemanticNodeStructure(&heading) == PrSemanticStructure_H6);
    PrSemanticNodeDesc button = prSemanticNodeDescDefault(PrSemanticRole_Button);
    CHECK(prSemanticNodeStructure(&button) == PrSemanticStructure_Form);
    // A producer that knows more names the type itself.
    PrSemanticNodeDesc ruby = prSemanticNodeDescDefault(PrSemanticRole_Generic);
    ruby.structure = PrSemanticStructure_Ruby;
    CHECK(prSemanticNodeStructure(&ruby) == PrSemanticStructure_Ruby);
}

TEST_CASE("semantic: a tree holds nodes and keys in reading order, with the descriptions of its nodes") {
    PrSemanticTree* tree = prSemanticTreeCreate(nullptr);
    PrSemanticNodeDesc slider = prSemanticNodeDescDefault(PrSemanticRole_Slider);
    slider.name = "Volume";
    slider.states = PrSemanticStateFlag_Focusable | PrSemanticStateFlag_Ranged;
    slider.actions = PrSemanticActionFlag_Increment | PrSemanticActionFlag_Decrement | PrSemanticActionFlag_SetValue;
    slider.range = {.now = 0.25, .min = 0, .max = 1};
    slider.key = 7;
    PrSemanticNode node = prSemanticTreeAppendNode(tree, kPrSemanticRoot, &slider);
    prSemanticTreeAppendKey(tree, node, 8, {}, PrRect{});
    PrSemanticNodeDesc read = prSemanticTreeNodeDesc(tree, node);
    CHECK(read.role == PrSemanticRole_Slider);
    CHECK(read.name == "Volume");
    CHECK(read.range.now == 0.25);
    CHECK(read.key == 7);
    CHECK(prSemanticTreeNodeParent(tree, node) == kPrSemanticRoot);
    REQUIRE(prSemanticTreeItemCount(tree, node) == 1);
    CHECK(prSemanticTreeItem(tree, node, 0).key == 8);
    // A new description keeps the node's place and children.
    read.value = "25%";
    prSemanticTreeNodeSetDesc(tree, node, &read);
    CHECK(prSemanticTreeNodeDesc(tree, node).value == "25%");
    CHECK(prSemanticTreeNodeDesc(tree, node).name == "Volume");
    CHECK(prSemanticTreeItemCount(tree, node) == 1);
    prSemanticTreeDestroy(tree);
}

TEST_CASE("semantic: a tree embeds another producer's tree below a node, which scopes its keys") {
    PrSemanticTree* page = prSemanticTreeCreate(nullptr);
    PrSemanticNodeDesc heading = prSemanticNodeDescDefault(PrSemanticRole_Heading);
    heading.level = 1;
    heading.bounds = PrRect{10, 10, 110, 40};
    PrSemanticNode h1 = prSemanticTreeAppendNode(page, kPrSemanticRoot, &heading);
    prSemanticTreeAppendKey(page, h1, 3, {}, PrRect{});

    PrSemanticNodeDesc root = prSemanticNodeDescDefault(PrSemanticRole_Application);
    PrSemanticTree* window = prSemanticTreeCreate(&root);
    PrSemanticNodeDesc button = prSemanticNodeDescDefault(PrSemanticRole_Button);
    button.name = "Back";
    button.key = 3;
    prSemanticTreeAppendNode(window, kPrSemanticRoot, &button);
    PrSemanticNodeDesc box = prSemanticNodeDescDefault(PrSemanticRole_Document);
    box.key = 9;
    PrSemanticNode content = prSemanticTreeAppendNode(window, kPrSemanticRoot, &box);
    prSemanticTreeAppendTree(window, content, page, PrVec2{0, 50}, 1);
    prSemanticTreeDestroy(page);
    CHECK(prSemanticTreeNodeDesc(window, content).scope);
    CHECK(dump(window) == "application\n"
        "  button name=\"Back\" key=3\n"
        "  document key=9 scope\n"
        "    heading level=1 bounds=10,60,110,90\n"
        "      key 3\n");
    prSemanticTreeDestroy(window);
}

TEST_CASE("semantic: states and actions have names, and an action is found by its name") {
    CHECK(prSemanticStateName(PrSemanticStateFlag_Focusable) == "focusable");
    CHECK(prSemanticStateName(PrSemanticStateFlag_Ranged) == "ranged");
    CHECK(prSemanticStateName(PrSemanticStateFlag_Checked | PrSemanticStateFlag_Checkable).size == 0);
    for (uint32_t bit = 0; bit < 9; ++bit) {
        PrSemanticActionFlags action = PrSemanticActionFlags(1u << bit);
        CHECK(prSemanticActionFromName(prSemanticActionName(action)) == action);
    }
    CHECK(prSemanticActionName(PrSemanticActionFlag_ScrollIntoView) == "scrollIntoView");
    CHECK(prSemanticActionFromName("click") == 0);
}

TEST_CASE("semantic: a node's address is the keys of the scopes around it, then its own, as text and back") {
    PrSemanticTree* page = prSemanticTreeCreate(nullptr);
    PrSemanticNodeDesc link = prSemanticNodeDescDefault(PrSemanticRole_Link);
    link.key = 7;
    prSemanticTreeAppendNode(page, kPrSemanticRoot, &link);
    PrSemanticTree* window = prSemanticTreeCreate(nullptr);
    PrSemanticNodeDesc box = prSemanticNodeDescDefault(PrSemanticRole_Document);
    box.key = 40;
    PrSemanticNode content = prSemanticTreeAppendNode(window, kPrSemanticRoot, &box);
    prSemanticTreeAppendTree(window, content, page, PrVec2{}, 1);
    prSemanticTreeDestroy(page);

    auto text = [&](PrSemanticNode node) {
        PrSemanticAddress address = prSemanticTreeNodeAddress(window, node);
        PrRawString out{};
        prSemanticAddressFormat(&address, &out);
        String result(prRawStringView(&out));
        prRawStringReset(&out);
        return result;
    };
    CHECK(text(content) == "40");
    CHECK(text(content + 1) == "40/7");
    CHECK(prSemanticTreeNodeAddress(window, kPrSemanticRoot).key == 0);
    prSemanticTreeDestroy(window);

    PrSemanticAddress address{};
    REQUIRE(prSemanticAddressParse("40/7", &address));
    CHECK(address.scopeCount == 1);
    CHECK(address.scopes[0] == 40);
    CHECK(address.key == 7);
    REQUIRE(prSemanticAddressParse("12", &address));
    CHECK(address.scopeCount == 0);
    CHECK(address.key == 12);
    const PrStringView bad[] = {"", "/", "4/", "/4", "0", "4//5", "a", "4 ", "99999999999999999999"};
    for (PrStringView entry : bad)
        CHECK_FALSE(prSemanticAddressParse(entry, &address));
}

TEST_CASE("semantic: a tree is written as JSON, its nodes with their states, actions, bounds and addresses") {
    PrSemanticNodeDesc root = prSemanticNodeDescDefault(PrSemanticRole_Application);
    root.name = "Mixer";
    PrSemanticTree* tree = prSemanticTreeCreate(&root);
    PrSemanticNodeDesc slider = prSemanticNodeDescDefault(PrSemanticRole_Slider);
    slider.name = "Volume";
    slider.states = PrSemanticStateFlag_Focusable | PrSemanticStateFlag_Ranged;
    slider.actions = PrSemanticActionFlag_Increment | PrSemanticActionFlag_Decrement;
    slider.range = PrSemanticRange{.now = 0.5, .min = 0, .max = 1};
    slider.bounds = PrRect{10.4f, 20, 110, 40};
    slider.key = 5;
    PrSemanticNode node = prSemanticTreeAppendNode(tree, kPrSemanticRoot, &slider);
    prSemanticTreeAppendKey(tree, node, 5, {}, PrRect{});
    PrJsonWriter* writer = prJsonWriterCreate();
    PrSemanticWriteDesc all{.root = kPrSemanticRoot};
    prSemanticTreeWriteJson(tree, &all, writer);
    CHECK(prJsonWriterText(writer) == R"({"role":"application","name":"Mixer","children":[{"role":"slider","name":"Volume",)"
        R"("range":[0.5,0,1],"states":["focusable"],"actions":["increment","decrement"],"bounds":[10,20,100,20],)"
        R"("address":"5"}]})");
    prJsonWriterDestroy(writer);
    prSemanticTreeDestroy(tree);
}

TEST_CASE("semantic: an outline writes a line a node and a line a run of text, and leaves out what its flags choose") {
    PrSemanticNodeDesc root = prSemanticNodeDescDefault(PrSemanticRole_Application);
    root.name = "Mail";
    PrSemanticTree* tree = prSemanticTreeCreate(&root);
    PrSemanticNodeDesc region = prSemanticNodeDescDefault(PrSemanticRole_Region);
    region.key = 1;
    region.bounds = PrRect{0, 0, 200, 100};
    PrSemanticNode panel = prSemanticTreeAppendNode(tree, kPrSemanticRoot, &region);
    prSemanticTreeAppendKey(tree, panel, 2, "Two   new", PrRect{0, 0, 40, 10});
    prSemanticTreeAppendKey(tree, panel, 3, "messages", PrRect{40, 0, 90, 10});
    PrSemanticNodeDesc send = prSemanticNodeDescDefault(PrSemanticRole_Button);
    send.name = "Send";
    send.actions = PrSemanticActionFlag_Press;
    send.states = PrSemanticStateFlag_Focusable;
    send.key = 4;
    send.bounds = PrRect{10, 50, 60.5f, 70};
    PrSemanticNode button = prSemanticTreeAppendNode(tree, panel, &send);
    // The button's text repeats its name, which it takes from its content.
    prSemanticTreeAppendKey(tree, button, 5, "Send", PrRect{});
    PrSemanticNodeDesc hidden = prSemanticNodeDescDefault(PrSemanticRole_Slider);
    hidden.key = 6;
    hidden.states = PrSemanticStateFlag_Ranged;
    hidden.range = PrSemanticRange{.now = 0.25, .min = 0, .max = kPrF64Nan};
    hidden.actions = PrSemanticActionFlag_Increment;
    prSemanticTreeAppendNode(tree, panel, &hidden);

    auto outline = [&](PrSemanticWriteDesc desc) {
        PrRawString out = prRawStringEmpty();
        prSemanticTreeWriteOutline(tree, &desc, &out);
        String text(prRawStringView(&out));
        prRawStringReset(&out);
        return text;
    };
    CHECK(outline({.root = kPrSemanticRoot}) == "application \"Mail\"\n"
        "  region @1 0,0 200x100\n"
        "    \"Two new messages\"\n"
        "    button \"Send\" {focusable} [press] @4 10,50 51x20\n"
        "    slider range=0.25/0..? [increment] @6\n");
    // Only what acts, the region passing its children up; only what shows; and one level below the region.
    CHECK(outline({.root = kPrSemanticRoot, .flags = PrSemanticWriteFlag_Actionable}) == "application \"Mail\"\n"
        "  button \"Send\" {focusable} [press] @4 10,50 51x20\n"
        "  slider range=0.25/0..? [increment] @6\n");
    CHECK(outline({.root = panel, .flags = PrSemanticWriteFlag_Shown}) == "region @1 0,0 200x100\n"
        "  \"Two new messages\"\n"
        "  button \"Send\" {focusable} [press] @4 10,50 51x20\n");
    CHECK(outline({.root = kPrSemanticRoot, .depth = 1}) == "application \"Mail\"\n"
        "  region @1 0,0 200x100\n"
        "    \"Two new messages\"\n");
    PrSemanticAddress address{.key = 4};
    CHECK(prSemanticTreeFindAddress(tree, &address) == button);
    // A node is found by its role and its name, or either, below a root.
    PrSemanticNode found = kPrSemanticNodeNone;
    PrSemanticQuery query{.role = PrSemanticRole_Button, .name = "Send"};
    CHECK(prSemanticTreeFind(tree, kPrSemanticRoot, &query, &found) == 1);
    CHECK(found == button);
    query = {.role = PrSemanticRole_Count, .name = "Send"};
    CHECK(prSemanticTreeFind(tree, panel, &query, &found) == 1);
    query = {.role = PrSemanticRole_Count};
    CHECK(prSemanticTreeFind(tree, panel, &query, &found) == 3);
    CHECK(found == panel);
    CHECK(prSemanticTreeFind(tree, button, &query, &found) == 1);
    query = {.role = PrSemanticRole_Button, .name = "Cancel"};
    CHECK(prSemanticTreeFind(tree, kPrSemanticRoot, &query, &found) == 0);
    CHECK(found == kPrSemanticNodeNone);
    address.key = 9;
    CHECK(prSemanticTreeFindAddress(tree, &address) == kPrSemanticNodeNone);
    CHECK(prSemanticTreeItem(tree, panel, 0).text == "Two   new");
    prSemanticTreeDestroy(tree);
}
