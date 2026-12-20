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

// A producer of a paged tree that reads its pages as they are asked for: each page's key, the page's number less one of
// the paragraph's, shows "Page" and its number, and the second page appends a paragraph of its own.
struct PageReading {
    uint32_t reads = 0;
    PrSemanticNode paragraph = kPrSemanticNodeNone;

    static void read(void* PR_NULLABLE context, PrSemanticTree* tree, uint32_t page) {
        PageReading& reading = *static_cast<PageReading*>(context);
        reading.reads += 1;
        char text[] = {'P', 'a', 'g', 'e', ' ', char('0' + page)};
        prSemanticTreeSetKeyContent(tree, reading.paragraph, page - 1, PrStringView{text, sizeof(text)}, PrRect{10, 10, 60, 20});
        if (page == 2) {
            PrSemanticNodeDesc more = prSemanticNodeDescDefault(PrSemanticRole_Paragraph);
            PrSemanticNode added = prSemanticTreeAppendNode(tree, kPrSemanticRoot, &more);
            prSemanticTreeAppendKey(tree, added, 30, "More", page, PrRect{10, 30, 40, 40});
        }
    }
};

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
    CHECK(prSemanticStructureName(PrSemanticStructure_Hn) == "Hn");
    CHECK(prSemanticStructureIsLegacy(PrSemanticStructure_TOCI));
    CHECK(prSemanticStructureIsLegacy(PrSemanticStructure_Art));
    CHECK(prSemanticStructureIsLegacy(PrSemanticStructure_Private));
    CHECK(!prSemanticStructureIsLegacy(PrSemanticStructure_Artifact));
    CHECK(!prSemanticStructureIsLegacy(PrSemanticStructure_Warichu));
    CHECK(!prSemanticStructureIsLegacy(PrSemanticStructure_H));

    // Every type reads back from its name, and a heading of any level is Hn with its level.
    uint32_t level = 9;
    for (uint32_t type = 1; type < PrSemanticStructure_Count; ++type) {
        if (type != PrSemanticStructure_Hn)
            CHECK(prSemanticStructureFromName(prSemanticStructureName(PrSemanticStructure(type)), &level) == type);
    }
    CHECK(level == 0);
    CHECK(prSemanticStructureFromName("H", &level) == PrSemanticStructure_H);
    CHECK(prSemanticStructureFromName("H3", &level) == PrSemanticStructure_Hn);
    CHECK(level == 3);
    CHECK(prSemanticStructureFromName("H12", &level) == PrSemanticStructure_Hn);
    CHECK(level == 12);
    CHECK(prSemanticStructureFromName("H9999", &level) == PrSemanticStructure_Hn);
    CHECK(level == kPrSemanticMaxLevel);
    const PrStringView notHeadings[] = {"H0", "H07", "h7", "H-7", "H_7", "H7a", "Hn", "Heading"};
    for (PrStringView name : notHeadings) {
        CHECK(prSemanticStructureFromName(name, &level) == PrSemanticStructure_None);
        CHECK(level == 0);
    }

    // A heading's type is Hn, named by its level, which is 2 for a heading without one.
    PrSemanticNodeDesc heading = prSemanticNodeDescDefault(PrSemanticRole_Heading);
    CHECK(prSemanticNodeStructure(&heading) == PrSemanticStructure_Hn);
    CHECK(prSemanticNodeStructureName(&heading) == "H2");
    heading.level = 4;
    CHECK(prSemanticNodeStructureName(&heading) == "H4");
    heading.level = 12;
    CHECK(prSemanticNodeStructureName(&heading) == "H12");
    heading.level = kPrSemanticMaxLevel;
    CHECK(prSemanticNodeStructureName(&heading) == "H255");
    // A heading whose level its nesting gives keeps its type, H.
    heading.structure = PrSemanticStructure_H;
    heading.level = 3;
    CHECK(prSemanticNodeStructureName(&heading) == "H");
    PrSemanticNodeDesc button = prSemanticNodeDescDefault(PrSemanticRole_Button);
    CHECK(prSemanticNodeStructure(&button) == PrSemanticStructure_Form);
    // A producer that knows more names the type itself.
    PrSemanticNodeDesc ruby = prSemanticNodeDescDefault(PrSemanticRole_Generic);
    ruby.structure = PrSemanticStructure_Ruby;
    CHECK(prSemanticNodeStructure(&ruby) == PrSemanticStructure_Ruby);
    CHECK(prSemanticNodeStructureName(&ruby) == "Ruby");
    // A node leads nowhere unless it is a link that leads somewhere, and shows on no page: a description that its
    // producer leaves zero, as designated initializers do, says so.
    CHECK(ruby.destination.key == 0);
    CHECK(ruby.destination.page == kPrSemanticPageNone);
    CHECK(ruby.page == kPrSemanticPageNone);
    PrSemanticTree* tree = prSemanticTreeCreate(nullptr);
    PrSemanticNodeDesc plain{.role = PrSemanticRole_Button, .name = "Go"};
    PrSemanticNode node = prSemanticTreeAppendNode(tree, kPrSemanticRoot, &plain);
    CHECK(prSemanticTreeNodeDesc(tree, node).destination.page == kPrSemanticPageNone);
    CHECK(dump(tree) == "document\n  button name=\"Go\"\n");
    prSemanticTreeDestroy(tree);
}

TEST_CASE("semantic: a role's name may come from its content, and its children may be part of it") {
    CHECK(prSemanticRoleNamedFromContent(PrSemanticRole_Link));
    CHECK_FALSE(prSemanticRoleNamedFromContent(PrSemanticRole_Textbox));
    // A link's content is reachable within it, while a button's and an image's are part of them.
    CHECK_FALSE(prSemanticRoleChildrenPresentational(PrSemanticRole_Link));
    CHECK(prSemanticRoleChildrenPresentational(PrSemanticRole_Button));
    CHECK(prSemanticRoleChildrenPresentational(PrSemanticRole_Image));
    CHECK(prSemanticRoleChildrenPresentational(PrSemanticRole_Slider));
    CHECK_FALSE(prSemanticRoleChildrenPresentational(PrSemanticRole_Combobox));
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
    prSemanticTreeAppendKey(tree, node, 8, {}, 0, PrRect{});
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
    read.placeholder = "None";
    prSemanticTreeNodeSetDesc(tree, node, &read);
    CHECK(prSemanticTreeNodeDesc(tree, node).value == "25%");
    CHECK(prSemanticTreeNodeDesc(tree, node).placeholder == "None");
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
    prSemanticTreeAppendKey(page, h1, 3, {}, 0, PrRect{});

    PrSemanticNodeDesc root = prSemanticNodeDescDefault(PrSemanticRole_Application);
    PrSemanticTree* window = prSemanticTreeCreate(&root);
    PrSemanticNodeDesc button = prSemanticNodeDescDefault(PrSemanticRole_Button);
    button.name = "Back";
    button.key = 3;
    prSemanticTreeAppendNode(window, kPrSemanticRoot, &button);
    PrSemanticNodeDesc box = prSemanticNodeDescDefault(PrSemanticRole_Document);
    box.key = 9;
    PrSemanticNode content = prSemanticTreeAppendNode(window, kPrSemanticRoot, &box);
    PrSemanticPlacement placement{.offset = PrVec2{0, 50}, .scale = 1, .clip = PrRect{0, 0, 200, 200}};
    prSemanticTreeAppendTree(window, content, page, &placement, 1);
    prSemanticTreeDestroy(page);
    CHECK(prSemanticTreeNodeDesc(window, content).scope);
    CHECK(dump(window) == "application\n"
        "  button name=\"Back\" key=3\n"
        "  document key=9 scope\n"
        "    heading level=1 bounds=10,60,110,90\n"
        "      key 3\n");
    prSemanticTreeDestroy(window);
}

TEST_CASE("semantic: a selection spans the text of keys and a value, and the writers end with it") {
    PrSemanticTree* tree = prSemanticTreeCreate(nullptr);
    PrSemanticNodeDesc paragraph = prSemanticNodeDescDefault(PrSemanticRole_Paragraph);
    paragraph.key = 1;
    PrSemanticNode text = prSemanticTreeAppendNode(tree, kPrSemanticRoot, &paragraph);
    prSemanticTreeAppendKey(tree, text, 2, "Two new", 0, PrRect{});
    prSemanticTreeAppendKey(tree, text, 3, "messages", 0, PrRect{});
    PrSemanticNodeDesc field = prSemanticNodeDescDefault(PrSemanticRole_Textbox);
    field.key = 4;
    field.value = "draft";
    PrSemanticNode input = prSemanticTreeAppendNode(tree, kPrSemanticRoot, &field);

    PrSemanticSelection out{};
    CHECK(!prSemanticTreeSelection(tree, &out));
    PrSemanticSelection across{
        .anchor = PrSemanticTextPoint{.node = text, .key = 2, .offset = 4},
        .focus = PrSemanticTextPoint{.node = text, .key = 3, .offset = 8},
        .text = "new\nmessages",
    };
    prSemanticTreeSetSelection(tree, &across);
    REQUIRE(prSemanticTreeSelection(tree, &out));
    CHECK(out.text == "new\nmessages");
    CHECK(out.focus.key == 3);

    PrRawString outline = prRawStringEmpty();
    PrSemanticWriteDesc desc{.root = kPrSemanticRoot};
    prSemanticTreeWriteOutline(tree, &desc, &outline);
    CHECK(prRawStringView(&outline) == "document\n"
        "  paragraph @1\n"
        "    \"Two new messages\"\n"
        "  textbox = \"draft\" @4\n"
        "selection \"new messages\" @2+4..@3+8\n");
    prRawStringReset(&outline);

    // A selection backward in a field's value runs from its anchor to its focus before it.
    PrSemanticSelection caret{
        .anchor = PrSemanticTextPoint{.node = input, .offset = 5},
        .focus = PrSemanticTextPoint{.node = input, .offset = 2},
        .text = "aft",
    };
    prSemanticTreeSetSelection(tree, &caret);
    PrJsonWriter* writer = prJsonWriterCreate();
    prSemanticTreeWriteJson(tree, &desc, writer);
    CHECK(prJsonWriterText(writer) ==
        R"({"role":"document","selection":{"text":"aft","anchor":"4+5","focus":"4+2"},"children":[)"
        R"({"role":"paragraph","address":"1","children":["Two new messages"]},)"
        R"({"role":"textbox","value":"draft","address":"4"}]})");
    prJsonWriterDestroy(writer);

    prSemanticTreeSetSelection(tree, nullptr);
    CHECK(!prSemanticTreeSelection(tree, &out));
    prSemanticTreeDestroy(tree);
}

TEST_CASE("semantic: an embedded tree's selection is the tree's, in the scope of the node that embeds it") {
    PrSemanticTree* page = prSemanticTreeCreate(nullptr);
    prSemanticTreeAppendKey(page, kPrSemanticRoot, 7, "Hello world", 0, PrRect{});
    PrSemanticSelection word{
        .anchor = PrSemanticTextPoint{.node = kPrSemanticRoot, .key = 7, .offset = 6},
        .focus = PrSemanticTextPoint{.node = kPrSemanticRoot, .key = 7, .offset = 11},
        .text = "world",
    };
    prSemanticTreeSetSelection(page, &word);

    PrSemanticTree* window = prSemanticTreeCreate(nullptr);
    PrSemanticNodeDesc box = prSemanticNodeDescDefault(PrSemanticRole_Document);
    box.key = 40;
    PrSemanticNode content = prSemanticTreeAppendNode(window, kPrSemanticRoot, &box);
    PrSemanticPlacement placement{.scale = 1, .clip = PrRect{0, 0, 100, 100}};
    prSemanticTreeAppendTree(window, content, page, &placement, 1);
    prSemanticTreeDestroy(page);

    PrSemanticSelection out{};
    REQUIRE(prSemanticTreeSelection(window, &out));
    CHECK(out.anchor.node == content);
    CHECK(out.text == "world");
    PrRawString point = prRawStringEmpty();
    prSemanticTextPointFormat(window, out.focus, &point);
    CHECK(prRawStringView(&point) == "40/7+11");
    prRawStringReset(&point);
    prSemanticTreeDestroy(window);
}

TEST_CASE("semantic: states and actions have names, and an action is found by its name") {
    CHECK(prSemanticStateName(PrSemanticStateFlag_Focusable) == "focusable");
    CHECK(prSemanticStateName(PrSemanticStateFlag_Ranged) == "ranged");
    CHECK(prSemanticCurrentName(PrSemanticCurrent_None) == "");
    CHECK(prSemanticCurrentName(PrSemanticCurrent_Page) == "page");
    CHECK(prSemanticCurrentName(PrSemanticCurrent_Time) == "time");
    CHECK(prSemanticSortName(PrSemanticSort_None) == "");
    CHECK(prSemanticSortName(PrSemanticSort_Descending) == "descending");
    CHECK(prSemanticPopupName(PrSemanticPopup_None) == "");
    CHECK(prSemanticPopupName(PrSemanticPopup_Listbox) == "listbox");
    CHECK(prSemanticStateName(PrSemanticStateFlag_Checked | PrSemanticStateFlag_Checkable).size == 0);
    for (uint32_t bit = 0; bit < kPrSemanticActionCount; ++bit) {
        PrSemanticActionFlags action = PrSemanticActionFlags(1u << bit);
        CHECK(prSemanticActionFromName(prSemanticActionName(action)) == action);
    }
    CHECK(prSemanticActionName(PrSemanticActionFlag_ScrollIntoView) == "scrollIntoView");
    CHECK(prSemanticActionName(PrSemanticActionFlag_ShowMenu) == "showMenu");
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
    PrSemanticPlacement placement{.scale = 1, .clip = PrRect{0, 0, 100, 100}};
    prSemanticTreeAppendTree(window, content, page, &placement, 1);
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
    prSemanticTreeAppendKey(tree, node, 5, {}, 0, PrRect{});
    PrJsonWriter* writer = prJsonWriterCreate();
    PrSemanticWriteDesc all{.root = kPrSemanticRoot};
    prSemanticTreeWriteJson(tree, &all, writer);
    CHECK(prJsonWriterText(writer) == R"({"role":"application","name":"Mixer","children":[{"role":"slider","name":"Volume",)"
        R"("range":[0.5,0,1],"states":["focusable"],"actions":["increment","decrement"],"bounds":[10,20,100,20],)"
        R"("address":"5"}]})");
    prJsonWriterDestroy(writer);
    prSemanticTreeDestroy(tree);
}

TEST_CASE("semantic: a node names the nodes that it controls and that are active in it by their addresses") {
    PrSemanticNodeDesc root = prSemanticNodeDescDefault(PrSemanticRole_Application);
    PrSemanticTree* tree = prSemanticTreeCreate(&root);
    // An embedded producer's combobox, whose keys are its own, names its list and the list's active option.
    PrSemanticNodeDesc frame = prSemanticNodeDescDefault(PrSemanticRole_Group);
    frame.key = 9;
    frame.scope = true;
    PrSemanticNode embedded = prSemanticTreeAppendNode(tree, kPrSemanticRoot, &frame);
    PrSemanticNodeDesc field = prSemanticNodeDescDefault(PrSemanticRole_Combobox);
    field.name = "Fruit";
    field.key = 1;
    field.controls = 2;
    field.activeDescendant = 3;
    prSemanticTreeAppendNode(tree, embedded, &field);
    PrSemanticNodeDesc list = prSemanticNodeDescDefault(PrSemanticRole_Listbox);
    list.key = 2;
    PrSemanticNode box = prSemanticTreeAppendNode(tree, embedded, &list);
    PrSemanticNodeDesc option = prSemanticNodeDescDefault(PrSemanticRole_Option);
    option.name = "Apple";
    option.key = 3;
    prSemanticTreeAppendNode(tree, box, &option);

    PrSemanticWriteDesc all{.root = kPrSemanticRoot};
    PrRawString out = prRawStringEmpty();
    prSemanticTreeWriteOutline(tree, &all, &out);
    CHECK(prRawStringView(&out) == "application\n"
        "  group @9\n"
        "    combobox \"Fruit\" @9/1 controls=@9/2 active=@9/3\n"
        "    listbox @9/2\n"
        "      option \"Apple\" @9/3\n");
    prRawStringReset(&out);
    PrJsonWriter* writer = prJsonWriterCreate();
    PrSemanticWriteDesc one{.root = 2};
    prSemanticTreeWriteJson(tree, &one, writer);
    CHECK(prJsonWriterText(writer) ==
        R"({"role":"combobox","name":"Fruit","address":"9/1","controls":"9/2","activeDescendant":"9/3"})");
    prJsonWriterDestroy(writer);
    PrSemanticAddress active{};
    REQUIRE(prSemanticAddressParse("9/3", &active));
    CHECK(prSemanticTreeNodeDesc(tree, prSemanticTreeFindAddress(tree, &active)).name == "Apple");
    prSemanticTreeDestroy(tree);
}

TEST_CASE("semantic: an outline writes a control's placeholder after its value") {
    PrSemanticTree* tree = prSemanticTreeCreate(nullptr);
    PrSemanticNodeDesc search = prSemanticNodeDescDefault(PrSemanticRole_Searchbox);
    search.name = "Search";
    search.value = "mail";
    search.placeholder = "From or subject";
    prSemanticTreeAppendNode(tree, kPrSemanticRoot, &search);
    PrRawString out = prRawStringEmpty();
    PrSemanticWriteDesc desc{.root = kPrSemanticRoot};
    prSemanticTreeWriteOutline(tree, &desc, &out);
    CHECK(prRawStringView(&out) == "document\n  searchbox \"Search\" = \"mail\" placeholder=\"From or subject\"\n");
    prRawStringReset(&out);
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
    prSemanticTreeAppendKey(tree, panel, 2, "Two   new", 0, PrRect{0, 0, 40, 10});
    prSemanticTreeAppendKey(tree, panel, 3, "messages", 0, PrRect{40, 0, 90, 10});
    PrSemanticNodeDesc send = prSemanticNodeDescDefault(PrSemanticRole_Button);
    send.name = "Send";
    send.actions = PrSemanticActionFlag_Press;
    send.states = PrSemanticStateFlag_Focusable;
    send.key = 4;
    send.bounds = PrRect{10, 50, 60.5f, 70};
    PrSemanticNode button = prSemanticTreeAppendNode(tree, panel, &send);
    // The button's text repeats its name, which it takes from its content.
    prSemanticTreeAppendKey(tree, button, 5, "Send", 0, PrRect{});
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

TEST_CASE("semantic: a point finds the deepest node that shows there, the later of overlapping siblings") {
    PrSemanticNodeDesc root = prSemanticNodeDescDefault(PrSemanticRole_Document);
    root.bounds = PrRect{0, 0, 100, 100};
    PrSemanticTree* tree = prSemanticTreeCreate(&root);
    PrSemanticNodeDesc box = prSemanticNodeDescDefault(PrSemanticRole_Group);
    box.bounds = PrRect{10, 10, 50, 50};
    PrSemanticNode first = prSemanticTreeAppendNode(tree, kPrSemanticRoot, &box);
    PrSemanticNodeDesc button = prSemanticNodeDescDefault(PrSemanticRole_Button);
    button.bounds = PrRect{20, 20, 30, 30};
    PrSemanticNode inner = prSemanticTreeAppendNode(tree, first, &button);
    // A child that shows outside its parent, as a positioned box does.
    PrSemanticNodeDesc outside = prSemanticNodeDescDefault(PrSemanticRole_Link);
    outside.bounds = PrRect{150, 150, 160, 160};
    PrSemanticNode far = prSemanticTreeAppendNode(tree, first, &outside);
    box.bounds = PrRect{40, 40, 60, 60};
    PrSemanticNode second = prSemanticTreeAppendNode(tree, kPrSemanticRoot, &box);
    // A node without bounds of its own shows where its keys do.
    PrSemanticNodeDesc paragraph = prSemanticNodeDescDefault(PrSemanticRole_Paragraph);
    PrSemanticNode text = prSemanticTreeAppendNode(tree, kPrSemanticRoot, &paragraph);
    prSemanticTreeAppendKey(tree, text, 4, "words", 0, PrRect{70, 70, 90, 80});

    CHECK(prSemanticTreeNodeAt(tree, 0, PrVec2{25, 25}) == inner);
    CHECK(prSemanticTreeNodeAt(tree, 0, PrVec2{12, 12}) == first);
    CHECK(prSemanticTreeNodeAt(tree, 0, PrVec2{45, 45}) == second);
    CHECK(prSemanticTreeNodeAt(tree, 0, PrVec2{155, 155}) == far);
    CHECK(prSemanticTreeNodeAt(tree, 0, PrVec2{75, 75}) == text);
    CHECK(prSemanticTreeNodeAt(tree, 0, PrVec2{95, 5}) == kPrSemanticRoot);
    CHECK(prSemanticTreeNodeAt(tree, 0, PrVec2{200, 200}) == kPrSemanticNodeNone);
    // A change to the tree is found by the next query.
    button.bounds = PrRect{80, 10, 90, 20};
    prSemanticTreeNodeSetDesc(tree, inner, &button);
    CHECK(prSemanticTreeNodeAt(tree, 0, PrVec2{25, 25}) == first);
    CHECK(prSemanticTreeNodeAt(tree, 0, PrVec2{85, 15}) == inner);
    prSemanticTreeDestroy(tree);
}

TEST_CASE("semantic: a paged tree's structure comes first, and each page's text and bounds fill in as it is read") {
    PrSemanticTree* tree = prSemanticTreeCreate(nullptr);
    PageReading reading;
    PrSemanticPageReader reader{.context = &reading, .read = PageReading::read};
    prSemanticTreeSetPages(tree, 3, &reader);
    CHECK(prSemanticTreePageCount(tree) == 3);
    PrSemanticNodeDesc paragraph = prSemanticNodeDescDefault(PrSemanticRole_Paragraph);
    reading.paragraph = prSemanticTreeAppendNode(tree, kPrSemanticRoot, &paragraph);
    for (uint32_t page = 1; page <= 3; ++page)
        prSemanticTreeAppendKey(tree, reading.paragraph, 9 + page, {}, page, PrRect{});
    CHECK(!prSemanticTreePageIsRead(tree, 2));
    CHECK(prSemanticTreeItem(tree, reading.paragraph, 1).page == 2);
    CHECK(prSemanticTreeItem(tree, reading.paragraph, 1).text.size == 0);
    // An unread page shows nothing, and asking where a point is reads nothing.
    CHECK(prSemanticTreeNodeAt(tree, 2, PrVec2{20, 15}) == kPrSemanticNodeNone);
    CHECK(reading.reads == 0);

    uint64_t revision = prSemanticTreeRevision(tree);
    prSemanticTreeReadPage(tree, 2);
    CHECK(prSemanticTreeRevision(tree) != revision);
    prSemanticTreeReadPage(tree, 2);
    CHECK(reading.reads == 1);
    CHECK(prSemanticTreePageIsRead(tree, 2));
    CHECK(!prSemanticTreePageIsRead(tree, 1));
    CHECK(prSemanticTreeItem(tree, reading.paragraph, 1).text == "Page 2");
    CHECK(prSemanticTreeItem(tree, reading.paragraph, 0).text.size == 0);
    CHECK(dump(tree) == "document\n"
        "  paragraph\n"
        "    key 10 p1\n"
        "    key 11 p2 \"Page 2\"\n"
        "    key 12 p3\n"
        "  paragraph\n"
        "    key 30 p2 \"More\"\n");

    // A point finds what shows there on its page alone, as queries move from page to page.
    CHECK(prSemanticTreeNodeAt(tree, 2, PrVec2{20, 15}) == reading.paragraph);
    CHECK(prSemanticTreeNodeAt(tree, 2, PrVec2{20, 35}) == reading.paragraph + 1);
    CHECK(prSemanticTreeNodeAt(tree, 3, PrVec2{20, 15}) == kPrSemanticNodeNone);
    CHECK(prSemanticTreeNodeAt(tree, 2, PrVec2{20, 15}) == reading.paragraph);
    PrRect extent = prSemanticTreeNodeExtent(tree, kPrSemanticRoot, 2);
    CHECK(extent.top == 10);
    CHECK(extent.bottom == 40);
    CHECK(prRectIsEmpty(prSemanticTreeNodeExtent(tree, kPrSemanticRoot, 1)));

    // An outline shows each page's content where it is known, and keeps what is not read yet among what shows.
    auto outline = [&](PrSemanticWriteFlags flags) {
        PrRawString out = prRawStringEmpty();
        PrSemanticWriteDesc desc{.root = kPrSemanticRoot, .flags = flags};
        prSemanticTreeWriteOutline(tree, &desc, &out);
        String text(prRawStringView(&out));
        prRawStringReset(&out);
        return text;
    };
    CHECK(outline(PrSemanticWriteFlag_Shown) == "document\n"
        "  paragraph\n"
        "    \"Page 2\"\n"
        "  paragraph\n"
        "    \"More\"\n");
    prSemanticTreeReadPage(tree, 1);
    prSemanticTreeReadPage(tree, 3);
    CHECK(reading.reads == 3);
    // A page that was read since a query of it shows its content.
    CHECK(prSemanticTreeNodeAt(tree, 1, PrVec2{20, 15}) == reading.paragraph);
    CHECK(outline(0) == "document\n"
        "  paragraph\n"
        "    \"Page 1 Page 2 Page 3\"\n"
        "  paragraph\n"
        "    \"More\"\n");
    prSemanticTreeDestroy(tree);
}

TEST_CASE("semantic: an embedded paged tree places each page where it shows, and its destinations go with them") {
    PrSemanticTree* pages = prSemanticTreeCreate(nullptr);
    prSemanticTreeSetPages(pages, 2, nullptr);
    CHECK(prSemanticTreePageIsRead(pages, 1));
    PrSemanticNodeDesc heading = prSemanticNodeDescDefault(PrSemanticRole_Heading);
    heading.level = 1;
    heading.page = 2;
    heading.bounds = PrRect{10, 10, 50, 20};
    PrSemanticNode h1 = prSemanticTreeAppendNode(pages, kPrSemanticRoot, &heading);
    prSemanticTreeAppendKey(pages, h1, 7, "Title", 2, PrRect{10, 10, 50, 20});
    PrSemanticNodeDesc link = prSemanticNodeDescDefault(PrSemanticRole_Link);
    link.destination.page = 2;
    link.destination.point = PrVec2{kPrF32Nan, 10};
    link.destination.name = "title";
    PrSemanticNode a = prSemanticTreeAppendNode(pages, kPrSemanticRoot, &link);
    prSemanticTreeAppendKey(pages, a, 8, "Go", 1, PrRect{10, 80, 30, 90});
    CHECK(dump(pages) == "document\n"
        "  heading level=1 bounds=p2:10,10,50,20\n"
        "    key 7 p2 \"Title\"\n"
        "  link to=p2:?,10 named=\"title\"\n"
        "    key 8 p1 \"Go\"\n");

    // The first page shows at half its size from 100, 0, cut off at 40 down; the second, below it, at 100, 100.
    PrSemanticTree* window = prSemanticTreeCreate(nullptr);
    PrSemanticNodeDesc box = prSemanticNodeDescDefault(PrSemanticRole_Group);
    box.key = 1;
    PrSemanticNode viewer = prSemanticTreeAppendNode(window, kPrSemanticRoot, &box);
    const PrSemanticPlacement placements[] = {
        {.offset = PrVec2{100, 0}, .scale = 0.5f, .clip = PrRect{100, 0, 200, 40}},
        {.offset = PrVec2{100, 100}, .scale = 0.5f, .clip = PrRect{100, 100, 200, 200}},
    };
    prSemanticTreeAppendTree(window, viewer, pages, placements, 2);
    CHECK(dump(window) == "document\n"
        "  group key=1 scope\n"
        "    heading level=1 bounds=105,105,125,110\n"
        "      key 7 \"Title\"\n"
        "    link to=?,105 named=\"title\"\n"
        "      key 8 \"Go\"\n");
    // The link's text shows below the clip of its page, so nowhere.
    CHECK(prRectIsEmpty(prSemanticTreeItem(window, viewer + 2, 0).bounds));
    CHECK(prSemanticTreeNodeAt(window, 0, PrVec2{110, 107}) == viewer + 1);
    prSemanticTreeDestroy(window);
    prSemanticTreeDestroy(pages);
}

TEST_CASE("semantic: a cell's header cells are nodes, which may follow it, and an embedded copy keeps them") {
    PrSemanticTree* tree = prSemanticTreeCreate(nullptr);
    PrSemanticNodeDesc table = prSemanticNodeDescDefault(PrSemanticRole_Table);
    table.description = "Sales by quarter";
    PrSemanticNode t = prSemanticTreeAppendNode(tree, kPrSemanticRoot, &table);
    PrSemanticNodeDesc cell = prSemanticNodeDescDefault(PrSemanticRole_Cell);
    PrSemanticNode data = prSemanticTreeAppendNode(tree, t, &cell);
    PrSemanticNodeDesc header = prSemanticNodeDescDefault(PrSemanticRole_ColumnHeader);
    header.headerScope = PrSemanticScope_Column;
    PrSemanticNode q1 = prSemanticTreeAppendNode(tree, t, &header);
    header.headerScope = PrSemanticScope_Row;
    PrSemanticNode west = prSemanticTreeAppendNode(tree, t, &header);
    uint32_t count = 9;
    CHECK(prSemanticTreeNodeHeaders(tree, data, &count) == nullptr);
    CHECK(count == 0);
    const PrSemanticNode headers[] = {west, q1};
    prSemanticTreeNodeSetHeaders(tree, data, headers, 2);
    const PrSemanticNode* read = prSemanticTreeNodeHeaders(tree, data, &count);
    REQUIRE(count == 2);
    CHECK(read[0] == west);
    CHECK(read[1] == q1);
    CHECK(dump(tree) == "document\n"
        "  table description=\"Sales by quarter\"\n"
        "    cell headers=4,3\n"
        "    columnheader scope=column\n"
        "    columnheader scope=row\n");

    PrSemanticTree* window = prSemanticTreeCreate(nullptr);
    PrSemanticNodeDesc box = prSemanticNodeDescDefault(PrSemanticRole_Group);
    box.key = 1;
    PrSemanticNode content = prSemanticTreeAppendNode(window, kPrSemanticRoot, &box);
    PrSemanticPlacement placement{.scale = 1, .clip = PrRect{0, 0, 100, 100}};
    prSemanticTreeAppendTree(window, content, tree, &placement, 1);
    read = prSemanticTreeNodeHeaders(window, content + 2, &count);
    REQUIRE(count == 2);
    CHECK(read[0] == content + 4);
    CHECK(read[1] == content + 3);
    // Fewer headers take the place of more.
    prSemanticTreeNodeSetHeaders(tree, data, headers + 1, 1);
    read = prSemanticTreeNodeHeaders(tree, data, &count);
    REQUIRE(count == 1);
    CHECK(read[0] == q1);
    prSemanticTreeDestroy(window);
    prSemanticTreeDestroy(tree);
}

TEST_CASE("semantic: a node keeps its producer's own name of its type beside the standard type it maps to") {
    PrSemanticTree* tree = prSemanticTreeCreate(nullptr);
    PrSemanticNodeDesc custom = prSemanticNodeDescDefault(PrSemanticRole_Generic);
    custom.structure = PrSemanticStructure_Warichu;
    custom.typeName = "Comment";
    PrSemanticNode node = prSemanticTreeAppendNode(tree, kPrSemanticRoot, &custom);
    CHECK(prSemanticTreeNodeDesc(tree, node).typeName == "Comment");
    CHECK(dump(tree) == "document\n"
        "  generic/Warichu type=\"Comment\"\n");
    prSemanticTreeDestroy(tree);
}
