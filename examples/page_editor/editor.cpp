// The page editor's commands (editor.h).

#include "examples/page_editor/editor.h"

#include "pr/array.h"
#include "pr/construct.h"
#include "pr/count_of.h"
#include "pr/dom.h"
#include "pr/file.h"
#include "pr/file_path.h"
#include "pr/format.h"
#include "pr/json.h"
#include "pr/raw_string.h"

namespace page_editor {

namespace {

PageEditor& editorOf(void* PR_NULLABLE context) {
    return *static_cast<PageEditor*>(context);
}

// The arguments of a command, as one JSON object.
struct Args {
    PrJsonWriter* writer = prJsonWriterCreate();
    Args() { prJsonWriterBeginObject(writer); }
    Args(const Args&) = delete;
    Args& operator=(const Args&) = delete;
    ~Args() { prJsonWriterDestroy(writer); }
    void text(PrStringView key, PrStringView value) {
        prJsonWriterKey(writer, key);
        prJsonWriterString(writer, value);
    }
    PrStringView done() {
        prJsonWriterEndObject(writer);
        return prJsonWriterText(writer);
    }
};

constexpr CatalogElement kCatalog[] = {
    {"insert.heading", "Heading", "<h2>Heading</h2>"},
    {"insert.paragraph", "Paragraph", "<p>Paragraph</p>"},
    {"insert.link", "Link", "<a href=\"https://example.com/\">Link</a>"},
    {"insert.button", "Button", "<button type=\"button\">Button</button>"},
    {"insert.image", "Image", "<img src=\"\" alt=\"Image\">"},
    {"insert.list", "List", "<ul><li>Item</li></ul>"},
    {"insert.listItem", "List Item", "<li>Item</li>"},
    {"insert.section", "Section", "<section><h2>Section</h2></section>"},
    {
        "insert.form", "Form", "<form><label>Name <input type=\"text\" name=\"name\"></label> "
            "<button type=\"submit\">Submit</button></form>",
    },
    {"insert.textField", "Text Field", "<label>Label <input type=\"text\"></label>"},
    {"insert.checkbox", "Checkbox", "<label><input type=\"checkbox\"> Option</label>"},
    {"insert.divider", "Divider", "<hr>"},
};

String fileText(PrFileSystem* PR_NULLABLE files, PrStringView path, bool* found) {
    String text;
    *found = false;
    if (const PrBlob* blob = files != nullptr ? prFileOpen(files, path) : nullptr) {
        PrByteView bytes = prBlobBytes(blob);
        text = String(PrStringView{reinterpret_cast<const char*>(bytes.data), bytes.size});
        prBlobRelease(blob);
        *found = true;
    }
    return text;
}

// Runs an edit in a transaction of its command, which is one step of the history labeled with the command's id, and
// fails the call with the edit's error if it fails.
template <typename Edit>
void edit(PageEditor& e, PrCommandCall* call, PrStringView id, Edit run) {
    String error;
    prUndoHistoryBegin(e.doc.history, id);
    bool ok = run(error);
    prUndoHistoryEnd(e.doc.history);
    if (!ok)
        prCommandCallFail(call, PrStatus_InvalidData, error);
}

uint64_t idParam(PrCommandCall* call, PrStringView name) {
    int64_t value = prCommandCallInteger(call, name, 0);
    return value > 0 ? uint64_t(value) : 0;
}

// Keeps the selection on a node that is still in the document.
void keepSelection(PageEditor& e) {
    PrDomNode* node = documentNode(e.doc, e.selected);
    if (node == nullptr || !prDomNodeIsConnected(node))
        e.selected = 0;
}

void runTree(void* context, PrCommandCall* call) {
    PageEditor& e = editorOf(context);
    int64_t depth = prCommandCallInteger(call, "depth", 0);
    String outline = documentOutline(e.doc, idParam(call, "node"), depth > 0 ? uint32_t(depth) : 0);
    prCommandCallText(call, outline);
}

void runSelect(void* context, PrCommandCall* call) {
    PageEditor& e = editorOf(context);
    uint64_t id = idParam(call, "node");
    if (id != 0 && documentNode(e.doc, id) == nullptr) {
        prCommandCallFail(call, PrStatus_NotFound, format("No node has the id {}.", id));
        return;
    }
    e.selected = id;
    prUndoHistoryBreak(e.doc.history);
}

// Answers with the ids of the nodes that an insert made.
void writeInserted(PrCommandCall* call, const Array<uint64_t>& inserted) {
    PrJsonWriter* result = prCommandCallResult(call);
    if (result == nullptr)
        return;
    prJsonWriterBeginObject(result);
    prJsonWriterKey(result, "nodes");
    prJsonWriterBeginArray(result);
    for (uint64_t id : inserted)
        prJsonWriterNumber(result, double(id));
    prJsonWriterEndArray(result);
    prJsonWriterEndObject(result);
}

void runInsert(void* context, PrCommandCall* call) {
    PageEditor& e = editorOf(context);
    Array<uint64_t> inserted;
    edit(e, call, "page.insert", [&](String& error) {
        return documentInsert(e.doc, idParam(call, "parent"), idParam(call, "before"),
            prCommandCallString(call, "html", ""), &inserted, &error);
    });
    if (!inserted.isEmpty())
        e.selected = inserted[0];
    writeInserted(call, inserted);
}

// Returns true if an element of `tag` is one that holds others, into which an insert goes rather than after it.
bool isContainer(PrStringView tag) {
    static const PrStringView kContainers[] = {
        "body", "main", "section", "article", "aside", "nav", "header", "footer", "div", "form", "ul", "ol", "fieldset",
    };
    for (PrStringView container : kContainers) {
        if (tag == container)
            return true;
    }
    return false;
}

// Writes where an insert without a place goes: into the selected container at its end, or after the selected node, or
// at the end of the body if nothing is selected.
void insertPlace(PageEditor& e, uint64_t* parent, uint64_t* before) {
    PrDomNode* selected = documentNode(e.doc, e.selected);
    PrDomNode* parentNode = selected != nullptr ? prDomNodeParentNode(selected) : nullptr;
    PrStringView tag = selected != nullptr ? documentTagName(selected) : PrStringView{};
    if (selected != nullptr && parentNode != nullptr && documentElement(parentNode) != nullptr && tag != "html" &&
            tag != "head" && !isContainer(tag)) {
        *parent = documentId(e.doc, parentNode);
        PrDomNode* next = prDomNodeNextSibling(selected);
        *before = next != nullptr ? documentId(e.doc, next) : 0;
        return;
    }
    PrDomNode* target = selected != nullptr && isContainer(tag) ? selected : nullptr;
    if (target == nullptr) {
        PrDomElement* body = prDomDocumentBody(documentDom(e.doc));
        target = body != nullptr ? prDomElementAsNode(body) : nullptr;
    }
    *parent = target != nullptr ? documentId(e.doc, target) : 0;
    *before = 0;
}

void runInsertElement(void* context, PrCommandCall* call) {
    PageEditor& e = editorOf(context);
    PrStringView id = prCommandCallId(call);
    const CatalogElement* element = nullptr;
    for (const CatalogElement& entry : kCatalog) {
        if (entry.command == id)
            element = &entry;
    }
    PR_ASSERT(element != nullptr);
    uint64_t parent = 0;
    uint64_t before = 0;
    if (prCommandCallHas(call, "parent")) {
        parent = idParam(call, "parent");
        before = idParam(call, "before");
    } else {
        insertPlace(e, &parent, &before);
    }
    Array<uint64_t> inserted;
    edit(e, call, id, [&](String& error) {
        return documentInsert(e.doc, parent, before, element->markup, &inserted, &error);
    });
    if (!inserted.isEmpty())
        e.selected = inserted[0];
    writeInserted(call, inserted);
}

void runPalette(void* context, PrCommandCall*) {
    editorOf(context).paletteRequested = true;
}

void runRemove(void* context, PrCommandCall* call) {
    PageEditor& e = editorOf(context);
    edit(e, call, "page.remove", [&](String& error) { return documentRemove(e.doc, idParam(call, "node"), &error); });
    keepSelection(e);
}

void runDelete(void* context, PrCommandCall* call) {
    PageEditor& e = editorOf(context);
    edit(e, call, "page.delete", [&](String& error) { return documentRemove(e.doc, e.selected, &error); });
    keepSelection(e);
}

PrCommandStateFlags deleteState(void* context) {
    return editorOf(context).selected != 0 ? PrCommandStateFlags(0) : PrCommandStateFlags(PrCommandStateFlag_Disabled);
}

void runMove(void* context, PrCommandCall* call) {
    PageEditor& e = editorOf(context);
    edit(e, call, "page.move", [&](String& error) {
        return documentMove(e.doc, idParam(call, "node"), idParam(call, "parent"), idParam(call, "before"), &error);
    });
}

void runSetAttribute(void* context, PrCommandCall* call) {
    PageEditor& e = editorOf(context);
    edit(e, call, "page.setAttribute", [&](String& error) {
        bool remove = !prCommandCallHas(call, "value");
        return documentSetAttribute(e.doc, idParam(call, "node"), prCommandCallString(call, "name", ""),
            prCommandCallString(call, "value", ""), remove, &error);
    });
}

void runSetText(void* context, PrCommandCall* call) {
    PageEditor& e = editorOf(context);
    edit(e, call, "page.setText", [&](String& error) {
        return documentSetText(e.doc, idParam(call, "node"), prCommandCallString(call, "text", ""), &error);
    });
}

void runSetStyle(void* context, PrCommandCall* call) {
    PageEditor& e = editorOf(context);
    edit(e, call, "page.setStyle", [&](String& error) {
        return documentSetStyle(e.doc, idParam(call, "node"), prCommandCallString(call, "property", ""),
            prCommandCallString(call, "value", ""), &error);
    });
}

void runUndo(void* context, PrCommandCall*) {
    PageEditor& e = editorOf(context);
    documentUndo(e.doc);
    keepSelection(e);
}

void runRedo(void* context, PrCommandCall*) {
    PageEditor& e = editorOf(context);
    documentRedo(e.doc);
    keepSelection(e);
}

PrCommandStateFlags undoState(void* context) {
    bool can = prUndoHistoryCanUndo(editorOf(context).doc.history);
    return can ? PrCommandStateFlags(0) : PrCommandStateFlags(PrCommandStateFlag_Disabled);
}

PrCommandStateFlags redoState(void* context) {
    bool can = prUndoHistoryCanRedo(editorOf(context).doc.history);
    return can ? PrCommandStateFlags(0) : PrCommandStateFlags(PrCommandStateFlag_Disabled);
}

// What a file dialog answers: the editor, and whether it saves to the file or opens it.
struct Asked {
    PageEditor* editor;
    bool save;
};

// Asks for a file in the platform's dialog, and opens or saves it once the person chooses one. Fails the call if there
// is no dialog to ask with.
void askForFile(PageEditor& e, PrCommandCall* call, bool save) {
    if (e.app == nullptr) {
        prCommandCallFail(call, PrStatus_NotSupported, "There is no file dialog here: give a path.");
        return;
    }
    PrAppFileType html{.name = "HTML", .extensions = "html,htm"};
    PrAppFileDialogDesc dialog{
        .kind = save ? PrAppFileDialogKind(PrAppFileDialogKind_Save) : PrAppFileDialogKind(PrAppFileDialogKind_Open),
        .parent = e.window,
        .title = save ? "Save Page" : "Open Page",
        .name = "page.html",
        .types = &html,
        .typeCount = 1,
    };
    prAppFileDialog(e.app, &dialog, [](void* PR_NULLABLE context, PrStatus status, PrAppDataSource file) {
        Asked* asked = static_cast<Asked*>(context);
        PageEditor& editor = *asked->editor;
        bool save = asked->save;
        destroy(asked);
        if (status != PrStatus_Ok || file == kPrAppDataSourceNone)
            return;
        // The file's path comes as the source is read, which may answer later.
        prAppDataReadFiles(editor.app, file, [](void* PR_NULLABLE context, PrStatus read, const PrAppDataFile* files,
            uint32_t count) {
                Asked* reading = static_cast<Asked*>(context);
                if (read == PrStatus_Ok && count != 0 && files[0].path.size != 0) {
                    Args args;
                    args.text("path", files[0].path);
                    PrStringView command = "file.open";
                    if (reading->save)
                        command = "file.save";
                    editorRun(*reading->editor, command, args.done());
                }
                destroy(reading);
            }, create<Asked>(Asked{&editor, save}));
    }, create<Asked>(Asked{&e, save}));
}

void runOpen(void* context, PrCommandCall* call) {
    PageEditor& e = editorOf(context);
    if (!prCommandCallHas(call, "path")) {
        askForFile(e, call, false);
        return;
    }
    String error;
    if (!editorOpenFile(e, prCommandCallString(call, "path", ""), &error))
        prCommandCallFail(call, PrStatus_Io, error);
}

void runSaveAs(void* context, PrCommandCall* call) {
    askForFile(editorOf(context), call, true);
}

void runSave(void* context, PrCommandCall* call) {
    PageEditor& e = editorOf(context);
    String path(prCommandCallString(call, "path", e.doc.path));
    if (path.isEmpty()) {
        askForFile(e, call, true);
        return;
    }
    String text = documentSerialize(e.doc);
    PrByteView bytes{reinterpret_cast<const uint8_t*>(text.data()), text.count()};
    if (e.files == nullptr || !prFileWrite(e.files, path, bytes)) {
        prCommandCallFail(call, PrStatus_Io, format("The file {} could not be written.", path));
        return;
    }
    e.doc.path = move(path);
    e.doc.savedVersion = e.doc.version;
    e.status = format("Saved {}", e.doc.path);
}

constexpr PrCommandField kNode = {
    .name = "node",
    .kind = PrCommandValueKind_Integer,
    .required = true,
    .description = "A node's id, from page.tree",
};
constexpr PrCommandField kTreeParams[] = {
    {.name = "node", .kind = PrCommandValueKind_Integer, .description = "The node to describe from, or the root"},
    {.name = "depth", .kind = PrCommandValueKind_Integer, .description = "The levels below it, or all if none is given"},
};
constexpr PrCommandField kSelectParams[] = {
    {.name = "node", .kind = PrCommandValueKind_Integer, .description = "A node's id, or none to select nothing"},
};
constexpr PrCommandField kPlace[] = {
    {.name = "parent", .kind = PrCommandValueKind_Integer, .description = "The parent's id, or none for the document"},
    {.name = "before", .kind = PrCommandValueKind_Integer, .description = "The child that it goes before, or the end"},
};
constexpr PrCommandField kInsertParams[] = {
    {.name = "html", .kind = PrCommandValueKind_String, .required = true, .description = "The markup of the nodes"},
    kPlace[0],
    kPlace[1],
};
constexpr PrCommandField kInsertedMember = {
    .name = "nodes",
    .kind = PrCommandValueKind_Array,
    .required = true,
    .fields = &kNode,
    .fieldCount = 1,
};
constexpr PrCommandField kInserted = {.kind = PrCommandValueKind_Object, .fields = &kInsertedMember, .fieldCount = 1};
constexpr PrCommandField kMoveParams[] = {kNode, kPlace[0], kPlace[1]};
constexpr PrCommandField kAttributeParams[] = {
    kNode,
    {.name = "name", .kind = PrCommandValueKind_String, .required = true},
    {.name = "value", .kind = PrCommandValueKind_String, .description = "The value, or none to remove the attribute"},
};
constexpr PrCommandField kTextParams[] = {kNode, {.name = "text", .kind = PrCommandValueKind_String, .required = true}};
constexpr PrCommandField kStyleParams[] = {
    kNode,
    {.name = "property", .kind = PrCommandValueKind_String, .required = true, .description = "A CSS property"},
    {.name = "value", .kind = PrCommandValueKind_String, .required = true, .description = "Its value, or empty to remove"},
};
constexpr PrCommandField kOpenParams[] = {
    {.name = "path", .kind = PrCommandValueKind_String, .description = "An HTML file, or none to choose one"},
};
constexpr PrCommandField kSaveParams[] = {
    {.name = "path", .kind = PrCommandValueKind_String, .description = "The file, or the document's own, or none to choose one"},
};

// A command of the editor's, and the chord that a keymap binds to it, if any.
struct Spec {
    PrCommandDesc desc;
    PrStringView chord;
};

} // namespace

Span<const CatalogElement> editorCatalog() {
    return Span<const CatalogElement>(kCatalog, uint32_t(countOf(kCatalog)));
}

Array<EditorMenu> editorMenus() {
    Array<PrStringView> inserts;
    for (const CatalogElement& element : kCatalog)
        inserts.push(element.command);
    Array<EditorMenu> menus;
    menus.push(EditorMenu{"File", Array<PrStringView>({"file.open", "", "file.save", "file.saveAs", "", "app.quit"})});
    menus.push(EditorMenu{"Edit", Array<PrStringView>({"edit.undo", "edit.redo", "", "page.delete", "", "view.palette"})});
    menus.push(EditorMenu{"Insert", move(inserts)});
    return menus;
}

void editorCommandsAdd(PageEditor& editor, PrCommandRegistry* commands, PrAppKeymap* keymap) {
    editor.commands = commands;
    editor.keymap = keymap;
    const Spec specs[] = {
        {
            {
                .id = "page.tree",
                .title = "Page Outline",
                .category = "Page",
                .description = "Answers with the document's nodes, a line each: an id, the element and its attributes, and "
                    "text in quotes.",
                .flags = PrCommandFlag_Hidden | PrCommandFlag_Query,
                .params = kTreeParams,
                .paramCount = 2,
                .run = runTree,
            },
            {},
        },
        {
            {
                .id = "page.select",
                .title = "Select",
                .category = "Page",
                .flags = PrCommandFlag_Hidden,
                .params = kSelectParams,
                .paramCount = 1,
                .run = runSelect,
            },
            {},
        },
        {
            {
                .id = "page.insert",
                .title = "Insert",
                .category = "Page",
                .description = "Inserts the nodes of HTML markup under a parent, and selects the first.",
                .flags = PrCommandFlag_Hidden,
                .params = kInsertParams,
                .paramCount = 3,
                .result = &kInserted,
                .run = runInsert,
            },
            {},
        },
        {
            {
                .id = "page.remove",
                .title = "Remove",
                .category = "Page",
                .flags = PrCommandFlag_Hidden,
                .params = &kNode,
                .paramCount = 1,
                .run = runRemove,
            },
            {},
        },
        {
            {.id = "page.delete", .title = "Delete", .category = "Page", .run = runDelete, .state = deleteState},
            "Backspace",
        },
        {
            {
                .id = "page.move",
                .title = "Move",
                .category = "Page",
                .flags = PrCommandFlag_Hidden,
                .params = kMoveParams,
                .paramCount = 3,
                .run = runMove,
            },
            {},
        },
        {
            {
                .id = "page.setAttribute",
                .title = "Set Attribute",
                .category = "Page",
                .flags = PrCommandFlag_Hidden,
                .params = kAttributeParams,
                .paramCount = 3,
                .run = runSetAttribute,
            },
            {},
        },
        {
            {
                .id = "page.setText",
                .title = "Set Text",
                .category = "Page",
                .flags = PrCommandFlag_Hidden,
                .params = kTextParams,
                .paramCount = 2,
                .run = runSetText,
            },
            {},
        },
        {
            {
                .id = "page.setStyle",
                .title = "Set Style",
                .category = "Page",
                .flags = PrCommandFlag_Hidden,
                .params = kStyleParams,
                .paramCount = 3,
                .run = runSetStyle,
            },
            {},
        },
        {{.id = "edit.undo", .title = "Undo", .category = "Edit", .run = runUndo, .state = undoState}, "Cmd Z"},
        {{.id = "edit.redo", .title = "Redo", .category = "Edit", .run = runRedo, .state = redoState}, "Cmd Shift Z"},
        {
            {
                .id = "file.open",
                .title = "Open...",
                .category = "File",
                .params = kOpenParams,
                .paramCount = 1,
                .run = runOpen,
            },
            "Cmd O",
        },
        {
            {
                .id = "file.save",
                .title = "Save",
                .category = "File",
                .params = kSaveParams,
                .paramCount = 1,
                .run = runSave,
            },
            "Cmd S",
        },
        {{.id = "file.saveAs", .title = "Save As...", .category = "File", .run = runSaveAs}, "Cmd Shift S"},
        {{.id = "view.palette", .title = "All Commands", .category = "View", .run = runPalette}, "Cmd Shift P"},
    };
    auto add = [&](PrCommandDesc desc, PrStringView chord) {
        desc.context = &editor;
        prCommandRegistryAdd(commands, &desc);
        if (chord.size != 0)
            prAppKeymapBind(keymap, chord, desc.id, "", PrAppKeyBindingKind_Normal);
    };
    for (const Spec& spec : specs)
        add(spec.desc, spec.chord);
    // The host's own app.quit takes the platform's chord.
    prAppKeymapBind(keymap, "Cmd Q", "app.quit", "", PrAppKeyBindingKind_Normal);
    for (const CatalogElement& element : kCatalog) {
        add(PrCommandDesc{
            .id = element.command,
            .title = element.title,
            .category = "Insert",
            .description = "Inserts the element under a parent, or else into the selected container, or after the "
                "selected node, and selects it.",
            .params = kPlace,
            .paramCount = 2,
            .result = &kInserted,
            .run = runInsertElement,
        }, {});
    }
}

bool editorRun(PageEditor& editor, PrStringView id, PrStringView args) {
    PrJson* json = prJsonCreate();
    bool parsed = args.size == 0 || prJsonParse(json, args, nullptr);
    PR_ASSERT(parsed);
    struct Outcome {
        PageEditor* editor;
        bool ok;
    } outcome{&editor, false};
    PrCommandRequest request{
        .id = id,
        .args = args.size != 0 ? json : nullptr,
        .done = [](void* PR_NULLABLE context, const PrCommandOutcome* result) {
            Outcome& o = *static_cast<Outcome*>(context);
            o.ok = result->status == PrStatus_Ok;
            if (!o.ok)
                o.editor->status = String(result->message);
        },
        .context = &outcome,
    };
    prCommandRegistryRun(editor.commands, &request);
    prJsonDestroy(json);
    return outcome.ok;
}

bool editorOpenFile(PageEditor& editor, PrStringView path, String* error) {
    bool found = false;
    String source = fileText(editor.files, path, &found);
    if (!found) {
        *error = format("The file {} could not be read.", path);
        return false;
    }
    PrRawString absolute = prFilePathAbsolute(path, {});
    String url = format("file://{}", prRawStringView(&absolute));
    prRawStringReset(&absolute);
    prHtmlPageLoad(editor.doc.page, source, url, nullptr);
    documentOpen(editor.doc, editor.doc.page);
    editor.doc.path = String(path);
    editor.selected = 0;
    editor.closed = Map<uint64_t, bool>();
    return true;
}

void editorOpenSource(PageEditor& editor, PrStringView source) {
    prHtmlPageLoad(editor.doc.page, source, "about:blank", nullptr);
    documentOpen(editor.doc, editor.doc.page);
    editor.doc.path.clear();
    editor.selected = 0;
    editor.closed = Map<uint64_t, bool>();
}

} // namespace page_editor
