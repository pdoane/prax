// The page editor's document: an HTML page that the editor edits through the DOM, with one undo history of its edits
// (pr/undo.h), and an id for each node that the editor names, which the edits address.
//
// An edit records actions of three kinds: a node's place, its parent and the sibling after it, or none while it is out
// of the tree, which inserts, removes and moves; an element's attribute; and a text node's data. A style is an
// attribute, so a style edit records the style attribute that it changed. Undo puts each back, and redo makes it again.
// A node that an action holds stays alive, and keeps its id, while it is out of the tree.
//
// The editor runs the page on its own thread, so every edit is a call on the page's agent.

#pragma once

#include "pr/array.h"
#include "pr/base.h"
#include "pr/dom.h"
#include "pr/html_page.h"
#include "pr/map.h"
#include "pr/string.h"
#include "pr/string_view.h"
#include "pr/undo.h"

#include <stdint.h>

PR_ASSUME_NONNULL_BEGIN

namespace page_editor {

using namespace pr;

// The document, its history and the ids of its nodes.
struct PageDocument {
    PrHtmlPage* PR_NULLABLE page = nullptr;     // the page, which the editor owns
    PrUndoHistory* PR_NULLABLE history = nullptr;
    Map<uint64_t, PrDomNode*> nodes;            // by id, each retained
    Map<uint64_t, uint64_t> ids;                // by the node's address
    uint64_t nextId = 1;
    uint64_t version = 0;                       // counts the changes: each edit, undo and redo
    uint64_t savedVersion = 0;                  // the version that was last opened or saved
    String path;                                // the file that holds the document, or empty for none yet
};

// Makes `doc` the document of `page`, with an empty history. documentClose frees what it holds, not the page.
void documentOpen(PageDocument& doc, PrHtmlPage* page);
void documentClose(PageDocument& doc);

// Returns the page's current document.
PrDomDocument* documentDom(const PageDocument& doc);

// Returns the id of `node`, which it gets the first time it is asked for, and the node of an id, or null for none.
uint64_t documentId(PageDocument& doc, PrDomNode* node);
PrDomNode* PR_NULLABLE documentNode(const PageDocument& doc, uint64_t id);

// The edits. Each records its actions in the history, in the transaction of the command that makes it, and returns
// true, or else changes nothing and writes why to `error` as a sentence. A parent is an element, or the document for a
// node at the top. `before` is the id of the child that the node goes before, or zero for the end.
//
// - Insert parses `markup` as HTML in the context of `parent`, and inserts its nodes, whose ids it appends to
//   `inserted`.
// - Remove takes the node out of the tree, and Move puts it under `parent`, which must not be inside it.
// - SetAttribute sets the attribute `name` to `value`, or removes it if `remove` is true.
// - SetText sets a text node's data, or replaces an element's children with `text`.
// - SetStyle declares the style property `property` as `value` in the element's style attribute, or removes it if
//   `value` is empty, as CSSOM's setProperty does.
bool documentInsert(PageDocument& doc, uint64_t parent, uint64_t before, PrStringView markup, Array<uint64_t>* inserted,
    String* error);
bool documentRemove(PageDocument& doc, uint64_t id, String* error);
bool documentMove(PageDocument& doc, uint64_t id, uint64_t parent, uint64_t before, String* error);
bool documentSetAttribute(PageDocument& doc, uint64_t id, PrStringView name, PrStringView value, bool remove, String* error);
bool documentSetText(PageDocument& doc, uint64_t id, PrStringView text, String* error);
bool documentSetStyle(PageDocument& doc, uint64_t id, PrStringView property, PrStringView value, String* error);

// Undo or redo the last step. Return false if there is none.
bool documentUndo(PageDocument& doc);
bool documentRedo(PageDocument& doc);

// Returns true if the document changed since it was opened or saved.
bool documentEdited(const PageDocument& doc);

// Returns the node `root`, or the document element for zero, and the nodes below it to `depth` levels, or every level
// for zero, as text, a line a node, indented by depth: an element as #id, its name and its attributes, followed by its
// text in quotes if a text is its only child; and a text that is not only white space as #id and its text in quotes.
String documentOutline(PageDocument& doc, uint64_t root, uint32_t depth);

// Returns the document as HTML, its doctype first, as a file holds it.
String documentSerialize(const PageDocument& doc);

// Returns the tag name of an element, as the editor shows it: its local name.
PrStringView documentTagName(PrDomNode* node);

// Returns the element of a node, or null if it is not one.
PrDomElement* PR_NULLABLE documentElement(PrDomNode* node);

} // namespace page_editor

PR_ASSUME_NONNULL_END
