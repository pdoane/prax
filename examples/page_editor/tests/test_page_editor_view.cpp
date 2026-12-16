#include "pr/command.h"
#include "pr/dom.h"
#include "pr/html_page.h"
#include "pr/semantic.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/ui.h"
#include "pr/ui_command.h"

#include "examples/page_editor/document.h"
#include "examples/page_editor/editor.h"
#include "examples/page_editor/view.h"
#include "tools/harness/harness_clock.h"
#include "tools/harness/kit_fixture.h"

#include "tools/harness/test.h"

using namespace harness;
using namespace page_editor;

namespace {

constexpr PrStringView kPage = "<!DOCTYPE html><html><head><title>Notes</title></head><body><h1 id=h>Notes</h1>"
    "<p id=p>First</p></body></html>";

// The editor's window in a fixture, as a person uses it: each step queues input, as a person's hands give it, and the
// frame after it drains, so that the step's input is resolved when the test reads the editor and the window.
struct Window {
    KitFixture f;
    PrHtmlPage* page;
    PageEditor editor;
    ViewState view;
    PrCommandRegistry* commands = prCommandRegistryCreate();
    PrAppKeymap* keymap = prAppKeymapCreate();

    explicit Window(PrStringView source) {
        PrHtmlHost host = prHtmlHostDefault(systemClock());
        page = prHtmlPageCreate(&host);
        editor.doc.page = page;
        editorOpenSource(editor, source);
        editorCommandsAdd(editor, commands, keymap);
        f.drain = true;
        f.build = [this](PrLayoutNode root) {
            prUiCommandScope(f.ui, root, commands, keymap, "");
            viewBuild(f.kit, root, editor, view, 1);
        };
        f.frame();
    }
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;
    ~Window() {
        documentClose(editor.doc);
        prCommandRegistryDestroy(commands);
        prAppKeymapDestroy(keymap);
        prHtmlPageDestroy(page);
    }

    // Returns what the window shows, as its semantic tree.
    PrSemanticTree* shown() {
        PrSemanticTree* tree = prSemanticTreeCreate(nullptr);
        prUiSemanticAppend(f.ui, kPrUiViewportMain, tree, kPrSemanticRoot);
        return tree;
    }

    // Returns the nodes of `role` named `name` that the window shows, in the group named `group` if it is not empty,
    // and writes the first to `found`.
    uint32_t find(PrSemanticTree* tree, PrSemanticRole role, PrStringView name, PrStringView group, PrSemanticNode* found) {
        PrSemanticNode root = kPrSemanticRoot;
        if (group.size != 0) {
            PrSemanticQuery groups{.role = PrSemanticRole_Group, .name = group};
            if (prSemanticTreeFind(tree, kPrSemanticRoot, &groups, &root) != 1)
                return 0;
        }
        PrSemanticQuery query{.role = role, .name = name};
        return prSemanticTreeFind(tree, root, &query, found);
    }

    // What the window shows of a node, copied out of the tree that the window made: its states, its value and where it
    // shows.
    struct Shown {
        PrSemanticStateFlags states = 0;
        String value;
        PrRect bounds{};
    };

    // Returns what the window shows of the one node of `role` named `name`, in the group named `group` if it is not
    // empty, which the test requires.
    Shown node(PrSemanticRole role, PrStringView name, PrStringView group = {}) {
        PrSemanticTree* tree = shown();
        PrSemanticNode found = kPrSemanticNodeNone;
        uint32_t count = find(tree, role, name, group, &found);
        PrRawString written = prRawStringEmpty();
        PrSemanticWriteDesc write{.root = kPrSemanticRoot};
        prSemanticTreeWriteOutline(tree, &write, &written);
        String outline(prRawStringView(&written));
        prRawStringReset(&written);
        Shown node;
        if (count == 1) {
            PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(tree, found);
            node = Shown{.states = desc.states, .value = String(desc.value), .bounds = desc.bounds};
        }
        prSemanticTreeDestroy(tree);
        INFO("role ", prSemanticRoleName(role), ", name ", name, ", group ", group, ", in the window:\n", outline);
        REQUIRE(count == 1);
        return node;
    }

    // Returns true if the window shows a node of `role` named `name`.
    bool shows(PrSemanticRole role, PrStringView name) {
        PrSemanticTree* tree = shown();
        PrSemanticNode found = kPrSemanticNodeNone;
        bool any = find(tree, role, name, {}, &found) != 0;
        prSemanticTreeDestroy(tree);
        return any;
    }

    // Clicks the middle of the node of `role` named `name`, in the group named `group` if it is not empty, and runs the
    // frame that resolves the click.
    void click(PrSemanticRole role, PrStringView name, PrStringView group = {}) {
        f.click(center(role, name, group));
        f.frame();
    }

    // Returns the middle of the node of `role` named `name`, in the group named `group` if it is not empty.
    PrVec2 center(PrSemanticRole role, PrStringView name, PrStringView group = {}) {
        PrRect bounds = node(role, name, group).bounds;
        return PrVec2{(bounds.left + bounds.right) / 2, (bounds.top + bounds.bottom) / 2};
    }

    // Presses `key` with `modifiers`, and runs the frame that resolves it.
    void press(PrAppKey key, PrAppModifierFlags modifiers = 0) {
        f.key(key, modifiers);
        f.frame();
    }

    // Types `text`, and runs the frame that resolves it.
    void type(PrStringView text) {
        f.type(text);
        f.frame();
    }

    // Returns the outline of the page's document (documentOutline).
    String outline() { return documentOutline(editor.doc, 0, 0); }

    // Returns the id of the element that the page's document names `id`.
    uint64_t byId(const char* id) {
        PrDomElement* element = prDomNodeGetElementById(prDomDocumentAsNode(documentDom(editor.doc)), id);
        REQUIRE(element != nullptr);
        return documentId(editor.doc, prDomElementAsNode(element));
    }
};

// Returns true if `first` comes before `second` in `text`, and both are in it.
bool before(const String& text, PrStringView first, PrStringView second) {
    size_t a = prStringFind(text, first);
    size_t b = prStringFind(text, second);
    return a < text.count() && b < text.count() && a < b;
}

} // namespace

TEST_CASE("page editor view: a person selects a paragraph in the tree, and inserts a form after it from the menu") {
    Window w(kPage);
    w.click(PrSemanticRole_TreeItem, "p#p");
    CHECK(w.editor.selected == w.byId("p"));
    CHECK((w.node(PrSemanticRole_TreeItem, "p#p").states & PrSemanticStateFlag_Selected) != 0);

    w.click(PrSemanticRole_MenuItem, "Insert");
    CHECK(w.shows(PrSemanticRole_MenuItem, "Form"));
    w.click(PrSemanticRole_MenuItem, "Form");
    CHECK_FALSE(w.shows(PrSemanticRole_MenuItem, "Form"));
    CHECK(before(w.outline(), "id=\"p\"", "form"));
    // The form is selected, and the inspector shows it.
    CHECK((w.node(PrSemanticRole_TreeItem, "form").states & PrSemanticStateFlag_Selected) != 0);
    CHECK(w.shows(PrSemanticRole_Textbox, "name"));

    // The toolbar's Undo takes the form out, and Redo puts it back.
    w.click(PrSemanticRole_Button, "Undo");
    CHECK_FALSE(prStringContains(w.outline(), "form"));
    CHECK_FALSE(w.shows(PrSemanticRole_TreeItem, "form"));
    w.click(PrSemanticRole_Button, "Redo");
    CHECK(prStringContains(w.outline(), "form"));
}

TEST_CASE("page editor view: the inspector sets a style property and adds an attribute as a person types them") {
    Window w(kPage);
    w.click(PrSemanticRole_TreeItem, "h1#h");
    // A style row's field runs its command as Enter is pressed.
    w.click(PrSemanticRole_Textbox, "color");
    w.type("red");
    w.press(PrAppKey_Enter);
    CHECK(prStringContains(w.outline(), "style=\"color: red;\""));
    CHECK(w.node(PrSemanticRole_Textbox, "color").value == "red");

    // The attributes' last row takes a name and a value, which Add sets.
    CHECK((w.node(PrSemanticRole_Button, "Add", "Attributes").states & PrSemanticStateFlag_Disabled) != 0);
    w.click(PrSemanticRole_Textbox, "name", "Attributes");
    w.type("class");
    w.click(PrSemanticRole_Textbox, "value", "Attributes");
    w.type("title");
    w.click(PrSemanticRole_Button, "Add", "Attributes");
    CHECK(prStringContains(w.outline(), "class=\"title\""));
    // The new attribute has a row of its own, and the last row is empty for the next one.
    CHECK(w.node(PrSemanticRole_Textbox, "class", "Attributes").value == "title");
    CHECK(w.node(PrSemanticRole_Textbox, "name", "Attributes").value.isEmpty());

    // A group's header closes it, and opens it again.
    w.click(PrSemanticRole_Button, "Style");
    CHECK_FALSE(w.shows(PrSemanticRole_Textbox, "color"));
    CHECK((w.node(PrSemanticRole_Button, "Style").states & PrSemanticStateFlag_Expanded) == 0);
    w.click(PrSemanticRole_Button, "Style");
    CHECK(w.node(PrSemanticRole_Textbox, "color").value == "red");
}

TEST_CASE("page editor view: the keys undo, and the command palette runs a command that a person searches for") {
    Window w(kPage);
    w.click(PrSemanticRole_TreeItem, "p#p");
    w.press(PrAppKey('P'), PrAppModifierFlags(PrAppModifierFlags(kPrAppPrimaryModifier) | PrAppModifierFlag_Shift));
    w.type("Heading");
    w.press(PrAppKey_Enter);
    CHECK(before(w.outline(), "id=\"p\"", "h2"));
    w.press(PrAppKey('Z'), kPrAppPrimaryModifier);
    CHECK_FALSE(prStringContains(w.outline(), "h2"));
}

TEST_CASE("page editor view: a burst of input that a person gives at once resolves in the frame after it") {
    Window w(kPage);
    w.click(PrSemanticRole_TreeItem, "h1#h");
    // The clicks go where the window shows the fields and the button before the burst, as a person's hands do.
    PrVec2 name = w.center(PrSemanticRole_Textbox, "name", "Attributes");
    PrVec2 value = w.center(PrSemanticRole_Textbox, "value", "Attributes");
    PrVec2 add = w.center(PrSemanticRole_Button, "Add", "Attributes");
    w.f.click(name);
    w.f.type("class");
    w.f.click(value);
    w.f.type("title");
    w.f.click(add);
    w.f.frame();
    CHECK(prStringContains(w.outline(), "class=\"title\""));
}

