// The terminal app's interface: its tabs, its windows and their commands, and the work on its terminals.

#include "apps/terminal/terminal_app.h"

#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/hash.h"
#include "pr/kit_button.h"
#include "pr/kit_menu.h"
#include "pr/kit_text.h"
#include "pr/kit_theme.h"
#include "pr/layout_query.h"
#include "pr/layout_tree.h"
#include "pr/print.h"
#include "pr/process_select.h"
#include "pr/ui_command.h"

namespace terminal {

using namespace pr;

namespace {

TerminalWindow& windowOf(void* context) {
    return *static_cast<TerminalWindow*>(context);
}

// The chords of the app's commands. On a Mac they use Command, which a terminal leaves to the app. Elsewhere they use
// Control with Shift, because the program receives Control chords.
#if defined(__APPLE__)
constexpr const char* kNewTab = "Cmd T";
constexpr const char* kCloseTab = "Cmd W";
constexpr const char* kNewWindow = "Cmd N";
constexpr const char* kQuit = "Cmd Q";
#else
constexpr const char* kNewTab = "Ctrl Shift T";
constexpr const char* kCloseTab = "Ctrl Shift W";
constexpr const char* kNewWindow = "Ctrl Shift N";
constexpr const char* kQuit = "";
#endif

// The font zoom levels that zooming in and out steps through, as in a browser.
constexpr float kZooms[] = {0.25f, 0.33f, 0.5f, 0.67f, 0.75f, 0.8f, 0.9f, 1, 1.1f, 1.25f, 1.5f, 1.75f, 2, 2.5f, 3, 4};

// The size of the terminals' font at a zoom of 1, in px.
constexpr float kFontSize = 13;

// The monospaced family that the terminals are set in.
const PrFontFamily kMono{.generic = PrFontGeneric_Monospace};

// Binds `chord` to the command `id` of the window, if `chord` is not empty. The binding is an override, because the
// terminal binds every chord that it can send to its program.
void bindChord(TerminalWindow& w, const char* id, const char* chord) {
    if (chord[0] != 0)
        prAppKeymapBind(w.keymap, chord, id, "", PrAppKeyBindingKind_Override);
}

// Adds a command of the window, bound to `chord` if it is not empty (bindChord).
void addCommand(TerminalWindow& w, const char* id, const char* title, const char* chord, PrCommandRunFn run) {
    PrCommandDesc desc{.id = id, .title = title, .category = "Terminal", .run = run, .context = &w};
    prCommandRegistryAdd(w.commands, &desc);
    bindChord(w, id, chord);
}

// The terminals' font, at the app's zoom.
PrTextFontDesc fontOf(const TerminalApp& app) {
    PrFontStyle style = prFontStyleDefault();
    style.size = kFontSize * app.zoom;
    return PrTextFontDesc{.set = app.fonts, .families = &kMono, .familyCount = 1, .style = style};
}

// Returns the zoom after `zoom` in the direction of `step`, or `zoom` if it is at the end of the range.
float zoomStep(float zoom, int32_t step) {
    if (step > 0) {
        for (float z : kZooms) {
            if (z > zoom + 0.001f)
                return z;
        }
    } else {
        for (size_t i = countOf(kZooms); i-- > 0;) {
            if (kZooms[i] < zoom - 0.001f)
                return kZooms[i];
        }
    }
    return zoom;
}

// Sets the zoom of every terminal's font.
void setZoom(TerminalApp& app, float zoom) {
    if (zoom == app.zoom)
        return;
    app.zoom = zoom;
    PrTextFontDesc font = fontOf(app);
    for (const TerminalTab& tab : app.tabs)
        prTerminalSetFont(tab.terminal, &font);
}

// The id of a terminal's tab: its notification tag, which no other terminal of the app has.
uint64_t idOf(const PrTerminal* terminal) {
    return prTerminalNotificationTag(terminal);
}

// Returns the tab whose id is `id`, or null if no tab has it.
TerminalTab* PR_NULLABLE tabWithId(TerminalApp& app, uint64_t id) {
    for (TerminalTab& tab : app.tabs) {
        if (idOf(tab.terminal) == id)
            return &tab;
    }
    return nullptr;
}

// Returns the tab of `terminal`.
TerminalTab& tabOf(TerminalApp& app, const PrTerminal* terminal) {
    TerminalTab* tab = tabWithId(app, idOf(terminal));
    PR_ASSERT(tab != nullptr);
    return *tab;
}

// Returns the terminal of the window's selected tab, or null if the window has no tabs.
PrTerminal* PR_NULLABLE selectedOf(TerminalWindow& w) {
    TerminalTab* tab = tabWithId(*w.app, prKitTabsSelected(w.tabs));
    return tab != nullptr ? tab->terminal : nullptr;
}

// Follows a tab out of the window's strip: a window left without tabs closes, and otherwise, if the tab was `selected`,
// the tab selected in its place takes focus.
void vacated(TerminalWindow& w, bool selected) {
    if (prKitTabsCount(w.tabs) == 0) {
        TerminalHost& host = w.app->host;
        if (host.close != nullptr)
            host.close(host.context, w);
        return;
    }
    if (selected)
        prTerminalFocus(selectedOf(w));
}

// Shows the window's tab `step` after the one that shows, wrapping around the ends of its strip.
void cycle(TerminalWindow& w, int32_t step) {
    if (TerminalTab* tab = tabWithId(*w.app, prKitTabsStep(w.tabs, step)))
        prTerminalFocus(tab->terminal);
}

// Applies a move of a tab between windows: a tab dropped on the window's strip from another window, or torn off from it
// into a window of its own. A window keeps its last tab.
void applyMove(TerminalWindow& w, const PrKitTabMove& move) {
    TerminalApp& app = *w.app;
    TerminalTab* tab = tabWithId(app, move.id);
    if (tab == nullptr)
        return;
    PrTerminal* terminal = tab->terminal;
    if (move.kind == PrKitTabMoveKind_Received) {
        moveTab(app, terminal, w, move.index);
        return;
    }
    if (app.host.open == nullptr || prKitTabsCount(w.tabs) < 2)
        return;
    bool placed = move.position.display != kPrAppDisplayNone;
    if (TerminalWindow* torn = newWindow(app, placed ? &move.position : nullptr))
        moveTab(app, terminal, *torn, 0);
}

// Declares the dialog that confirms the shown terminal's waiting paste, if one waits. The dialog shows the first lines
// of the paste and its line count. The Paste button has focus, so Enter presses it, and it sends the paste to the
// program. Cancel, or dismissing the dialog with Escape or otherwise, drops the paste.
void confirmPaste(TerminalWindow& w, TerminalTab& tab) {
    PrTerminalPendingPaste pending{};
    if (!prTerminalPendingPaste(tab.terminal, &pending))
        return;
    PrKit* kit = w.kit;
    PrLayoutNode node = prTerminalNode(tab.terminal);
    // The dialog's open state goes with the node that it was kept on. On the node that kept it, a closed dialog was
    // dismissed. On another, the dialog opens.
    if (tab.pasteNode != node) {
        prKitSetOpen(kit, node, true);
        tab.pasteNode = node;
    }
    String title = format("Paste {} {}?", pending.lineCount, pending.lineCount == 1 ? "line" : "lines");
    PrLayoutNode body = prKitDialog(kit, node, {.title = title}, {});
    if (body == kPrLayoutNodeNone) {
        prTerminalAnswerPaste(tab.terminal, false);
        tab.pasteNode = kPrLayoutNodeNone;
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
    prUiAddFlags(w.ui, paste, PrUiFlag_FocusDefault);
    bool pasted = prKitActivated(kit, paste);
    if (!pasted && !prKitActivated(kit, cancel))
        return;
    prKitSetOpen(kit, node, false);
    prTerminalAnswerPaste(tab.terminal, pasted);
    tab.pasteNode = kPrLayoutNodeNone;
}

} // namespace

void openApp(TerminalApp& app) {
    app.launcher = prProcessLauncherCreate(PrProcessBackend_Default);
}

void closeApp(TerminalApp& app) {
    PR_ASSERT(app.windows.isEmpty() && app.tabs.isEmpty());
    prProcessLauncherDestroy(app.launcher);
    app.launcher = nullptr;
}

TerminalWindow* PR_NULLABLE newWindow(TerminalApp& app, const PrAppDisplayPosition* PR_NULLABLE position) {
    return app.host.open != nullptr ? app.host.open(app.host.context, position) : nullptr;
}

void openWindow(TerminalApp& app, TerminalWindow& w) {
    w.app = &app;
    w.grid = app.grid;
    app.grid = PrUVec2{};
    app.windows.push(&w);
    w.tabs = prKitTabsCreate();
    w.commands = prCommandRegistryCreate();
    w.keymap = prAppKeymapCreate();
    addCommand(w, "tab.new", "New Tab", kNewTab, [](void* c, PrCommandCall*) { openTab(windowOf(c)); });
    addCommand(w, "tab.close", "Close Tab", kCloseTab, [](void* c, PrCommandCall*) {
        TerminalWindow& w = windowOf(c);
        if (PrTerminal* selected = selectedOf(w))
            closeTab(*w.app, selected);
    });
    addCommand(w, "tab.next", "Next Tab", "Ctrl Tab", [](void* c, PrCommandCall*) { cycle(windowOf(c), 1); });
    addCommand(w, "tab.previous", "Previous Tab", "Ctrl Shift Tab", [](void* c, PrCommandCall*) {
        cycle(windowOf(c), -1);
    });
    addCommand(w, "window.new", "New Window", kNewWindow, [](void* c, PrCommandCall*) {
        if (TerminalWindow* opened = newWindow(*windowOf(c).app, nullptr))
            openTab(*opened);
    });
    addCommand(w, "app.quit", "Quit", kQuit, [](void* c, PrCommandCall*) {
        TerminalApp& app = *windowOf(c).app;
        if (app.app != nullptr)
            prAppStop(app.app);
    });
    // The browser's zoom chords, with the primary modifier: Command on a Mac and Control elsewhere. Elsewhere this
    // takes Control with minus away from the program, as the platforms' own terminals do.
    addCommand(w, "view.zoomIn", "Zoom In", "Cmd =", [](void* c, PrCommandCall*) {
        TerminalApp& app = *windowOf(c).app;
        setZoom(app, zoomStep(app.zoom, 1));
    });
    bindChord(w, "view.zoomIn", "Cmd Shift =");
    bindChord(w, "view.zoomIn", "Cmd Shift +");
    addCommand(w, "view.zoomOut", "Zoom Out", "Cmd -", [](void* c, PrCommandCall*) {
        TerminalApp& app = *windowOf(c).app;
        setZoom(app, zoomStep(app.zoom, -1));
    });
    addCommand(w, "view.zoomReset", "Actual Size", "Cmd 0", [](void* c, PrCommandCall*) {
        setZoom(*windowOf(c).app, 1);
    });
}

void closeWindow(TerminalWindow& w) {
    TerminalApp& app = *w.app;
    for (uint32_t i = app.tabs.count(); i-- > 0;) {
        if (app.tabs[i].window == &w) {
            prTerminalDestroy(app.tabs[i].terminal);
            app.tabs.erase(i);
        }
    }
    prKitTabsDestroy(w.tabs);
    prAppKeymapDestroy(w.keymap);
    prCommandRegistryDestroy(w.commands);
    w.tabs = nullptr;
    w.keymap = nullptr;
    w.commands = nullptr;
    app.windows.erase(app.windows.find(&w));
}

void openTab(TerminalWindow& w) {
    PR_ASSERT(w.kit != nullptr && w.app != nullptr);
    TerminalApp& app = *w.app;
    Array<PrStringView> arguments;
    for (const String& argument : app.arguments)
        arguments.push(argument);
    // A new tab starts in the working directory of the tab that shows.
    PrRawString directory = prRawStringNull();
    if (PrTerminal* selected = selectedOf(w))
        directory = prTerminalWorkingDirectory(selected);
    PrTerminalDesc desc{
        .app = app.app,
        .clock = app.clock,
        .font = fontOf(app),
        .shaper = app.shaper,
        .launcher = app.launcher,
        .program = app.program,
        .arguments = arguments.isEmpty() ? nullptr : &arguments[0],
        .argumentCount = arguments.count(),
        .directory = prRawStringView(&directory),
        .fs = app.fs,
        .compress = app.compress,
        .images = app.images,
        .scrollback = app.scrollback,
        .notificationTag = app.nextTag,
    };
    PrTerminal* terminal = prTerminalCreate(&desc);
    prRawStringReset(&directory);
    ++app.nextTag;
    app.tabs.push(TerminalTab{.terminal = terminal, .window = &w});
    prKitTabsInsert(w.tabs, idOf(terminal), prKitTabsCount(w.tabs));
    prKitTabsSelect(w.tabs, idOf(terminal));
    prTerminalFocus(terminal);
}

Array<PrTerminal*> tabsOf(TerminalWindow& w) {
    Array<PrTerminal*> terminals;
    for (uint32_t i = 0; i < prKitTabsCount(w.tabs); ++i)
        terminals.push(tabWithId(*w.app, prKitTabsAt(w.tabs, i))->terminal);
    return terminals;
}

void closeTab(TerminalApp& app, PrTerminal* terminal) {
    TerminalTab& tab = tabOf(app, terminal);
    TerminalWindow& w = *tab.window;
    uint64_t id = idOf(terminal);
    bool selected = prKitTabsSelected(w.tabs) == id;
    app.tabs.erase(uint32_t(&tab - app.tabs.data()));
    prKitTabsRemove(w.tabs, id);
    vacated(w, selected);
    prTerminalDestroy(terminal);
}

void moveTab(TerminalApp& app, PrTerminal* terminal, TerminalWindow& to, uint32_t index) {
    TerminalTab& tab = tabOf(app, terminal);
    TerminalWindow& from = *tab.window;
    uint64_t id = idOf(terminal);
    bool selected = prKitTabsSelected(from.tabs) == id;
    tab.window = &to;
    prKitTabsMove(from.tabs, to.tabs, id, index);
    prTerminalFocus(terminal);
    if (&from == &to)
        return;
    // The window that the tab left closes if it has no tabs left, so it is asked for a frame first.
    if (from.appWindow != nullptr)
        prAppWindowRequestFrame(from.appWindow);
    vacated(from, selected);
}

void serviceTabs(TerminalApp& app) {
    for (const TerminalTab& tab : app.tabs)
        prTerminalService(tab.terminal, tab.window->appWindow);
    for (uint32_t i = app.tabs.count(); i-- > 0;) {
        if (i >= app.tabs.count())
            continue;
        PrProcessState state = prTerminalProcessState(app.tabs[i].terminal);
        if (state.exited && state.outputEnded)
            closeTab(app, app.tabs[i].terminal);
    }
}

void buildWindow(TerminalWindow& w, PrLayoutNode root, PrVec2 extent) {
    TerminalApp& app = *w.app;
    prUiCommandScope(w.ui, root, w.commands, w.keymap, "");
    // The strip reports a tab moved between windows before its tabs, so that the round shows the tab where it went.
    PrKitTabStrip content{.tabs = w.tabs, .group = kTabGroup, .reorderable = true, .collapsesSingle = true};
    w.strip = prKitTabStrip(w.kit, root, content, {});
    PrKitTabMove move{};
    if (prKitTabMoved(w.kit, w.strip, &move))
        applyMove(w, move);
    PrAppColorScheme scheme = prUiUserPreferences(w.ui).colorScheme;
    PrTerminal* closed = nullptr;
    for (const TerminalTab& tab : app.tabs) {
        if (tab.window != &w)
            continue;
        PrTerminal* terminal = tab.terminal;
        // The terminals' programs see the color scheme that the window's theme follows.
        prTerminalSetColorScheme(terminal, scheme);
        PrLayoutNode node = prKitTab(w.kit, w.strip, {.id = idOf(terminal)});
        prKitTabLabel(w.kit, node, {.text = prTerminalTitle(terminal)});
        // A badge marks a tab whose program rang the bell or posted a notification that the user has not seen. A
        // notification takes precedence over a bell. The badge has its own key, so the close control keeps its place
        // among the tab's parts.
        PrTerminalAlertFlags alerts = prTerminalAlerts(terminal);
        if (alerts != 0) {
            bool notified = (alerts & PrTerminalAlertFlag_Notification) != 0;
            PrKitBadge badge{.key = prHashString("alert", 0), .text = notified ? "new" : "bell"};
            PrKitBadgeVariant variant = notified ? PrKitBadgeVariant_Accent : PrKitBadgeVariant_Warning;
            prKitBadge(w.kit, node, badge, {.variant = variant});
        }
        // A click on a tab gives its terminal focus. The arrow keys leave focus on the strip.
        if (prKitActivated(w.kit, node))
            prTerminalFocus(terminal);
        if (prKitActivated(w.kit, prKitTabClose(w.kit, node)))
            closed = terminal;
    }
    // The closed tab disappears in the next round, which lays out the strip without it.
    if (closed != nullptr) {
        closeTab(app, closed);
        prUiRequestRound(w.ui, PrUiRoundTiming_ThisFrame);
        return;
    }
    PrTerminal* shown = selectedOf(w);
    if (shown == nullptr)
        return;
    // The terminal fills what the tab strip leaves of the window.
    PrUiPalette palette = prKitUiPalette(&w.kit->theme.palette);
    prTerminalFrame(shown, w.ui, &palette, root, PrTerminalBackground_Parent);
    // A tab that does not show forgets the node of its paste's dialog, so that the dialog opens again when it shows.
    for (TerminalTab& tab : app.tabs) {
        if (tab.terminal == shown)
            confirmPaste(w, tab);
        else if (tab.window == &w)
            tab.pasteNode = kPrLayoutNodeNone;
    }
    PrVec2 cell = prTerminalCellExtent(shown);
    PrVec2 view{};
    bool measured = prUiExtent(w.ui, prTerminalNode(shown), PrUiAxisFlag_Both, &view);
    if (w.grid.x > 0 && w.grid.y > 0 && cell.x > 0 && cell.y > 0 && measured && w.appWindow != nullptr) {
        // The window is sized to fit the grid in whole cells from the screen's origin, and keeps the room that the
        // terminal's view leaves to the rest of the window, such as the tab strip.
        PrVec2 origin = prTerminalScreenOrigin(shown);
        float windowWidth = extent.x - view.x + origin.x + float(w.grid.x) * cell.x;
        float windowHeight = extent.y - view.y + origin.y + float(w.grid.y) * cell.y;
        prAppWindowSetExtent(w.appWindow, PrUVec2{uint32_t(prF32Ceil(windowWidth)), uint32_t(prF32Ceil(windowHeight))});
        w.grid = PrUVec2{};
    }

    // The window's title is the title of the terminal that shows.
    PrStringView title = prTerminalTitle(shown);
    if (w.appWindow != nullptr && title != PrStringView(w.title)) {
        w.title = title;
        prAppWindowSetTitle(w.appWindow, title);
    }
}

bool handleEvent(TerminalApp& app, const PrAppEvent& event) {
    if (event.kind == PrAppEventKind_Wake) {
        serviceTabs(app);
        return true;
    }
    if (event.kind != PrAppEventKind_Notification)
        return false;
    // A click on a notification brings its tab forward.
    if (TerminalTab* tab = tabWithId(app, event.tag)) {
        prKitTabsSelect(tab->window->tabs, event.tag);
        prTerminalFocus(tab->terminal);
        if (tab->window->appWindow != nullptr)
            prAppWindowFocus(tab->window->appWindow);
    }
    return true;
}

} // namespace terminal
