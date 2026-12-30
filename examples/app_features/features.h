// The model of app_features, its pages, and the parts that the pages share.
//
// Each page tries one area of lib/app by hand. The control window shows the page that the sidebar selects, beside a log
// of every event that reaches the application and its windows. The pages own nothing. They read and change the model,
// which main.cpp creates and routes the events to, and they open and close the example's windows through main.cpp
// (openWindow, closeWindow).

#pragma once

#include "pr/app.h"
#include "pr/array.h"
#include "pr/file.h"
#include "pr/kit.h"
#include "pr/kit_choice.h"
#include "pr/string.h"
#include "pr/ui.h"

PR_ASSUME_NONNULL_BEGIN

namespace features {

using namespace pr;

// The pages, in the order of the sidebar.
enum {
    Page_Lifecycle,
    Page_Timers,
    Page_Open,
    Page_Windows,
    Page_Taskbar,
    Page_Popups,
    Page_Backdrops,
    Page_Tabs,
    Page_Pointer,
    Page_Keys,
    Page_Gestures,
    Page_Clipboard,
    Page_Drags,
    Page_Files,
    Page_Menus,
    Page_StatusItems,
    Page_Shell,
    Page_Power,
    Page_Sensors,
    Page_Displays,
    Page_Count,
};
typedef uint8_t Page;

// What a hide that undoes itself hides.
enum {
    Hiding_None,
    Hiding_App,
    Hiding_Window,
};
typedef uint8_t Hiding;

// The tags of the application's timers. The program's own timers on the Timers page, the timer that asks for the user's
// attention once the user has had time to switch to another application, and the timer that undoes a hide.
constexpr uint64_t kTimerOnce = 1;
constexpr uint64_t kTimerRepeat = 2;
constexpr uint64_t kTimerAttention = 3;
constexpr uint64_t kTimerUnhide = 4;

// The tag of the global hotkey, Control-Option-Space, which toggles the overlay.
constexpr uint64_t kOverlayHotkey = 1;

// The payload kind of the tabs that move between the control window and the second window.
constexpr uint64_t kTabGroup = 0x6665617475726573ull;

// The tabs of a window's strip (PrKitTabs), which the model keeps.
struct KeptTabs {
    PrKitTabs* tabs = prKitTabsCreate();

    KeptTabs() = default;
    KeptTabs(const KeptTabs&) = delete;
    KeptTabs& operator=(const KeptTabs&) = delete;
    ~KeptTabs() { prKitTabsDestroy(tabs); }
};

struct Features;

// What a page sees of an open window: the platform window, the UI context and kit that its rounds build with, and the
// window's last frame.
struct Window {
    PrAppWindow* window = nullptr;
    PrUi* ui = nullptr;
    PrKit* kit = nullptr;
    PrAppFrame frame{};
};

// Describes a window for openWindow. `window` describes the platform window, whose handler main.cpp sets. `build`
// builds the window's content in each round under `content`, which fills the viewport inside the safe area and below
// the title bar. A window with Custom decoration shows its title in its own title bar. `event` receives each of the
// window's events before the UI context, and returns true to consume it. The user's request to close the window closes
// it unless `event` consumes the request. `closed` is called as the window closes, before its kit is destroyed.
struct WindowDesc {
    PrAppWindowDesc window{};
    void (*build)(Features& f, Window& window, PrLayoutNode content) = nullptr;
    bool (*PR_NULLABLE event)(Features& f, Window& window, const PrAppEvent& e) = nullptr;
    void (*PR_NULLABLE closed)(Features& f, Window& window) = nullptr;
};

// What opens and closes the example's windows, which main.cpp composes: each with its own UI context and kit, which
// render with the device that every window shares. `open` opens a window as `desc` describes into `*out`, and returns
// what prAppWindowCreate returns. `close` closes a window and its child windows after the current callback returns,
// because a round may still be building the window.
struct WindowHost {
    PrStatus (*open)(void* PR_NULLABLE context, const WindowDesc& desc, Window* PR_NULLABLE* PR_NONNULL out);
    void (*close)(void* PR_NULLABLE context, Window& window);
    void* PR_NULLABLE context;
};

// The model of every window.
struct Features {
    PrApp* app = nullptr;
    PrFileSystem* files = nullptr;
    WindowHost host{};
    Window* PR_NULLABLE control = nullptr;
    Window* PR_NULLABLE second = nullptr;
    Window* PR_NULLABLE backdrop = nullptr;
    Window* PR_NULLABLE overlay = nullptr;
    Window* PR_NULLABLE popup = nullptr;
    Window* PR_NULLABLE dialog = nullptr;
    Window* PR_NULLABLE borderless = nullptr;

    // The page that shows. A window too narrow for the pages' list, a page and the log side by side shows the list or
    // the page, and goes back from the page to the list.
    Page page = Page_Lifecycle;
    bool narrow = false;
    bool listing = true;            // in a narrow window, true to show the list

    // The events that reached the application and its windows, the latest last.
    Array<String> log;
    bool logMoves = false;          // true to log each pointer move, scroll, gesture and touch as well

    // Lifecycle and quitting. A quit that the program asks the user about is cancelled, and the user's answer stops the
    // run or not.
    bool accessory = false;
    bool confirmQuit = true;
    bool quitPending = false;
    bool quitSessionEnding = false;

    Hiding hiding = Hiding_None;    // what a hide that undoes itself hides, until its timer fires

    // Timers.
    uint32_t onceFired = 0;
    uint32_t repeatFired = 0;
    bool repeating = false;

    Array<String> launchArguments;  // the arguments that started this process, or the page's query on the web

    // The last request to open, and its arguments, files and URLs.
    uint32_t opens = 0;
    Array<String> openArguments;
    Array<String> openItems;

    // Windows.
    float opacity = 1;
    bool keepAbove = false;
    bool aspect = false;
    String title{"App Features"};

    // The taskbar or the Dock.
    String badge;
    PrAppProgressState progressState = PrAppProgressState_None;
    float progress = 0.5f;
    bool documentEdited = false;
    bool iconSet = false;

    // Popups: their placement against the button that opens them, and that button's bounds at the last layout.
    PrAppPopupPlacement popupPlacement{.side = PrAppPopupSide_Below, .adjust = PrAppPopupAdjustFlag_Flip};
    PrRect popupAnchor{};
    bool modal = true;
    String borderlessText;          // the text of the field in the window without decoration

    // The pointer over the control window: where it is, the movement of its last move, the sum of its movements, and
    // whether it is over the window.
    PrVec2 pointer{};
    PrVec2 movement{};
    PrVec2 travelled{};
    bool inside = false;
    bool trackScreen = false;       // true to follow the pointer anywhere on the screen, with a frame each refresh

    // Keys and text: the last key, and the text of each field, by PrAppTextInputKind.
    PrAppEvent lastKey{};
    String lastKeyText;
    String fields[PrAppTextInputKind_Count];

    // Gestures: the scale and the angle that the gestures add up to, the last swipe, the trackpad's touches, and the
    // fingers on the window.
    float scale = 1;
    float rotation = 0;
    PrVec2 swipe{};
    uint32_t smartMagnifies = 0;
    Array<PrAppTrackpadTouch> touches;
    Array<PrAppPointerEvent> fingers;

    // The tabs of the control window's strip and of the second window's, by id.
    KeptTabs controlTabs;
    KeptTabs secondTabs;
    uint64_t nextTab = 1;

    // The global hotkey, and the status of its last registration, if one was tried.
    bool hotkeyRegistered = false;
    bool hotkeyTried = false;
    PrStatus hotkeyStatus = PrStatus_Ok;

    // The overlay: whether the pointer passes through it, and the keys typed into it.
    bool passthrough = false;
    String typed;
    PrAppWindowBackdrop chosenBackdrop = PrAppWindowBackdrop_Blur;

    // The clipboard: how often it changed, and what its reads answered.
    uint32_t clipboardChanges = 0;
    String clipboardRead;

    // What the last drop into the window held, a line for its text and for each of its files, as its reads answer.
    Array<String> dropped;

    uint32_t promiseIndex = 0;      // the promise of a drag that the drop asked for

    // The last path that a dialog or a drop gave, which the file manager can reveal. A Save dialog's answer is written
    // to, and the temporary files that the Files page trashes are numbered.
    String lastPath;
    bool saving = false;
    uint32_t trashed = 0;

    // Menus: whether the application and this window show menu bars, the menu's checked item, and the last menu event.
    bool appMenuBar = false;
    bool windowMenuBar = false;
    bool toolbarShown = true;
    uint32_t menuOpenings = 0;
    String lastMenu;

    // The status item, and whether it has a menu.
    PrAppStatusItem* PR_NULLABLE statusItem = nullptr;
    bool statusMenu = false;
    uint32_t statusClicks = 0;

    // The shell.
    String url{"https://example.com/"};
    String shareText{"Shared from app_features"};

    // The device: what stays awake, the sensors that are on and their last readings, and the counts of the system's
    // notices.
    PrAppAwakeFlags awake = 0;
    uint32_t orientations = 0;      // the Sensors page's choice: any, the portraits, or the landscapes
    bool sensors[PrAppSensor_Count] = {};
    float readings[PrAppSensor_Count][4] = {};
    bool hapticHovered[PrAppHaptic_Error + 1] = {};    // the pointer was over each haptic's button, by PrAppHaptic
    uint32_t suspends = 0;
    uint32_t resumes = 0;
    uint32_t locks = 0;
};

// Returns the model that a callback's context points to.
Features& featuresOf(void* context);

// Opens a window through the model's host as `desc` describes into `*out`, and returns what prAppWindowCreate returns.
// On failure, `*out` is null and `closed` is not called.
PrStatus openWindow(Features& f, const WindowDesc& desc, Window* PR_NULLABLE* PR_NONNULL out);

// Closes the window through the model's host (WindowHost::close). Null does nothing.
void closeWindow(Features& f, Window* PR_NULLABLE window);

// The control window's platform window, or null once it is closed.
PrAppWindow* PR_NULLABLE controlOf(const Features& f);

// Adds a line to the log, and asks the control window for a frame that shows it.
void logLine(Features& f, PrStringView line);

// The name of a status that the pages and the log show, which is Ok for success.
PrStringView statusName(PrStatus status);

// Logs an event that reached `who`, the application or a window, by its kind and the details that the kind has.
void logEvent(Features& f, PrStringView who, const PrAppEvent& e);

// ---------------------------------------------------------------------------------------------------------------------
// Building blocks

// A panel with a caption, which holds one feature's controls.
PrLayoutNode section(PrKit* kit, PrLayoutNode parent, PrStringView title);

// A row of controls that wraps.
PrLayoutNode row(PrKit* kit, PrLayoutNode parent);

// Creates a button, and returns true if it was activated in the current round.
bool button(PrKit* kit, PrLayoutNode parent, PrStringView text, bool disabled = false);

// A line of monospace text, and a note in small muted text.
void line(PrKit* kit, PrLayoutNode parent, PrStringView text);
void note(PrKit* kit, PrLayoutNode parent, PrStringView text);

// Creates a segmented control of `count` labels with `*selected` selected, and returns true if the user selected
// another, which it writes to `*selected`.
bool segmented(PrKit* kit, PrLayoutNode parent, const PrStringView* labels, uint32_t count, uint32_t* selected);

// Creates a text field that edits `text`, of `kind`, and returns true if the user changed it.
bool textField(PrKit* kit, PrLayoutNode parent, PrUiKey key, String& text, PrStringView placeholder,
    PrAppTextInputKind kind = PrAppTextInputKind_Text);

// Returns the bounds of `node` at the last layout, in the window's logical pixels.
PrRect boundsOf(PrKit* kit, PrLayoutNode node);

// Returns an icon of `size` square pixels, straight-alpha sRGB Rgba8 in `pixels`: a colored disc with a lighter ring.
PrPixelView iconPixels(Array<uint8_t>& pixels, uint32_t size, PrColor color);

} // namespace features

PR_ASSUME_NONNULL_END
