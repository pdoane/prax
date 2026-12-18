#include "pr/command.h"
#include "pr/dom.h"
#include "pr/html.h"
#include "pr/html_page.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "examples/page_editor/document.h"
#include "examples/page_editor/editor.h"
#include "tools/harness/harness_clock.h"

#include "tools/harness/test.h"

using namespace harness;
using namespace page_editor;

namespace {

// An editor of a page with no fonts, whose document starts as `source`, with its commands in a registry.
struct Edited {
    PrHtmlPage* page;
    PageEditor editor;
    PrCommandRegistry* commands = prCommandRegistryCreate();
    PrAppKeymap* keymap = prAppKeymapCreate();

    explicit Edited(const char* source) {
        PrHtmlHost host = prHtmlHostDefault(systemClock());
        page = prHtmlPageCreate(&host);
        editor.doc.page = page;
        editorOpenSource(editor, source);
        editorCommandsAdd(editor, commands, keymap);
    }
    Edited(const Edited&) = delete;
    Edited& operator=(const Edited&) = delete;
    ~Edited() {
        documentClose(editor.doc);
        prCommandRegistryDestroy(commands);
        prAppKeymapDestroy(keymap);
        prHtmlPageDestroy(page);
    }

    String outline() { return documentOutline(editor.doc, 0, 0); }

    // Returns the text content of the element whose id is `id`.
    String textOf(const char* id) {
        PrDomElement* element = prDomNodeGetElementById(prDomDocumentAsNode(documentDom(editor.doc)), id);
        REQUIRE(element != nullptr);
        return String::adopt(prDomNodeTextContent(prDomElementAsNode(element)));
    }

    // Returns the id of the element that `id` names in the document.
    uint64_t byId(const char* id) {
        PrDomElement* element = prDomNodeGetElementById(prDomDocumentAsNode(documentDom(editor.doc)), id);
        REQUIRE(element != nullptr);
        return documentId(editor.doc, prDomElementAsNode(element));
    }
};

} // namespace

TEST_CASE("page editor: each edit is a step of the history, which undo takes back and redo makes again") {
    Edited e("<!DOCTYPE html><html><head></head><body><main id=m><p id=p>Hello</p></main></body></html>");
    String original = e.outline();
    uint64_t main = e.byId("m");
    uint64_t p = e.byId("p");
    PageDocument& doc = e.editor.doc;
    String error;
    Array<uint64_t> inserted;
    auto step = [&](auto edit) {
        prUndoHistoryBegin(doc.history, "test");
        bool ok = edit();
        prUndoHistoryEnd(doc.history);
        return ok;
    };
    REQUIRE(step([&] { return documentInsert(doc, main, p, "<h1>Title</h1>", &inserted, &error); }));
    REQUIRE(inserted.count() == 1);
    uint64_t h1 = inserted[0];
    REQUIRE(step([&] { return documentSetAttribute(doc, h1, "class", "big", false, &error); }));
    REQUIRE(step([&] { return documentSetText(doc, p, "Goodbye", &error); }));
    REQUIRE(step([&] { return documentSetStyle(doc, p, "color", "red", &error); }));
    REQUIRE(step([&] { return documentMove(doc, p, main, h1, &error); }));
    String edited = e.outline();
    String expected = format("    #{} main id=\"m\"\n      #{} p id=\"p\" style=\"color: red;\" \"Goodbye\"\n"
        "      #{} h1 class=\"big\" \"Title\"\n", main, p, h1);
    CHECK(prStringEndsWith(edited, expected));
    CHECK(documentEdited(doc));

    // A node cannot move inside itself, and a failed edit changes nothing.
    CHECK_FALSE(documentMove(doc, main, p, 0, &error));
    CHECK(error == format("The node {} cannot move inside itself.", main));
    CHECK(e.outline() == edited);

    for (uint32_t i = 0; i < 5; ++i)
        CHECK(documentUndo(doc));
    CHECK_FALSE(documentUndo(doc));
    CHECK(e.outline() == original);
    for (uint32_t i = 0; i < 5; ++i)
        CHECK(documentRedo(doc));
    CHECK(e.outline() == edited);
}

TEST_CASE("page editor: the commands edit the document, answer with what they made, and say why they fail") {
    Edited e("<!DOCTYPE html><body><ul id=list><li>One</li></ul></body>");
    PageEditor& editor = e.editor;
    uint64_t list = e.byId("list");
    CHECK(editorRun(editor, "page.insert", format(R"({{"parent":{},"html":"<li>Two</li><li>Three</li>"}})", list)));
    CHECK(e.textOf("list") == "OneTwoThree");
    // The first node inserted is selected, which page.delete removes.
    CHECK(editorRun(editor, "page.delete", ""));
    CHECK(e.textOf("list") == "OneThree");
    CHECK(editor.selected == 0);
    CHECK(editorRun(editor, "edit.undo", ""));
    CHECK_FALSE(editorRun(editor, "page.setText", R"({"node":999,"text":"x"})"));
    CHECK(editor.status == "No node has the id 999.");
    CHECK_FALSE(editorRun(editor, "page.setStyle", format(R"({{"node":{},"property":"colour","value":"red"}})", list)));
    CHECK(editor.status == "colour is not a style property.");
    // The document serializes as a file holds it.
    String html = documentSerialize(editor.doc);
    CHECK(html == "<!DOCTYPE html><html><head></head><body><ul id=\"list\"><li>One</li><li>Two</li><li>Three</li>"
        "</ul></body></html>");
}

TEST_CASE("page editor: markup goes before a text as before an element, and undo takes it out") {
    Edited e("<!DOCTYPE html><body><p id=p>Hello <i>there</i></p></body>");
    PageDocument& doc = e.editor.doc;
    uint64_t p = e.byId("p");
    uint64_t text = documentId(doc, prDomNodeFirstChild(documentNode(doc, p)));
    String error;
    Array<uint64_t> inserted;
    prUndoHistoryBegin(doc.history, "test");
    REQUIRE(documentInsert(doc, p, text, "<b>Oh</b>, ", &inserted, &error));
    prUndoHistoryEnd(doc.history);
    CHECK(inserted.count() == 2);
    CHECK(e.textOf("p") == "Oh, Hello there");
    CHECK(documentUndo(doc));
    CHECK(e.textOf("p") == "Hello there");
}

TEST_CASE("page editor: every command that takes no required argument is in a menu, which a person reaches") {
    Edited e("<!DOCTYPE html><body></body>");
    Array<PrStringView> inMenus;
    for (const EditorMenu& menu : editorMenus()) {
        for (PrStringView id : menu.items)
            inMenus.push(id);
    }
    for (uint32_t i = 0; i < prCommandRegistryCount(e.commands); ++i) {
        PrCommandDesc desc = prCommandRegistryCommand(e.commands, i);
        bool required = false;
        for (uint32_t p = 0; p < desc.paramCount; ++p)
            required = required || desc.params[p].required;
        if (required || (desc.flags & PrCommandFlag_Hidden) != 0)
            continue;
        INFO(String(desc.id));
        CHECK(inMenus.contains(desc.id));
    }
}

TEST_CASE("page editor: an element of the catalog goes after the selection, or into a selected container") {
    Edited e("<!DOCTYPE html><body><p id=p>Text</p><section id=s></section></body>");
    PageEditor& editor = e.editor;
    editor.selected = e.byId("p");
    REQUIRE(editorRun(editor, "insert.button", ""));
    editor.selected = e.byId("s");
    REQUIRE(editorRun(editor, "insert.paragraph", ""));
    CHECK(documentSerialize(editor.doc) == "<!DOCTYPE html><html><head></head><body><p id=\"p\">Text</p>"
        "<button type=\"button\">Button</button><section id=\"s\"><p>Paragraph</p></section></body></html>");
    // The element inserted last is selected, and undo takes out each insert.
    CHECK(documentTagName(documentNode(editor.doc, editor.selected)) == "p");
    REQUIRE(editorRun(editor, "edit.undo", ""));
    REQUIRE(editorRun(editor, "edit.undo", ""));
    CHECK(documentSerialize(editor.doc) == "<!DOCTYPE html><html><head></head><body><p id=\"p\">Text</p>"
        "<section id=\"s\"></section></body></html>");
}
