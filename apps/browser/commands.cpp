// The browser's commands and key bindings (pr/command.h), which the chrome's buttons and menus, and the keyboard, run
// alike.

#include "apps/browser/commands.h"

#include "pr/app_keymap.h"
#include "pr/assert.h"
#include "pr/command.h"
#include "pr/count_of.h"
#include "pr/print.h"
#include "pr/string.h"

#include "apps/browser/address.h"
#include "apps/browser/tab.h"

#include <stdint.h>

namespace browser {

using namespace pr;

// A command of the table: what it does, its state if it has one, and the chords that bind it in the application's
// context, up to three, the first of which menus show.
struct CommandSpec {
    const char* id;
    const char* title;
    const char* category;
    void (*run)(Browser& b);
    PrCommandStateFlags (*PR_NULLABLE state)(const Browser& b) = nullptr;
    const char* PR_NULLABLE chords[3] = {};
    PrCommandFlags flags = 0;
};

namespace {

// The zoom factors that zooming in and out steps through.
constexpr float kZooms[] = {0.25f, 0.33f, 0.5f, 0.67f, 0.75f, 0.8f, 0.9f, 1, 1.1f, 1.25f, 1.5f, 1.75f, 2, 2.5f, 3, 4};

// Returns the zoom after `zoom` in the direction of `step`, or `zoom` if it is at the end of the range.
float zoomStep(float zoom, int step) {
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

PrCommandStateFlags disabledUnless(bool enabled) {
    return enabled ? 0 : PrCommandStateFlag_Disabled;
}

// Returns true if the active tab shows a document of the web, rather than the start page or one of the browser's own.
bool showsWebPage(const Tab* PR_NULLABLE tab) {
    return tab != nullptr && !addressIsBlank(tab->info.url) && !addressIsBrowserPage(tab->info.url);
}

// Asks where to save the active tab's document as a PDF, and prints it there, for archiving as PDF/A-4 if `archival`.
// The tab may close while the dialog is open.
void printActive(Browser& b, bool archival) {
    Tab* tab = browserActiveTab(b);
    String name = tab->info.title.isEmpty() ? String("page") : tab->info.title;
    name.append(".pdf");
    PrAppFileType pdf{.name = "PDF", .extensions = "pdf"};
    PrAppFileDialogDesc dialog{
        .kind = PrAppFileDialogKind_Save,
        .parent = b.window,
        .title = archival ? "Print for Archiving" : "Print",
        .name = name,
        .types = &pdf,
        .typeCount = 1,
    };
    struct Asked {
        Browser* browser;
        uint64_t tab;
        bool archival;
    };
    prAppFileDialog(b.app, &dialog, [](void* PR_NULLABLE context, PrStatus status, PrAppDataSource file) {
        Asked* asked = static_cast<Asked*>(context);
        Tab* printed = tabFromId(*asked->browser, asked->tab);
        if (status == PrStatus_Ok && file != kPrAppDataSourceNone && printed != nullptr)
            tabPrint(*asked->browser, *printed, file, asked->archival);
        delete asked;
    }, new Asked{&b, tabId(*tab), archival});
}

// Adds the active tab's page to the favorites, or removes it if it is one, and saves the favorites.
void toggleFavorite(Browser& b) {
    Tab* tab = browserActiveTab(b);
    uint32_t found = favoriteFind(b.favorites, tab->info.url);
    if (found != kFavoriteMissing)
        b.favorites.erase(found);
    else
        b.favorites.push(Favorite{tab->info.title, tab->info.url});
    if (!b.favoritesPath.isEmpty() && !favoritesSave(b.files, b.favoritesPath, b.favorites))
        printError("browser: cannot save the favorites to {}\n", b.favoritesPath);
}

// The index that selectTab takes for the last tab.
constexpr uint32_t kLastTab = UINT32_MAX;

// Makes the tab at `index` in the tab strip active, or the last tab for kLastTab, if there is such a tab.
void selectTab(Browser& b, uint32_t index) {
    if (Tab* tab = tabAt(b, index == kLastTab ? b.tabs.count() - 1 : index))
        tabActivate(b, *tab);
}

// Makes the tab `step` places after the active one in the tab strip active, wrapping around the ends.
void stepTab(Browser& b, int32_t step) {
    prKitTabsStep(b.tabStrip, step);
    tabsShowActive(b);
}

// Returns true if the active tab shows a PDF.
PrCommandStateFlags whenPdf(const Browser& b) {
    const Tab* tab = browserActiveTab(b);
    return disabledUnless(tab != nullptr && bool(tab->info.pdf));
}

PrCommandStateFlags whenOtherTabs(const Browser& b) {
    return disabledUnless(b.tabs.count() > 1);
}

PrCommandStateFlags whenZoomsIn(const Browser& b) {
    const Tab* tab = browserActiveTab(b);
    return disabledUnless(tab != nullptr && zoomStep(tab->zoom, 1) != tab->zoom);
}

PrCommandStateFlags whenZoomsOut(const Browser& b) {
    const Tab* tab = browserActiveTab(b);
    return disabledUnless(tab != nullptr && zoomStep(tab->zoom, -1) != tab->zoom);
}

// The chord that the platform's browsers bind to the history: Command-Y on Apple's platforms, where it is not redo, and
// Control-H elsewhere.
#if defined(__APPLE__)
constexpr const char* kHistoryChord = "Cmd Y";
#else
constexpr const char* kHistoryChord = "Ctrl H";
#endif

constexpr CommandSpec kSpecs[] = {
    // Tabs.
    {
        .id = kCommandNewTab,
        .title = "New Tab",
        .category = "Tabs",
        .run = [](Browser& b) {
            tabOpenNext(b, PrStringView{});
            b.chrome.focusAddress = true;
        },
        .chords = {"Cmd T"},
    },
    {
        .id = "tab.reopen",
        .title = "Reopen Closed Tab",
        .category = "Tabs",
        .run = [](Browser& b) {
            String url = move(b.closed.last());
            b.closed.pop();
            tabOpenNext(b, url);
        },
        .state = [](const Browser& b) { return disabledUnless(!b.closed.isEmpty()); },
        .chords = {"Cmd Shift T"},
    },
    {
        .id = "tab.close",
        .title = "Close Tab",
        .category = "Tabs",
        .run = [](Browser& b) {
            if (Tab* tab = browserActiveTab(b))
                tabClose(b, *tab);
        },
        .chords = {"Cmd W"},
    },
    {
        .id = "tab.next",
        .title = "Next Tab",
        .category = "Tabs",
        .run = [](Browser& b) { stepTab(b, 1); },
        .state = whenOtherTabs,
        .chords = {"Ctrl Tab"},
    },
    {
        .id = "tab.previous",
        .title = "Previous Tab",
        .category = "Tabs",
        .run = [](Browser& b) { stepTab(b, -1); },
        .state = whenOtherTabs,
        .chords = {"Ctrl Shift Tab"},
    },
    // The command modifier with a digit chooses a tab: 1 to 8 by position, and 9 the last tab.
    {
        .id = "tab.select1",
        .title = "Select Tab 1",
        .category = "Tabs",
        .run = [](Browser& b) { selectTab(b, 0); },
        .chords = {"Cmd 1"},
        .flags = PrCommandFlag_Hidden,
    },
    {
        .id = "tab.select2",
        .title = "Select Tab 2",
        .category = "Tabs",
        .run = [](Browser& b) { selectTab(b, 1); },
        .chords = {"Cmd 2"},
        .flags = PrCommandFlag_Hidden,
    },
    {
        .id = "tab.select3",
        .title = "Select Tab 3",
        .category = "Tabs",
        .run = [](Browser& b) { selectTab(b, 2); },
        .chords = {"Cmd 3"},
        .flags = PrCommandFlag_Hidden,
    },
    {
        .id = "tab.select4",
        .title = "Select Tab 4",
        .category = "Tabs",
        .run = [](Browser& b) { selectTab(b, 3); },
        .chords = {"Cmd 4"},
        .flags = PrCommandFlag_Hidden,
    },
    {
        .id = "tab.select5",
        .title = "Select Tab 5",
        .category = "Tabs",
        .run = [](Browser& b) { selectTab(b, 4); },
        .chords = {"Cmd 5"},
        .flags = PrCommandFlag_Hidden,
    },
    {
        .id = "tab.select6",
        .title = "Select Tab 6",
        .category = "Tabs",
        .run = [](Browser& b) { selectTab(b, 5); },
        .chords = {"Cmd 6"},
        .flags = PrCommandFlag_Hidden,
    },
    {
        .id = "tab.select7",
        .title = "Select Tab 7",
        .category = "Tabs",
        .run = [](Browser& b) { selectTab(b, 6); },
        .chords = {"Cmd 7"},
        .flags = PrCommandFlag_Hidden,
    },
    {
        .id = "tab.select8",
        .title = "Select Tab 8",
        .category = "Tabs",
        .run = [](Browser& b) { selectTab(b, 7); },
        .chords = {"Cmd 8"},
        .flags = PrCommandFlag_Hidden,
    },
    {
        .id = "tab.selectLast",
        .title = "Select Last Tab",
        .category = "Tabs",
        .run = [](Browser& b) { selectTab(b, kLastTab); },
        .chords = {"Cmd 9"},
        .flags = PrCommandFlag_Hidden,
    },

    // The page. Back and forward also take Alt with an arrow, and Super with an arrow, which a text field of the chrome
    // keeps for its caret.
    {
        .id = "address.focus",
        .title = "Go to Address Bar",
        .category = "Page",
        .run = [](Browser& b) { b.chrome.focusAddress = true; },
        .chords = {"Cmd L"},
    },
    {
        .id = kCommandBack,
        .title = "Back",
        .category = "Page",
        .run = [](Browser& b) { tabTraverse(*browserActiveTab(b), -1); },
        .state = [](const Browser& b) {
            const Tab* tab = browserActiveTab(b);
            return disabledUnless(tab != nullptr && tab->info.canGoBack);
        },
        .chords = {"Cmd [", "Alt Left", "Super Left"},
    },
    {
        .id = kCommandForward,
        .title = "Forward",
        .category = "Page",
        .run = [](Browser& b) { tabTraverse(*browserActiveTab(b), 1); },
        .state = [](const Browser& b) {
            const Tab* tab = browserActiveTab(b);
            return disabledUnless(tab != nullptr && tab->info.canGoForward);
        },
        .chords = {"Cmd ]", "Alt Right", "Super Right"},
    },
    {
        .id = kCommandReload,
        .title = "Reload",
        .category = "Page",
        .run = [](Browser& b) { tabTraverse(*browserActiveTab(b), 0); },
        .state = [](const Browser& b) {
            const Tab* tab = browserActiveTab(b);
            return disabledUnless(tab != nullptr && !addressIsBlank(tab->info.url));
        },
        .chords = {"Cmd R", "F5"},
    },
    {
        .id = kCommandPrint,
        .title = "Print\xe2\x80\xa6",
        .category = "Page",
        .run = [](Browser& b) { printActive(b, false); },
        .state = [](const Browser& b) { return disabledUnless(showsWebPage(browserActiveTab(b))); },
        .chords = {"Cmd P"},
    },
    {
        .id = kCommandPrintArchival,
        .title = "Print for Archiving\xe2\x80\xa6",
        .category = "Page",
        .run = [](Browser& b) { printActive(b, true); },
        .state = [](const Browser& b) { return disabledUnless(showsWebPage(browserActiveTab(b))); },
    },

    // Favorites.
    {
        .id = kCommandToggleFavorite,
        .title = "Favorite This Page",
        .category = "Favorites",
        .run = toggleFavorite,
        .state = [](const Browser& b) -> PrCommandStateFlags {
            const Tab* tab = browserActiveTab(b);
            if (!showsWebPage(tab))
                return PrCommandStateFlag_Disabled;
            bool favorite = favoriteFind(b.favorites, tab->info.url) != kFavoriteMissing;
            return favorite ? PrCommandStateFlag_Checked : 0;
        },
        .chords = {"Cmd D"},
        .flags = PrCommandFlag_Checkable,
    },
    {
        .id = "favorites.toggleBar",
        .title = "Show Favorites Bar",
        .category = "Favorites",
        .run = [](Browser& b) { b.chrome.favoritesBar = !b.chrome.favoritesBar; },
        .state = [](const Browser& b) {
            return PrCommandStateFlags(b.chrome.favoritesBar ? PrCommandStateFlag_Checked : 0);
        },
        .chords = {"Cmd Shift B"},
        .flags = PrCommandFlag_Checkable,
    },

    // History.
    {
        .id = kCommandShowHistory,
        .title = "History",
        .category = "History",
        .run = tabsShowHistory,
        .chords = {kHistoryChord},
    },
    {
        .id = kCommandDeleteBrowsingData,
        .title = "Delete Browsing Data\xe2\x80\xa6",
        .category = "History",
        .run = [](Browser& b) {
            tabsShowHistory(b);
            b.chrome.openDelete = true;
        },
        .chords = {"Cmd Shift Backspace", "Cmd Shift Delete"},
    },

    // The view.
    {
        .id = "view.zoomIn",
        .title = "Zoom In",
        .category = "View",
        .run = [](Browser& b) { browserActiveTab(b)->zoom = zoomStep(browserActiveTab(b)->zoom, 1); },
        .state = whenZoomsIn,
        .chords = {"Cmd =", "Cmd Shift =", "Cmd Shift +"},
    },
    {
        .id = "view.zoomOut",
        .title = "Zoom Out",
        .category = "View",
        .run = [](Browser& b) { browserActiveTab(b)->zoom = zoomStep(browserActiveTab(b)->zoom, -1); },
        .state = whenZoomsOut,
        .chords = {"Cmd -"},
    },
    {
        .id = kCommandZoomReset,
        .title = "Actual Size",
        .category = "View",
        .run = [](Browser& b) { browserActiveTab(b)->zoom = 1; },
        .state = [](const Browser& b) {
            const Tab* tab = browserActiveTab(b);
            return disabledUnless(tab != nullptr && tab->zoom != 1);
        },
        .chords = {"Cmd 0"},
    },
    {
        .id = kCommandToggleStatistics,
        .title = "Show Statistics",
        .category = "View",
        .run = [](Browser& b) { b.chrome.statistics = !b.chrome.statistics; },
        .state = [](const Browser& b) {
            return PrCommandStateFlags(b.chrome.statistics ? PrCommandStateFlag_Checked : 0);
        },
        .chords = {"Cmd Alt S"},
        .flags = PrCommandFlag_Checkable,
    },

    // A PDF that the active tab shows.
    {
        .id = kCommandToggleSidebar,
        .title = "Show Sidebar",
        .category = "PDF",
        .run = [](Browser& b) { b.chrome.pdfSidebar = !b.chrome.pdfSidebar; },
        .state = [](const Browser& b) {
            return PrCommandStateFlags(whenPdf(b) | (b.chrome.pdfSidebar ? PrCommandStateFlag_Checked : 0));
        },
        .chords = {"Cmd Alt 1", "F4"},
        .flags = PrCommandFlag_Checkable,
    },
    {
        .id = kCommandGoToPage,
        .title = "Go to Page\xe2\x80\xa6",
        .category = "PDF",
        .run = [](Browser& b) { b.chrome.focusPage = true; },
        .state = whenPdf,
        .chords = {"Cmd Alt G"},
    },
};

PrCommandIndex indexOf(const Browser& b, PrStringView id) {
    PrCommandIndex index = prCommandRegistryFind(b.commands, id);
    PR_ASSERT(index != kPrCommandMissing);
    return index;
}

} // namespace

void commandsCreate(Browser& b) {
    b.keymap = prAppKeymapCreate();
    b.commandContexts.resize(countOf(kSpecs));
    for (uint32_t i = 0; i < countOf(kSpecs); ++i) {
        const CommandSpec& spec = kSpecs[i];
        b.commandContexts[i] = CommandContext{&b, &spec};
        PrCommandDesc desc{
            .id = spec.id,
            .title = spec.title,
            .category = spec.category,
            .flags = spec.flags,
            .run = [](void* PR_NULLABLE context, PrCommandCall*) {
                CommandContext& c = *static_cast<CommandContext*>(context);
                c.spec->run(*c.browser);
                browserWantFrame(*c.browser, frameCauseBit(FrameCause_Chrome));
            },
            .context = &b.commandContexts[i],
        };
        if (spec.state != nullptr) {
            desc.state = [](void* PR_NULLABLE context) {
                const CommandContext& c = *static_cast<const CommandContext*>(context);
                return c.spec->state(*c.browser);
            };
        }
        prCommandRegistryAdd(b.commands, &desc);
        for (const char* chord : spec.chords) {
            if (chord == nullptr)
                break;
            prAppKeymapBind(b.keymap, chord, spec.id, "", PrAppKeyBindingKind_Normal);
        }
    }
}

void commandsDestroy(Browser& b) {
    prAppKeymapDestroy(b.keymap);
    for (const CommandSpec& spec : kSpecs)
        prCommandRegistryRemove(b.commands, spec.id);
    b.keymap = nullptr;
    b.commandContexts.clear();
}

void commandRun(Browser& b, PrStringView id) {
    prCommandRegistryRunDirect(b.commands, id);
}

PrStringView commandTitle(const Browser& b, PrStringView id) {
    return prCommandRegistryCommand(b.commands, indexOf(b, id)).title;
}

String commandShortcut(const Browser& b, PrStringView id) {
    PrAppChord chord{};
    if (!prAppKeymapChord(b.keymap, id, &chord))
        return String();
    return String::adopt(prAppChordText(chord));
}

bool commandsRunChord(Browser& b, const PrAppEvent& event) {
    PrAppModifierFlags modifiers = PrAppModifierFlags(event.modifiers & ~PrAppModifierFlag_CapsLock);
    PrStringView id = prAppKeymapCommand(b.keymap, PrAppChord{event.keyboard.key, modifiers}, "");
    if (id.data == nullptr)
        return false;
    commandRun(b, id);
    return true;
}

} // namespace browser
