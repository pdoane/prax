// Scribe's interface: the editor's documents and commands, Scribe's own commands, the menu bar, the palette and the
// status line.

#include "apps/scribe/scribe.h"

#include "pr/color.h"
#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/hash.h"
#include "pr/kit_button.h"
#include "pr/kit_command.h"
#include "pr/kit_menu.h"
#include "pr/kit_text.h"
#include "pr/kit_theme.h"
#include "pr/layout_frame.h"
#include "pr/layout_query.h"
#include "pr/layout_tree.h"
#include "pr/process_select.h"
#include "pr/string.h"
#include "pr/syntax_select.h"
#include "pr/ui_command.h"

namespace scribe {

using namespace pr;

namespace {

// The heights of the status line and of the terminal panel's header line, in px.
constexpr float kStatusHeight = 24;
constexpr float kTerminalHeaderHeight = 24;

Scribe& scribeOf(void* context) {
    return *static_cast<Scribe*>(context);
}

// A default binding of a chord to a command, Scribe's own or the application's.
struct DefaultBinding {
    const char* chord;
    const char* command;
    PrAppKeyBindingKind kind = PrAppKeyBindingKind_Normal;
};

// Scribe's default bindings. An Override binding takes precedence over the view that has focus. The terminal's commands
// need that, because a terminal binds every chord that it can send to its program.
constexpr DefaultBinding kBindings[] = {
    {"Cmd Shift P", "view.palette"},
    {"Cmd Q", "app.quit"},
    {"Ctrl `", "terminal.toggle", PrAppKeyBindingKind_Override},
    {"Ctrl Shift `", "terminal.new", PrAppKeyBindingKind_Override},
    {"Ctrl PageDown", "terminal.next", PrAppKeyBindingKind_Override},
    {"Ctrl PageUp", "terminal.previous", PrAppKeyBindingKind_Override},
};

// Adds one of Scribe's own commands in `category`.
void addCommand(Scribe& s, const char* id, const char* title, PrCommandRunFn run, const char* category = "Scribe") {
    PrCommandDesc desc{.id = id, .title = title, .category = category, .run = run, .context = &s};
    prCommandRegistryAdd(s.commands, &desc);
}

// The terminal that shows in the panel, or null if the panel has no terminals.
PrTerminal* shownTerminal(Scribe& s) {
    return s.terminal < s.terminals.count() ? s.terminals[s.terminal] : nullptr;
}

// Returns true if the terminal that shows had focus in the last frame.
bool terminalHasFocus(Scribe& s) {
    PrTerminal* terminal = shownTerminal(s);
    return terminal != nullptr && prTerminalHasFocus(terminal);
}

// Gives focus to the editor's text, when the panel hides or its last terminal closes.
void focusText(Scribe& s) {
    PrLayoutNode text = prTextEditorTextNode(s.editor);
    if (text != kPrLayoutNodeNone)
        prUiSetFocus(s.ui, text);
}

// Closes the terminal that shows, and shows the next one, or the previous one if it was last. Hides the panel if no
// terminals remain.
void closeTerminal(Scribe& s) {
    PrTerminal* terminal = shownTerminal(s);
    if (terminal == nullptr)
        return;
    prTerminalDestroy(terminal);
    s.terminals.erase(s.terminal);
    if (s.terminals.isEmpty()) {
        s.terminalShown = false;
        s.terminal = 0;
        focusText(s);
        return;
    }
    if (s.terminal >= s.terminals.count())
        s.terminal = s.terminals.count() - 1;
    prTerminalFocus(s.terminals[s.terminal]);
}

// Shows the terminal `step` places after the one that shows, wrapping around.
void cycleTerminal(Scribe& s, int32_t step) {
    uint32_t count = s.terminals.count();
    if (count == 0)
        return;
    s.terminal = uint32_t((int64_t(s.terminal) + step + count) % count);
    s.terminalShown = true;
    prTerminalFocus(s.terminals[s.terminal]);
}

// Shows the file named by a terminal's link at the link's line and column. Opens the file if no document holds it.
void openTerminalFile(void* context, const PrTerminalFileLink* link) {
    Scribe& s = scribeOf(context);
    PrTextEditorDocument* document = prTextEditorDocumentFromPath(s.editor, link->path);
    if (document == nullptr) {
        PrTextEditorDocumentDesc desc{.path = link->path};
        if (prTextEditorDocumentCreate(s.editor, &desc, &document) != PrStatus_Ok)
            return;
    }
    // The link counts from 1, and the editor from 0.
    uint32_t line = link->line > 0 ? link->line - 1 : 0;
    uint32_t column = link->column > 0 ? link->column - 1 : 0;
    prTextEditorShowAt(s.editor, document, line, column);
}

// Adds the commands of the terminal panel.
void addTerminalCommands(Scribe& s) {
    const char* category = "Terminal";
    addCommand(s, "terminal.toggle", "Toggle Terminal", [](void* c, PrCommandCall*) {
        Scribe& s = scribeOf(c);
        if (s.terminals.isEmpty()) {
            openTerminal(s);
        } else if (s.terminalShown && terminalHasFocus(s)) {
            s.terminalShown = false;
            focusText(s);
        } else {
            s.terminalShown = true;
            prTerminalFocus(shownTerminal(s));
        }
    }, category);
    addCommand(s, "terminal.new", "New Terminal", [](void* c, PrCommandCall*) {
        openTerminal(scribeOf(c));
    }, category);
    addCommand(s, "terminal.close", "Close Terminal", [](void* c, PrCommandCall*) {
        closeTerminal(scribeOf(c));
    }, category);
    addCommand(s, "terminal.next", "Next Terminal", [](void* c, PrCommandCall*) {
        cycleTerminal(scribeOf(c), 1);
    }, category);
    addCommand(s, "terminal.previous", "Previous Terminal", [](void* c, PrCommandCall*) {
        cycleTerminal(scribeOf(c), -1);
    }, category);

    // Commands of the shell integration, which act on the terminal that shows. While the terminal has focus, its own
    // keys scroll to its prompts.
    addCommand(s, "terminal.copyCommandOutput", "Copy Last Command Output", [](void* c, PrCommandCall*) {
        if (PrTerminal* terminal = shownTerminal(scribeOf(c)))
            prTerminalCopyCommandOutput(terminal);
    }, category);
    addCommand(s, "terminal.selectCommandOutput", "Select Command Output", [](void* c, PrCommandCall*) {
        if (PrTerminal* terminal = shownTerminal(scribeOf(c)))
            prTerminalSelectCommandOutput(terminal);
    }, category);
    addCommand(s, "terminal.previousPrompt", "Scroll to Previous Prompt", [](void* c, PrCommandCall*) {
        if (PrTerminal* terminal = shownTerminal(scribeOf(c)))
            prTerminalScrollToPrompt(terminal, PrTerminalDirection_Previous);
    }, category);
    addCommand(s, "terminal.nextPrompt", "Scroll to Next Prompt", [](void* c, PrCommandCall*) {
        if (PrTerminal* terminal = shownTerminal(scribeOf(c)))
            prTerminalScrollToPrompt(terminal, PrTerminalDirection_Next);
    }, category);
}

// Returns the number of terminals with an alert that the user has not seen: a bell, or a notification. The terminal
// that shows in the panel is not counted, unless the panel is hidden.
uint32_t alertingTerminals(Scribe& s) {
    uint32_t count = 0;
    for (uint32_t i = 0; i < s.terminals.count(); ++i) {
        bool shown = s.terminalShown && i == s.terminal;
        if (!shown && prTerminalAlerts(s.terminals[i]) != 0)
            ++count;
    }
    return count;
}

// Returns the style of a block of `extent` px.
PrLayoutStyleIndex blockStyle(PrLayoutTree* tree, PrVec2 extent) {
    PrLayoutBoxStyle box = prLayoutBoxStyleDefault();
    box.display = PrLayoutDisplay_Block;
    box.width = prLayoutLengthPx(extent.x);
    box.height = prLayoutLengthPx(extent.y);
    PrLayoutStyle style = prLayoutStyleDefault();
    style.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
    return prLayoutStyleIntern(tree, &style);
}

// Declares the dialog that confirms the terminal's waiting paste, if one waits. The dialog shows the first lines of the
// paste and its line count. The Paste button has focus, so Enter presses it, and it sends the paste to the program.
// Cancel, or dismissing the dialog with Escape or otherwise, drops the paste.
void confirmPaste(Scribe& s, PrTerminal* terminal) {
    PrTerminalPendingPaste pending{};
    if (!prTerminalPendingPaste(terminal, &pending))
        return;
    PrKit* kit = s.kit;
    PrLayoutNode node = prTerminalNode(terminal);
    // The dialog's open state goes with the node that it was kept on. On the node that kept it for this terminal, a
    // closed dialog was dismissed. For another terminal or on another node, the dialog opens.
    if (s.pasteNode != node || s.pasteTerminal != terminal) {
        prKitSetOpen(kit, node, true);
        s.pasteNode = node;
        s.pasteTerminal = terminal;
    }
    String title = format("Paste {} {}?", pending.lineCount, pending.lineCount == 1 ? "line" : "lines");
    PrLayoutNode body = prKitDialog(kit, node, {.title = title}, {});
    if (body == kPrLayoutNodeNone) {
        prTerminalAnswerPaste(terminal, false);
        s.pasteNode = kPrLayoutNodeNone;
        s.pasteTerminal = nullptr;
        return;
    }
    PrKitTextStyle note{.role = PrKitTextRole_Body, .tone = PrKitTone_Secondary, .wrap = PrKitWrap_Wrap};
    prKitLabel(kit, body, {.text = "Each line runs as a command as it arrives."}, note);
    PrKitTextStyle mono{.role = PrKitTextRole_Mono, .wrap = PrKitWrap_Clip, .preserve = true};
    prKitLabel(kit, body, {.text = pending.preview}, mono);
    if (pending.lineCount > pending.previewLineCount) {
        uint32_t more = pending.lineCount - pending.previewLineCount;
        String text = format("and {} {}", more, more == 1 ? "more line" : "more lines");
        PrKitTextStyle small{.role = PrKitTextRole_BodySmall, .tone = PrKitTone_Muted};
        prKitLabel(kit, body, {.text = text}, small);
    }
    PrLayoutNode footer = prKitDialogFooter(kit, body);
    PrLayoutNode cancel = prKitButton(kit, footer, {.text = "Cancel"}, {});
    PrLayoutNode paste = prKitButton(kit, footer, {.text = "Paste"}, {.variant = PrKitButtonVariant_Primary});
    prUiAddFlags(s.ui, paste, PrUiFlag_FocusDefault);
    bool pasted = prKitActivated(kit, paste);
    if (!pasted && !prKitActivated(kit, cancel))
        return;
    prKitSetOpen(kit, node, false);
    prTerminalAnswerPaste(terminal, pasted);
    s.pasteNode = kPrLayoutNodeNone;
    s.pasteTerminal = nullptr;
}

// Declares the terminal panel: a header line and the terminal that shows below it. The header names the terminal and
// counts the other terminals that need attention.
void buildTerminalPanel(Scribe& s, PrLayoutNode root, PrVec2 extent) {
    PrTerminal* terminal = shownTerminal(s);
    if (!s.terminalShown || terminal == nullptr)
        return;
    String header = format("Terminal {} of {}: {}", s.terminal + 1, s.terminals.count(), prTerminalTitle(terminal));
    PrProcessState state = prTerminalProcessState(terminal);
    PrVtermShellInfo shell = prTerminalShellInfo(terminal);
    if (prTerminalLaunchStatus(terminal) != PrStatus_Ok)
        header.append("  (cannot start)");
    else if (state.exited)
        header.append("  (exited)");
    else if (shell.state != PrVtermShellState_Running && shell.lastStatus == PrVtermCommandStatus_Failed)
        header.append(format("  (last command exited with {})", shell.lastExitCode));
    uint32_t alerting = alertingTerminals(s);
    if (alerting != 0)
        formatTo(header, "   {} more {} attention", alerting, alerting == 1 ? "needs" : "need");
    prKitLabel(s.kit, root, {.text = header}, {.role = PrKitTextRole_BodySmall, .tone = PrKitTone_Muted});
    PrVec2 screen{extent.x, prF32Max(extent.y - kTerminalHeaderHeight, 0)};
    // The terminal's view paints its own background, below the header.
    PrLayoutTree* tree = prUiTree(s.ui);
    PrLayoutNode box = prUiElement(s.ui, root, prHashString("terminal", 0), blockStyle(tree, screen), 0);
    PrUiPalette palette = prKitUiPalette(&s.kit->theme.palette);
    prTerminalFrame(terminal, s.ui, &palette, box, PrTerminalBackground_View);
    confirmPaste(s, terminal);
}

// A menu of `items`.
template <uint32_t N>
Menu menuOf(PrStringView title, const PrStringView (&items)[N]) {
    return Menu{title, Array<PrStringView>(items)};
}

// Scribe's menus.
Array<Menu> scribeMenus() {
    Array<Menu> menus;
    menus.push(menuOf("File", {"file.save", "", "view.palette", "", "app.quit"}));
    menus.push(menuOf("Edit", {
        "edit.undo", "edit.redo", "", "edit.cut", "edit.copy", "edit.paste", "", "edit.selectAll",
    }));
    menus.push(menuOf("Selection", {"cursor.addAbove", "cursor.addBelow", "cursor.single"}));
    menus.push(menuOf("View", {
        "view.toggleWrap", "view.lineNumbers", "", "view.directionLtr", "view.directionRtl", "view.directionAuto", "",
        "view.horizontal", "view.verticalRl", "view.verticalLr",
    }));
    menus.push(menuOf("Go", {
        "language.definition", "language.hover", "", "language.nextProblem", "language.previousProblem",
    }));
    menus.push(menuOf("Compare", {
        "diff.compareSaved", "diff.nextChange", "diff.previousChange", "", "diff.toggleSync", "diff.clearSyncs", "",
        "diff.close",
    }));
    menus.push(menuOf("Debug", {
        "debug.continue", "debug.stop", "", "debug.stepOver", "debug.stepInto", "debug.stepOut", "",
        "debug.toggleBreakpoint",
    }));
    return menus;
}

// Declares the menu bar, whose height afterLayout keeps for the text below it. Returns true if a menu is open.
bool buildMenus(Scribe& s, PrLayoutNode root) {
    s.menuBar = prKitMenuBar(s.kit, root, {});
    bool open = false;
    for (const Menu& menu : s.menus) {
        PrLayoutNode title = prKitMenuBarItem(s.kit, s.menuBar, {.text = menu.title});
        PrLayoutNode popover = prKitPopover(s.kit, title, {}, {});
        if (popover == kPrLayoutNodeNone)
            continue;
        open = true;
        PrLayoutNode list = prKitMenu(s.kit, popover, {}, {.minWidth = 240});
        for (PrStringView id : menu.items) {
            if (id.isEmpty())
                prKitMenuSeparator(s.kit, list, {});
            else
                prKitRegistryMenuItem(s.kit, list, s.commands, s.keymap, id, {});
        }
    }
    return open;
}

// The status line: the document's file and state, the caret, and what the editor last had to say.
String statusLine(Scribe& s) {
    PrTextEditorDocument* document = prTextEditorShown(s.editor);
    if (document == nullptr)
        return "no document";
    PrTextEditorDocumentInfo info = prTextEditorDocumentInfo(document);
    PrTextViewInfo view = prTextViewInfo(prTextEditorDocumentView(document));
    PrTextEditorOptions options = prTextEditorOptions(s.editor);
    String state(info.edited ? "edited" : "saved");
    if (info.loading)
        state = format("loading {}%", int(info.loaded * 100));
    String language("plain text");
    if (const PrSyntaxLanguage* named = prTextEditorDocumentLanguage(document)) {
        language = named->name;
        if (info.parsing)
            language.append(", parsing");
    }
    const char* servers[] = {"", ", starting server", "", ", server failed"};
    language.append(servers[info.server]);
    if (info.errors != 0 || info.warnings != 0)
        formatTo(language, "  {} errors, {} warnings", info.errors, info.warnings);
    PrStringView path = prTextEditorDocumentPath(document);
    if (path.isEmpty())
        path = "untitled";
    PrStringView wrap = options.wrap ? "wrap" : "no wrap";
    PrStringView endings = info.crlf ? "  CRLF" : "  LF";
    String line = format("{}   {}  Ln {}, Col {}  {} lines  {}{}  {}", path, state, view.caret.line + 1,
        view.caret.column + 1, view.lineCount, wrap, endings, language);
    PrTextEditorDiff* diff = prTextEditorShownDiff(s.editor);
    if (diff != nullptr && prTextEditorDiffIsMerge(diff)) {
        uint32_t conflicts = prTextEditorDiffConflictCount(diff);
        formatTo(line, "   {} {}", conflicts, conflicts == 1 ? "conflict" : "conflicts");
    }
    PrStringView said = prTextEditorStatus(s.editor);
    if (!said.isEmpty())
        formatTo(line, "   {}", said);
    // While the panel shows, its header reports the terminals that need attention instead.
    uint32_t alerting = s.terminalShown ? 0 : alertingTerminals(s);
    if (alerting != 0)
        formatTo(line, "   {} {} attention", alerting, alerting == 1 ? "terminal needs" : "terminals need");
    return line;
}

} // namespace

void openEditor(Scribe& s) {
    s.keymap = prAppKeymapCreate();
    s.languages = prSyntaxRegistryCreateDefault();
    s.menus = scribeMenus();
    s.launcher = prProcessLauncherCreate(PrProcessBackend_Default);
    PrTextEditorDesc desc{
        .ui = s.kit->ui,
        .font = s.font,
        .app = s.app,
        .clock = s.clock,
        .fs = s.fs,
        .launcher = s.launcher,
        .languages = s.languages,
        .commands = s.commands,
        .keymap = s.keymap,
    };
    s.editor = prTextEditorCreate(&desc);
    // clangd serves C and C++, wherever the PATH has it. A program that cannot start leaves its documents unserved.
    PrStringView clangdLanguages[] = {"c", "cpp"};
    PrTextEditorServerDesc clangd{.languages = clangdLanguages, .languageCount = 2, .program = "clangd"};
    prTextEditorAddServer(s.editor, &clangd);
    addCommand(s, "view.palette", "Show All Commands", [](void* c, PrCommandCall*) {
        scribeOf(c).paletteRequested = true;
    });
    addTerminalCommands(s);
    for (const DefaultBinding& binding : kBindings)
        prAppKeymapBind(s.keymap, binding.chord, binding.command, "", binding.kind);
}

bool openDocument(Scribe& s, PrStringView path) {
    PrTextEditorDocumentDesc desc{};
    if (!path.isEmpty())
        desc.path = path;
    PrTextEditorDocument* document = nullptr;
    return prTextEditorDocumentCreate(s.editor, &desc, &document) == PrStatus_Ok;
}

void setDebuggee(Scribe& s, PrStringView program) {
    // lldb-dap is part of the toolchain, which xcrun finds on Apple's platforms, and is on the PATH elsewhere.
#if defined(__APPLE__)
    PrStringView adapter = "xcrun";
    PrStringView arguments[] = {"lldb-dap"};
    uint32_t argumentCount = 1;
#else
    PrStringView adapter = "lldb-dap";
    const PrStringView* arguments = nullptr;
    uint32_t argumentCount = 0;
#endif
    String launch("{\"program\":\"");
    for (size_t i = 0; i < program.size; ++i) {
        char c = program.data[i];
        if (c == '"' || c == '\\')
            launch.append('\\');
        launch.append(c);
    }
    launch.append("\"}");
    PrTextEditorDebuggerDesc desc{
        .program = adapter,
        .arguments = arguments,
        .argumentCount = argumentCount,
        .adapterId = "lldb-dap",
        .launch = launch,
    };
    prTextEditorSetDebugger(s.editor, &desc);
}

bool openDiff(Scribe& s, PrStringView oldPath, PrStringView newPath) {
    PrTextEditorDocumentDesc oldDesc{.path = oldPath};
    PrTextEditorDocumentDesc newDesc{.path = newPath};
    PrTextEditorDocument* old = nullptr;
    PrTextEditorDocument* young = nullptr;
    if (prTextEditorDocumentCreate(s.editor, &oldDesc, &old) != PrStatus_Ok ||
            prTextEditorDocumentCreate(s.editor, &newDesc, &young) != PrStatus_Ok)
        return false;
    prTextEditorDiffCreate(s.editor, old, young);
    return true;
}

void openText(Scribe& s, PrStringView text, PrStringView name) {
    PrTextEditorDocumentDesc desc{.text = text, .name = name};
    PrTextEditorDocument* document = nullptr;
    prTextEditorDocumentCreate(s.editor, &desc, &document);
}

void openTerminal(Scribe& s) {
    PR_ASSERT(s.fonts != nullptr);
    PrFontFamily mono{.generic = PrFontGeneric_Monospace};
    PrFontStyle style = prFontStyleDefault();
    style.size = 13;
    // A terminal starts in the directory of the panel's shown terminal, or else in the workspace of the shown document.
    PrRawString directory = prRawStringNull();
    PrTextEditorDocument* document = prTextEditorShown(s.editor);
    if (PrTerminal* shown = shownTerminal(s))
        directory = prTerminalWorkingDirectory(shown);
    else if (document != nullptr)
        directory = prTextEditorDocumentWorkspace(document);
    PrTerminalDesc desc{
        .app = s.app,
        .clock = s.clock,
        .font = PrTextFontDesc{.set = s.fonts, .families = &mono, .familyCount = 1, .style = style},
        .shaper = s.shaper,
        .launcher = s.launcher,
        .directory = prRawStringView(&directory),
        .fs = s.fs,
        .scrollback = kPrTerminalScrollbackDefault,
        .notificationTag = s.nextTerminalTag,
        .openFile = openTerminalFile,
        .openFileContext = &s,
    };
    PrTerminal* terminal = prTerminalCreate(&desc);
    prRawStringReset(&directory);
    ++s.nextTerminalTag;
    s.terminals.push(terminal);
    s.terminal = s.terminals.count() - 1;
    s.terminalShown = true;
    prTerminalFocus(terminal);
}

void closeEditor(Scribe& s) {
    for (PrTerminal* terminal : s.terminals)
        prTerminalDestroy(terminal);
    s.terminals.clear();
    prTextEditorDestroy(s.editor);
    prProcessLauncherDestroy(s.launcher);
    prSyntaxRegistryDestroy(s.languages);
    prAppKeymapDestroy(s.keymap);
}

void buildScribe(Scribe& s, PrLayoutNode root, PrVec2 extent) {
    prUiCommandScope(s.ui, root, s.commands, s.keymap, "");
    // The terminals' programs see the color scheme that the window's theme follows.
    PrAppColorScheme scheme = prUiUserPreferences(s.ui).colorScheme;
    for (PrTerminal* terminal : s.terminals)
        prTerminalSetColorScheme(terminal, scheme);
    bool menuOpen = buildMenus(s, root);
    float height = extent.y - kStatusHeight - s.menuHeight;
    float panel = 0;
    if (s.terminalShown && shownTerminal(s) != nullptr) {
        // The panel takes its preferred height, but leaves at least a third of the space to the text.
        panel = s.terminalHeight < height * 2 / 3 ? s.terminalHeight : height * 2 / 3;
        panel = panel > 0 ? panel : 0;
    }
    float text = height - panel;
    PrUiPalette palette = prKitUiPalette(&s.kit->theme.palette);
    prTextEditorFrame(s.editor, root, PrVec2{extent.x, text > 0 ? text : 0}, &palette);
    buildTerminalPanel(s, root, PrVec2{extent.x, panel});

    if (s.paletteRequested) {
        prKitSetOpen(s.kit, root, true);
        s.paletteRequested = false;
    }
    PrLayoutNode list = prKitRegistryPalette(s.kit, root, s.commands, s.keymap, s.paletteQuery);
    PrStringView query{};
    if (list == kPrLayoutNodeNone) {
        s.paletteQuery.clear();
    } else if (prKitTextChanged(s.kit, list, &query)) {
        s.paletteQuery = query;
    }
    // A command runs on the text, so typing goes on there once what floats over it closes.
    PrLayoutNode textNode = prTextEditorTextNode(s.editor);
    bool closed = (s.paletteOpen && list == kPrLayoutNodeNone) || (s.menuOpen && !menuOpen);
    if (textNode != kPrLayoutNodeNone && closed && !terminalHasFocus(s))
        prUiSetFocus(s.ui, textNode);
    s.paletteOpen = list != kPrLayoutNodeNone;
    s.menuOpen = menuOpen;
    prKitLabel(s.kit, root, {.text = statusLine(s)}, {.role = PrKitTextRole_BodySmall, .tone = PrKitTone_Muted});
}

bool afterLayout(Scribe& s) {
    bool again = prTextEditorLaidOut(s.editor);
    PrRect bar = prLayoutRectToPx(prLayoutNodeBounds(prUiTree(s.ui), s.menuBar, PrLayoutCoordinates_Viewport));
    if (bar.bottom - bar.top != s.menuHeight) {
        s.menuHeight = bar.bottom - bar.top;
        again = true;
    }
    return again;
}

bool handleEvent(Scribe& s, const PrAppEvent& event) {
    if (event.kind == PrAppEventKind_Wake) {
        for (PrTerminal* terminal : s.terminals)
            prTerminalService(terminal, prUiWindow(s.ui));
        return false;
    }
    if (event.kind != PrAppEventKind_Notification)
        return false;
    for (uint32_t i = 0; i < s.terminals.count(); ++i) {
        if (prTerminalNotificationTag(s.terminals[i]) != event.tag)
            continue;
        s.terminal = i;
        s.terminalShown = true;
        prTerminalFocus(s.terminals[i]);
        break;
    }
    return true;
}

} // namespace scribe
