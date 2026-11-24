// Scribe's interface: Studio's text editor in a window, with a menu bar, a command palette, a status line, and a
// terminal panel below the text.

#pragma once

#include "pr/app.h"
#include "pr/array.h"
#include "pr/command.h"
#include "pr/command_keymap.h"
#include "pr/compress.h"
#include "pr/image.h"
#include "pr/kit.h"
#include "pr/process.h"
#include "pr/string.h"
#include "pr/studio_window.h"
#include "pr/syntax.h"
#include "pr/task.h"
#include "pr/terminal.h"
#include "pr/text_editor.h"
#include "pr/ui.h"

PR_ASSUME_NONNULL_BEGIN

namespace scribe {

using namespace pr;

struct Workspace;

// A menu of the menu bar: the ids of its commands in order, with an empty id for a separator.
struct Menu {
    PrStringView title;
    Array<PrStringView> items;
};

// The editor and what Scribe puts around it.
struct Scribe {
    // The program's codecs and its pool, which the app and the workspace share. The program owns them.
    PrCompressCodecSet* PR_NULLABLE compress = nullptr;
    PrImageCodecSet* PR_NULLABLE images = nullptr;
    PrTaskPool* PR_NULLABLE pool = nullptr;

    PrKit* PR_NULLABLE kit = nullptr;
    PrUi* PR_NULLABLE ui = nullptr;
    PrApp* PR_NULLABLE app = nullptr;
    PrStudioWindow* PR_NULLABLE window = nullptr; // which renders the GPU views, as a model's preview
    PrTextFont* PR_NULLABLE font = nullptr;       // what the text is set in
    PrFontSet* PR_NULLABLE fonts = nullptr;       // provides the terminals' monospaced faces and the previews' faces
    PrTextShaper* PR_NULLABLE shaper = nullptr;   // shapes the previews' text; with none, nothing previews

    PrSyntaxRegistry* PR_NULLABLE languages = nullptr;
    PrCommandRegistry* PR_NULLABLE commands = nullptr;
    PrCommandKeymap* PR_NULLABLE keymap = nullptr;
    PrProcessLauncher* PR_NULLABLE launcher = nullptr;     // of language servers and debug adapters
    PrTextEditor* PR_NULLABLE editor = nullptr;

    // The terminal panel: its terminals, the index of the one that shows, and whether the panel shows.
    Array<PrTerminal*> terminals;
    uint32_t terminal = 0;
    bool terminalShown = false;
    float terminalHeight = 280;     // preferred height of the panel, in px
    uint64_t nextTerminalTag = 1;   // unique notification tag for the next terminal

    // The menus of the menu bar, which openEditor sets to Scribe's, and an application may change.
    Array<Menu> menus;
    bool paletteRequested = false;    // a command asked to open the palette in the next round
    bool paletteOpen = false;         // the palette was open in the last round, and has focus
    bool menuOpen = false;            // a menu was open in the last round
    String paletteQuery;

    // The project panel, the tabs of resources and the outline (apps/scribe/workspace.h), which openEditor makes. While
    // no tab is open, the editor's own documents show between the panels.
    Workspace* PR_NULLABLE workspace = nullptr;

    // The file that remembers the last project that opened, or empty to remember none. The application sets it before
    // openEditor; tests leave it empty.
    String statePath;
};

// Makes the editor with Scribe's languages, its language servers and its commands, over the kit, the ui and the font,
// which the caller sets first.
void openEditor(Scribe& s);

// Opens the file at `path` as a document, which streams in over the frames that follow, or an empty document of no file
// if `path` is empty. Returns false if the file cannot be read, or is past what a buffer holds.
bool openDocument(Scribe& s, PrStringView path);

// Makes lldb-dap the editor's debugger, launching the program at `program`.
void setDebuggee(Scribe& s, PrStringView program);

// Opens the files at `oldPath` and `newPath`, and shows their comparison. Returns false if either cannot be read.
bool openDiff(Scribe& s, PrStringView oldPath, PrStringView newPath);

// Opens a document of `text` that belongs to no file and streams in as a file does. `name` is a file name, which the
// classification of the text reads (pr/mime_sniff.h), or empty.
void openText(Scribe& s, PrStringView text, PrStringView name);

// Starts a terminal running the user's shell in the panel, shows it, and gives it focus. The shell starts in the
// working directory of the panel's shown terminal. If the panel has no terminal, it starts in the workspace of the
// document that shows (prTextEditorDocumentWorkspace).
void openTerminal(Scribe& s);

// Returns the file where Scribe remembers its last project, under the platform's directory of applications' data, or
// empty if the platform names none.
String defaultStatePath();

// Frees the workspace, the editor, its documents, the terminals and the commands.
void closeEditor(Scribe& s);

// Declares a round of Scribe under `root`.
void buildScribe(Scribe& s, PrLayoutNode root);

// Gives the editor the layout of the frame. Returns true if another frame would show something different, as while a
// document loads.
bool afterLayout(Scribe& s);

// Handles the window's events before its interface sees them: a mouse's back and forward buttons and a swipe between
// pages (prAppEventNavigation) run Back and Forward. Returns true if Scribe took the event.
bool handleWindowEvent(Scribe& s, const PrAppEvent& event);

// Handles Scribe's application events. A wake services every terminal, whether or not the panel shows it
// (prTerminalService). A click on a terminal's notification shows that terminal in the panel and gives it focus.
// Returns true if Scribe handled the event.
bool handleEvent(Scribe& s, const PrAppEvent& event);

} // namespace scribe

PR_ASSUME_NONNULL_END
