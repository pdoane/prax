// Scribe's interface: Studio's text editor in a window, with a menu bar, a command palette, a status line, and a
// terminal panel below the text.

#pragma once

#include "pr/app.h"
#include "pr/app_keymap.h"
#include "pr/array.h"
#include "pr/clock.h"
#include "pr/command.h"
#include "pr/file.h"
#include "pr/kit.h"
#include "pr/process.h"
#include "pr/string.h"
#include "pr/syntax.h"
#include "pr/terminal.h"
#include "pr/text_editor.h"
#include "pr/ui.h"

PR_ASSUME_NONNULL_BEGIN

namespace scribe {

using namespace pr;

// A menu of the menu bar: the ids of its commands in order, with an empty id for a separator.
struct Menu {
    PrStringView title;
    Array<PrStringView> items;
};

// The editor and what Scribe puts around it.
struct Scribe {
    PrKit* PR_NULLABLE kit = nullptr;
    PrUi* PR_NULLABLE ui = nullptr;
    PrApp* PR_NULLABLE app = nullptr;
    PrFileSystem* PR_NULLABLE fs = nullptr;     // the file system of the documents, which the terminals share
    const PrClock* PR_NULLABLE clock = nullptr; // times the editor's work and the terminals' waits
    PrTextFont* PR_NULLABLE font = nullptr;     // the font for the text
    PrFontSet* PR_NULLABLE fonts = nullptr;     // provides the terminals' monospaced fonts
    PrTextShaper* PR_NULLABLE shaper = nullptr; // shapes the terminals' text

    PrSyntaxRegistry* PR_NULLABLE languages = nullptr;
    PrCommandRegistry* PR_NULLABLE commands = nullptr;
    PrAppKeymap* PR_NULLABLE keymap = nullptr;
    PrProcessLauncher* PR_NULLABLE launcher = nullptr;     // of language servers and debug adapters
    PrTextEditor* PR_NULLABLE editor = nullptr;

    // The terminal panel: its terminals, the index of the one that shows, and whether the panel shows.
    Array<PrTerminal*> terminals;
    uint32_t terminal = 0;
    bool terminalShown = false;
    float terminalHeight = 280;     // preferred height of the panel, in px
    uint64_t nextTerminalTag = 1;   // unique notification tag for the next terminal

    // The terminal whose waiting paste the dialog confirms, and the node that the dialog's open state is kept on. The
    // dialog opens again for another terminal or on another node.
    PrTerminal* PR_NULLABLE pasteTerminal = nullptr;
    PrLayoutNode pasteNode = kPrLayoutNodeNone;

    // The menus of the menu bar, which openEditor sets to Scribe's, and an application may change.
    Array<Menu> menus;
    float menuHeight = 0;           // of the menu bar, at the last layout
    PrLayoutNode menuBar = kPrLayoutNodeNone;
    bool paletteRequested = false;    // a command asked to open the palette in the next round
    bool paletteOpen = false;         // the palette was open in the last round, and has focus
    bool menuOpen = false;            // a menu was open in the last round
    String paletteQuery;
};

// Makes the editor with Scribe's languages, its language servers and its commands, over the kit, the ui, the font and
// the registry that the commands go in, which the caller sets first. Quit is the application's app.quit, which Scribe
// binds a key to and its menu shows.
void openEditor(Scribe& s);

// Opens the file at `path` as a document, which streams in over the frames that follow, or an empty document of no file
// if `path` is empty. Returns false if the file cannot be read, or is past what a buffer holds.
bool openDocument(Scribe& s, PrStringView path);

// Makes lldb-dap the editor's debugger, launching the program at `program`.
void setDebuggee(Scribe& s, PrStringView program);

// Opens the files at `oldPath` and `newPath`, and shows their comparison. Returns false if either cannot be read.
bool openDiff(Scribe& s, PrStringView oldPath, PrStringView newPath);

// Opens a document of `text` that belongs to no file and streams in as a file does. `name` is a file name that chooses
// its language, or empty for none.
void openText(Scribe& s, PrStringView text, PrStringView name);

// Starts a terminal running the user's shell in the panel, shows it, and gives it focus. The shell starts in the
// working directory of the panel's shown terminal. If the panel has no terminal, it starts in the workspace of the
// document that shows (prTextEditorDocumentWorkspace).
void openTerminal(Scribe& s);

// Frees the editor, its documents and the terminals. The font and the registry belong to the caller, which created
// them.
void closeEditor(Scribe& s);

// Declares a round of Scribe under `root`.
void buildScribe(Scribe& s, PrLayoutNode root, PrVec2 extent);

// Gives the editor the layout of the frame. Returns true if another frame would show something different, as while a
// document loads.
bool afterLayout(Scribe& s);

// Handles Scribe's application events. A wake services every terminal, whether or not the panel shows it
// (prTerminalService). A click on a terminal's notification shows that terminal in the panel and gives it focus.
// Returns true if Scribe handled the event.
bool handleEvent(Scribe& s, const PrAppEvent& event);

} // namespace scribe

PR_ASSUME_NONNULL_END
