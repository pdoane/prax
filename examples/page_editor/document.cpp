// The page editor's document (document.h): its ids, its edits as undoable actions, and its text.

#include "examples/page_editor/document.h"

#include "pr/construct.h"
#include "pr/css.h"
#include "pr/format.h"
#include "pr/html.h"
#include "pr/raw_string.h"

namespace page_editor {

namespace {

uint64_t addressOf(const PrDomNode* node) {
    return uint64_t(uintptr_t(node));
}

// Puts `node` under `parent` before `next`, or takes it out of the tree if `parent` is null.
void place(PrDomNode* node, PrDomNode* PR_NULLABLE parent, PrDomNode* PR_NULLABLE next) {
    if (parent == nullptr) {
        if (prDomNodeParentNode(node) != nullptr)
            prDomNodeRemove(node);
        return;
    }
    prDomNodeInsertBefore(parent, node, next);
}

void retain(PrDomNode* PR_NULLABLE node) {
    if (node != nullptr)
        prDomNodeRetain(node);
}

// A node's place before and after an edit: its parent and the sibling after it, each null for none.
struct PlaceAction {
    PrDomNode* node;
    PrDomNode* PR_NULLABLE fromParent;
    PrDomNode* PR_NULLABLE fromNext;
    PrDomNode* PR_NULLABLE toParent;
    PrDomNode* PR_NULLABLE toNext;
};

constexpr PrUndoActionType kPlace = {
    .apply = [](void* state, PrUndoDirection direction, void* PR_NULLABLE) {
        PlaceAction& a = *static_cast<PlaceAction*>(state);
        bool undo = direction == PrUndoDirection_Undo;
        place(a.node, undo ? a.fromParent : a.toParent, undo ? a.fromNext : a.toNext);
    },
    .free = [](void* state) {
        PlaceAction* a = static_cast<PlaceAction*>(state);
        prDomNodeRelease(a->node);
        prDomNodeRelease(a->fromParent);
        prDomNodeRelease(a->fromNext);
        prDomNodeRelease(a->toParent);
        prDomNodeRelease(a->toNext);
        destroy(a);
    },
};

// An attribute's value before and after an edit, with whether it was present.
struct AttributeAction {
    PrDomElement* element;
    String name;
    bool had;
    String before;
    bool has;
    String after;
};

void setOrRemove(PrDomElement* element, PrStringView name, bool present, PrStringView value) {
    if (present)
        prDomElementSetAttribute(element, name, value);
    else
        prDomElementRemoveAttribute(element, name);
}

constexpr PrUndoActionType kAttribute = {
    .apply = [](void* state, PrUndoDirection direction, void* PR_NULLABLE) {
        AttributeAction& a = *static_cast<AttributeAction*>(state);
        if (direction == PrUndoDirection_Undo)
            setOrRemove(a.element, a.name, a.had, a.before);
        else
            setOrRemove(a.element, a.name, a.has, a.after);
    },
    .free = [](void* state) {
        AttributeAction* a = static_cast<AttributeAction*>(state);
        prDomNodeRelease(prDomElementAsNode(a->element));
        destroy(a);
    },
};

// A text node's data before and after an edit.
struct TextAction {
    PrDomCharacterData* node;
    String before;
    String after;
};

constexpr PrUndoActionType kText = {
    .apply = [](void* state, PrUndoDirection direction, void* PR_NULLABLE) {
        TextAction& a = *static_cast<TextAction*>(state);
        prDomCharacterDataSetData(a.node, direction == PrUndoDirection_Undo ? a.before.view() : a.after.view());
    },
    .free = [](void* state) {
        TextAction* a = static_cast<TextAction*>(state);
        prDomNodeRelease(prDomCharacterDataAsNode(a->node));
        destroy(a);
    },
};

void record(PageDocument& doc, const PrUndoActionType* type, void* state) {
    prUndoHistoryRecord(doc.history, type, state);
    ++doc.version;
}

// Puts `node` under `parent` before `next`, or out of the tree for a null parent, and records the move.
PrStatus recordPlace(PageDocument& doc, PrDomNode* node, PrDomNode* PR_NULLABLE parent, PrDomNode* PR_NULLABLE next) {
    PrDomNode* fromParent = prDomNodeParentNode(node);
    PrDomNode* fromNext = fromParent != nullptr ? prDomNodeNextSibling(node) : nullptr;
    // The node holds its place before itself, which is where it is already.
    if (next == node)
        next = fromNext;
    // The action holds the nodes before the move, since a node that nothing holds is freed as it leaves the tree.
    PlaceAction* action = create<PlaceAction>(PlaceAction{node, fromParent, fromNext, parent, next});
    retain(node);
    retain(fromParent);
    retain(fromNext);
    retain(parent);
    retain(next);
    PrStatus status = PrStatus_Ok;
    if (parent != nullptr)
        status = prDomNodeInsertBefore(parent, node, next);
    else if (fromParent != nullptr)
        prDomNodeRemove(node);
    if (status != PrStatus_Ok) {
        kPlace.free(action);
        return status;
    }
    record(doc, &kPlace, action);
    return PrStatus_Ok;
}

// Records that `node`, which was out of the tree, is now under `parent` before `next`, where it was put.
void recordPlaced(PageDocument& doc, PrDomNode* node, PrDomNode* parent, PrDomNode* PR_NULLABLE next) {
    PlaceAction* action = create<PlaceAction>(PlaceAction{node, nullptr, nullptr, parent, next});
    retain(node);
    retain(parent);
    retain(next);
    record(doc, &kPlace, action);
}

void recordAttribute(PageDocument& doc, PrDomElement* element, PrStringView name, bool present, PrStringView value) {
    PrStringView before = prDomElementGetAttribute(element, name);
    AttributeAction* action = create<AttributeAction>();
    action->element = element;
    action->name = String(name);
    action->had = before.data != nullptr;
    action->before = String(before);
    action->has = present;
    action->after = String(value);
    setOrRemove(element, name, present, value);
    retain(prDomElementAsNode(element));
    record(doc, &kAttribute, action);
}

void recordText(PageDocument& doc, PrDomCharacterData* node, PrStringView data) {
    TextAction* action = create<TextAction>();
    action->node = node;
    action->before = String(prDomCharacterDataData(node));
    action->after = String(data);
    prDomCharacterDataSetData(node, data);
    retain(prDomCharacterDataAsNode(node));
    record(doc, &kText, action);
}

PrDomCharacterData* PR_NULLABLE textOf(PrDomNode* node) {
    if (prDomNodeType(node) != PrDomNodeType_Text)
        return nullptr;
    return prDomCharacterDataQuery(prDomNodeAsEventTarget(node));
}

bool isBlank(PrStringView text) {
    for (size_t i = 0; i < text.size; ++i) {
        char c = text.data[i];
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r' && c != '\f')
            return false;
    }
    return true;
}

// Returns the node of `id`, or null after writing that there is none.
PrDomNode* PR_NULLABLE nodeOrError(const PageDocument& doc, uint64_t id, String* error) {
    PrDomNode* node = documentNode(doc, id);
    if (node == nullptr)
        *error = format("No node has the id {}.", id);
    return node;
}

// Returns the element of `id`, or null after writing why not.
PrDomElement* PR_NULLABLE elementOrError(const PageDocument& doc, uint64_t id, String* error) {
    PrDomNode* node = nodeOrError(doc, id, error);
    PrDomElement* element = node != nullptr ? documentElement(node) : nullptr;
    if (node != nullptr && element == nullptr)
        *error = format("The node {} is not an element.", id);
    return element;
}

// Writes the parent and the sibling to insert before that `parent` and `before` name, the parent zero for the document,
// or writes why not and returns false.
bool placeOf(const PageDocument& doc, uint64_t parent, uint64_t before, PrDomNode** outParent,
        PrDomNode* PR_NULLABLE* outNext, String* error) {
    PrDomNode* target = parent == 0 ? prDomDocumentAsNode(documentDom(doc)) : nodeOrError(doc, parent, error);
    if (target == nullptr)
        return false;
    PrDomNode* next = nullptr;
    if (before != 0) {
        next = nodeOrError(doc, before, error);
        if (next == nullptr)
            return false;
        if (prDomNodeParentNode(next) != target) {
            *error = format("The node {} is not a child of the node {}.", before, parent);
            return false;
        }
    }
    *outParent = target;
    *outNext = next;
    return true;
}

void appendQuoted(String& out, PrStringView text, size_t limit) {
    out.append("\"");
    size_t shown = text.size < limit ? text.size : limit;
    for (size_t i = 0; i < shown; ++i) {
        char c = text.data[i];
        if (c == '\n' || c == '\r' || c == '\t')
            c = ' ';
        if (c == '"' || c == '\\')
            out.append("\\");
        out.append(PrStringView{&c, 1});
    }
    if (shown < text.size)
        out.append("...");
    out.append("\"");
}

void outlineNode(PageDocument& doc, PrDomNode* node, uint32_t level, uint32_t depth, String& out) {
    for (uint32_t i = 0; i < level; ++i)
        out.append("  ");
    formatTo(out, "#{} ", documentId(doc, node));
    if (PrDomCharacterData* text = textOf(node)) {
        appendQuoted(out, prDomCharacterDataData(text), 80);
        out.append("\n");
        return;
    }
    PrDomElement* element = documentElement(node);
    out.append(documentTagName(node));
    for (uint32_t i = 0; element != nullptr && i < prDomElementAttributeCount(element); ++i) {
        PrDomAttr* attr = prDomElementAttributeAt(element, i);
        PrRawString name = prDomAttrName(attr);
        formatTo(out, " {}=", prRawStringView(&name));
        prRawStringReset(&name);
        appendQuoted(out, prDomAttrValue(attr), 60);
    }
    // A text that is the element's only child follows it on its line.
    PrDomNode* first = prDomNodeFirstChild(node);
    PrDomCharacterData* only = first != nullptr && prDomNodeNextSibling(first) == nullptr ? textOf(first) : nullptr;
    if (only != nullptr) {
        out.append(" ");
        appendQuoted(out, prDomCharacterDataData(only), 80);
    }
    out.append("\n");
    if (only != nullptr || (depth != 0 && level + 1 > depth))
        return;
    for (PrDomNode* child = first; child != nullptr; child = prDomNodeNextSibling(child)) {
        PrDomCharacterData* text = textOf(child);
        if (text != nullptr ? !isBlank(prDomCharacterDataData(text)) : documentElement(child) != nullptr)
            outlineNode(doc, child, level + 1, depth, out);
    }
}

} // namespace

void documentOpen(PageDocument& doc, PrHtmlPage* page) {
    documentClose(doc);
    doc.page = page;
    doc.history = prUndoHistoryCreate();
    doc.savedVersion = doc.version;
}

void documentClose(PageDocument& doc) {
    prUndoHistoryDestroy(doc.history);
    doc.history = nullptr;
    for (PrDomNode* node : doc.nodes.values())
        prDomNodeRelease(node);
    doc.nodes = Map<uint64_t, PrDomNode*>();
    doc.ids = Map<uint64_t, uint64_t>();
    doc.page = nullptr;
}

PrDomDocument* documentDom(const PageDocument& doc) {
    return prHtmlWindowDocument(prHtmlPageWindow(doc.page));
}

uint64_t documentId(PageDocument& doc, PrDomNode* node) {
    if (const uint64_t* id = doc.ids.get(addressOf(node)))
        return *id;
    uint64_t id = doc.nextId++;
    prDomNodeRetain(node);
    doc.ids.set(addressOf(node), id);
    doc.nodes.set(id, node);
    return id;
}

PrDomNode* PR_NULLABLE documentNode(const PageDocument& doc, uint64_t id) {
    PrDomNode* const* node = doc.nodes.get(id);
    return node != nullptr ? *node : nullptr;
}

bool documentInsert(PageDocument& doc, uint64_t parent, uint64_t before, PrStringView markup, Array<uint64_t>* inserted,
        String* error) {
    PrDomNode* target = nullptr;
    PrDomNode* next = nullptr;
    if (!placeOf(doc, parent, before, &target, &next, error))
        return false;
    PrDomElement* element = documentElement(target);
    if (element == nullptr) {
        *error = "Markup goes under an element.";
        return false;
    }
    // The markup is parsed where it goes, in the context of its parent: before the element that it goes before, or else
    // at the end, from where the nodes that it made move before a text that they go before. They are recorded as placed
    // there from nowhere.
    PrDomElement* anchor = next != nullptr ? documentElement(next) : nullptr;
    PrDomNode* last = anchor != nullptr ? prDomNodePreviousSibling(next) : prDomNodeLastChild(target);
    PrStatus status = PrStatus_Ok;
    if (anchor != nullptr)
        status = prHtmlInsertAdjacentHtml(anchor, PrDomInsertPosition_BeforeBegin, markup);
    else
        status = prHtmlInsertAdjacentHtml(element, PrDomInsertPosition_BeforeEnd, markup);
    if (status != PrStatus_Ok) {
        *error = format("The markup cannot go there: {}.", prStatusName(status));
        return false;
    }
    Array<PrDomNode*> made;
    PrDomNode* end = anchor != nullptr ? next : nullptr;
    for (PrDomNode* node = last != nullptr ? prDomNodeNextSibling(last) : prDomNodeFirstChild(target); node != end;
            node = prDomNodeNextSibling(node))
        made.push(node);
    if (made.isEmpty()) {
        *error = "The markup makes no nodes.";
        return false;
    }
    for (PrDomNode* node : made) {
        if (anchor == nullptr && next != nullptr)
            prDomNodeInsertBefore(target, node, next);
        recordPlaced(doc, node, target, next);
        if (inserted != nullptr)
            inserted->push(documentId(doc, node));
    }
    return true;
}

bool documentRemove(PageDocument& doc, uint64_t id, String* error) {
    PrDomNode* node = nodeOrError(doc, id, error);
    if (node == nullptr)
        return false;
    if (prDomNodeParentNode(node) == nullptr) {
        *error = format("The node {} is not in the document.", id);
        return false;
    }
    recordPlace(doc, node, nullptr, nullptr);
    return true;
}

bool documentMove(PageDocument& doc, uint64_t id, uint64_t parent, uint64_t before, String* error) {
    PrDomNode* node = nodeOrError(doc, id, error);
    PrDomNode* target = nullptr;
    PrDomNode* next = nullptr;
    if (node == nullptr || !placeOf(doc, parent, before, &target, &next, error))
        return false;
    if (prDomNodeContains(node, target)) {
        *error = format("The node {} cannot move inside itself.", id);
        return false;
    }
    PrStatus status = recordPlace(doc, node, target, next);
    if (status != PrStatus_Ok)
        *error = format("The node {} cannot hold the node {}: {}.", parent, id, prStatusName(status));
    return status == PrStatus_Ok;
}

bool documentSetAttribute(PageDocument& doc, uint64_t id, PrStringView name, PrStringView value, bool remove, String* error) {
    PrDomElement* element = elementOrError(doc, id, error);
    if (element == nullptr)
        return false;
    if (name.size == 0) {
        *error = "An attribute needs a name.";
        return false;
    }
    recordAttribute(doc, element, name, !remove, value);
    return true;
}

bool documentSetText(PageDocument& doc, uint64_t id, PrStringView text, String* error) {
    PrDomNode* node = nodeOrError(doc, id, error);
    if (node == nullptr)
        return false;
    if (PrDomCharacterData* data = textOf(node)) {
        recordText(doc, data, text);
        return true;
    }
    if (documentElement(node) == nullptr) {
        *error = format("The node {} holds no text.", id);
        return false;
    }
    while (PrDomNode* child = prDomNodeFirstChild(node))
        recordPlace(doc, child, nullptr, nullptr);
    if (text.size != 0) {
        PrDomText* made = prDomTextCreate(documentDom(doc), text);
        recordPlace(doc, prDomTextAsNode(made), node, nullptr);
        prDomNodeRelease(prDomTextAsNode(made));
    }
    return true;
}

bool documentSetStyle(PageDocument& doc, uint64_t id, PrStringView property, PrStringView value, String* error) {
    PrDomElement* element = elementOrError(doc, id, error);
    if (element == nullptr)
        return false;
    // The declaration changes the style attribute, which the action records as it was and as it becomes.
    String before(prDomElementGetAttribute(element, "style"));
    bool had = prDomElementHasAttribute(element, "style");
    PrCssStyleDeclaration* style = prCssStylePropertiesAsCssStyleDeclaration(prCssElementStyle(element));
    PrCssDeclarationName name{};
    if (!prCssStyleDeclarationNameFromText(style, property, &name)) {
        *error = format("{} is not a style property.", property);
        return false;
    }
    PrStatus status = prCssStyleDeclarationSetProperty(style, &name, value, false);
    prRawStringReset(&name.author);
    if (status != PrStatus_Ok) {
        *error = format("{} does not take the value {}.", property, value);
        return false;
    }
    String after(prDomElementGetAttribute(element, "style"));
    bool has = prDomElementHasAttribute(element, "style");
    setOrRemove(element, "style", had, before);
    recordAttribute(doc, element, "style", has, after);
    return true;
}

bool documentUndo(PageDocument& doc) {
    if (!prUndoHistoryUndo(doc.history, nullptr))
        return false;
    ++doc.version;
    return true;
}

bool documentRedo(PageDocument& doc) {
    if (!prUndoHistoryRedo(doc.history, nullptr))
        return false;
    ++doc.version;
    return true;
}

bool documentEdited(const PageDocument& doc) {
    return doc.version != doc.savedVersion;
}

String documentOutline(PageDocument& doc, uint64_t root, uint32_t depth) {
    String out;
    PrDomNode* node = root != 0 ? documentNode(doc, root) : nullptr;
    if (node == nullptr) {
        PrDomElement* element = prDomDocumentElement(documentDom(doc));
        node = element != nullptr ? prDomElementAsNode(element) : nullptr;
    }
    if (node != nullptr)
        outlineNode(doc, node, 0, depth, out);
    return out;
}

String documentSerialize(const PageDocument& doc) {
    PrRawString text = prRawStringNull();
    prHtmlSerializeFragment(prDomDocumentAsNode(documentDom(doc)), false, &text);
    String out(prRawStringView(&text));
    prRawStringReset(&text);
    return out;
}

PrStringView documentTagName(PrDomNode* node) {
    PrDomElement* element = documentElement(node);
    return element != nullptr ? prDomElementLocalName(element) : PrStringView{};
}

PrDomElement* PR_NULLABLE documentElement(PrDomNode* node) {
    return prDomElementQuery(prDomNodeAsEventTarget(node));
}

} // namespace page_editor
