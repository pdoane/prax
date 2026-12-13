// The page editor: its document, what it selects, and its commands (pr/command.h), through which every edit goes,
// whether a person makes it in the window or an agent over automation.
//
// Each command is reachable from the window as well as from automation: the menus and the command palette run the
// commands that take no arguments, and the panels run the others through their controls. The commands:
//
// - page.tree answers with the document's outline (documentOutline), whose ids the other commands take, as the tree
//   panel shows it.
// - page.select selects a node, which the window's panels show and its canvas outlines.
// - page.insert, page.remove, page.move, page.setAttribute, page.setText and page.setStyle edit the document, each one
//   step of its history. page.delete removes the selected node.
// - insert.heading, insert.paragraph and the others of the element catalog insert an element, at a place that they are
//   given, or else in the selected container, or after the selected node.
// - edit.undo and edit.redo.
// - file.open, file.save and file.saveAs, which ask for a file in a dialog unless they are given a path.
// - view.palette opens the command palette.

#pragma once

#include "pr/app.h"
#include "pr/app_keymap.h"
#include "pr/array.h"
#include "pr/base.h"
#include "pr/command.h"
#include "pr/file.h"
#include "pr/map.h"
#include "pr/span.h"
#include "pr/string.h"
#include "pr/string_view.h"

#include "examples/page_editor/document.h"

#include <stdint.h>

PR_ASSUME_NONNULL_BEGIN

namespace page_editor {

using namespace pr;

// The editor's state, which its commands change.
struct PageEditor {
    PageDocument doc;
    uint64_t selected = 0;                  // the selected node's id, or zero for none
    Map<uint64_t, bool> closed;             // the ids of the elements whose rows the tree shows closed
    String status;                          // what the last command did, or why it failed

    PrCommandRegistry* PR_NULLABLE commands = nullptr;
    PrAppKeymap* PR_NULLABLE keymap = nullptr;

    // The file system that the editor opens and saves files on, or null where there is none, as in a test that opens no
    // file.
    PrFileSystem* PR_NULLABLE files = nullptr;

    // The application and the window that the file dialogs belong to, or null where there are none, as in a test.
    PrApp* PR_NULLABLE app = nullptr;
    PrAppWindow* PR_NULLABLE window = nullptr;

    bool paletteRequested = false;          // view.palette asked for the palette, which the next round opens
};

// An element of the catalog that the insert commands insert: its command, its title, and its markup.
struct CatalogElement {
    PrStringView command;
    PrStringView title;
    PrStringView markup;
};

// Returns the element catalog, in the order that the Insert menu shows it.
Span<const CatalogElement> editorCatalog();

// A menu of the window: its title, and the ids of its commands, an empty id for a separator.
struct EditorMenu {
    PrStringView title;
    Array<PrStringView> items;
};

// Returns the window's menus, which hold every command that takes no arguments, so that a person reaches each one.
Array<EditorMenu> editorMenus();

// Adds the editor's commands to the registry, which the editor runs them through, and binds their chords in `keymap`.
void editorCommandsAdd(PageEditor& editor, PrCommandRegistry* commands, PrAppKeymap* keymap);

// Runs the command `id` with the arguments of the JSON object `args`, or none for empty, as a person's gesture does.
// Writes the failure of a command that fails to the editor's status. Returns true if the command ran and succeeded.
bool editorRun(PageEditor& editor, PrStringView id, PrStringView args);

// Opens the HTML file at `path` in the editor's page, as file.open does, or writes why not to `error`.
bool editorOpenFile(PageEditor& editor, PrStringView path, String* error);

// Opens `source` as the document, from no file, as a new page does.
void editorOpenSource(PageEditor& editor, PrStringView source);

} // namespace page_editor

PR_ASSUME_NONNULL_END
