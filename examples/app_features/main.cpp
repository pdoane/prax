// The application features: every feature of lib/app (pr/app.h) in windows of the platform, to try by hand.
//
// The control window has a sidebar of pages, grouped by area, the page that the sidebar selects, and a log of the
// events that reach the application and its windows. The model is Features, and the pages are in the pages_*.cpp files.
//
// main() runs the platform's application with the Desktop window model. Its callbacks compose the example: the fonts,
// the shaper, the GPU device, renderer and display shader that every window shares, a texture cache for SVG and bitmap
// glyphs such as emoji, and the windows that the pages open (WindowHost). Each window has its own layout tree,
// compositor, UI context, kit and presenter, and shows its menus and popups in separate platform windows.

#include "pr/app.h"
#include "pr/app_host.h"
#include "pr/app_select.h"
#include "pr/command.h"
#include "pr/compress_select.h"
#include "pr/construct.h"
#include "pr/count_of.h"
#include "pr/draw_display.h"
#include "pr/draw_glyph.h"
#include "pr/draw_list.h"
#include "pr/draw_renderer.h"
#include "pr/draw_select.h"
#include "pr/file.h"
#include "pr/file_select.h"
#include "pr/font_bundle.h"
#include "pr/font_select.h"
#include "pr/font_set.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/image_select.h"
#include "pr/integer.h"
#include "pr/kit_box.h"
#include "pr/kit_button.h"
#include "pr/kit_choice.h"
#include "pr/kit_panel.h"
#include "pr/kit_text.h"
#include "pr/kit_theme.h"
#include "pr/kit_window.h"
#include "pr/layout_compositor.h"
#include "pr/layout_tree.h"
#include "pr/net_select.h"
#include "pr/print.h"
#include "pr/resource_select.h"
#include "pr/svg_glyph.h"
#include "pr/task_select.h"
#include "pr/text.h"
#include "pr/text_select.h"
#include "pr/texture_cache.h"
#include "pr/ui.h"

#include "examples/app_features/features.h"
#include "examples/app_features/pages_application.h"
#include "examples/app_features/pages_data.h"
#include "examples/app_features/pages_device.h"
#include "examples/app_features/pages_input.h"
#include "examples/app_features/pages_menus.h"
#include "examples/app_features/pages_window.h"

namespace {

using namespace features;
using namespace pr;

// The width of the sidebar and of the log, in px. A window narrower than kNarrowWidth shows one of the list and the
// page, with the log under the page, kLogHeight high.
constexpr float kSidebarWidth = 220;
constexpr float kLogWidth = 440;
constexpr float kNarrowWidth = 900;
constexpr float kLogHeight = 200;

// An entry of the sidebar: its group, which heads the first entry of the group, its label, its page, and what builds
// the page.
struct SidebarEntry {
    const char* group;
    const char* label;
    Page page;
    void (*build)(Features& f, Window& window, PrLayoutNode parent);
};

// The pages, without those of features that the web lacks.
constexpr SidebarEntry kSidebar[] = {
#if !defined(__EMSCRIPTEN__)
    {"APPLICATION", "Lifecycle and quitting", Page_Lifecycle, pageLifecycle},
#endif
    {"APPLICATION", "Timers", Page_Timers, pageTimers},
    {"APPLICATION", "Open and single instance", Page_Open, pageOpen},
    {"WINDOWS", "Windows", Page_Windows, pageWindows},
    {"WINDOWS", "Dock and taskbar", Page_Taskbar, pageTaskbar},
    {"WINDOWS", "Popups and dialogs", Page_Popups, pagePopups},
    {"WINDOWS", "Backdrops and overlays", Page_Backdrops, pageBackdrops},
    {"WINDOWS", "Tabs between windows", Page_Tabs, pageTabs},
    {"INPUT", "Pointer and cursors", Page_Pointer, pagePointer},
    {"INPUT", "Keys and text", Page_Keys, pageKeys},
    {"INPUT", "Gestures and trackpad", Page_Gestures, pageGestures},
    {"DATA", "Clipboard", Page_Clipboard, pageClipboard},
    {"DATA", "Drag and drop", Page_Drags, pageDrags},
    {"DATA", "Files", Page_Files, pageFiles},
#if !defined(__EMSCRIPTEN__)
    {"MENUS", "Menus", Page_Menus, pageMenus},
    {"MENUS", "Status items", Page_StatusItems, pageStatusItems},
#endif
    {"SHELL", "Notifications and sharing", Page_Shell, pageShell},
    {"DEVICE", "Power and sleep", Page_Power, pagePower},
    {"DEVICE", "Sensors and haptics", Page_Sensors, pageSensors},
    {"DEVICE", "Displays and preferences", Page_Displays, pageDisplays},
};

void buildSidebar(Features& f, PrKit* kit, PrLayoutNode parent) {
    PrKitPlace place{.flex = PrKitFlex_Fill};
    if (!f.narrow)
        place = {.width = prKitPx(kSidebarWidth), .flex = PrKitFlex_Fixed};
    PrLayoutNode side = prKitPanel(kit, parent, {}, PrKitPanelStyle{
        .box = {.overflow = PrKitOverflow_ScrollY, .padding = {kPrKitSpace3, 0, kPrKitSpace4, 0}, .place = place},
        .background = PrKitBackground_App,
        .rules = PrKitRuleFlag_Right,
    });
    PrStringView group{};
    for (const SidebarEntry& entry : kSidebar) {
        if (group != entry.group) {
            group = entry.group;
            PrLayoutNode heading = prKitBox(kit, side, {}, PrKitBoxStyle{
                .padding = {kPrKitSpace5, kPrKitSpace4, kPrKitSpace2, kPrKitSpace4},
                .place = {.flex = PrKitFlex_Fixed},
            });
            prKitLabel(kit, heading, {.text = entry.group}, {.role = PrKitTextRole_Caption, .tone = PrKitTone_Faint});
        }
        bool active = !f.narrow && f.page == entry.page;
        PrLayoutNode item = prKitSelectable(kit, side, {.selected = active}, PrKitBoxStyle{
            .direction = PrKitDirection_Row,
            .align = PrKitAlign_Center,
            .padding = prKitEdgesXY(0, kPrKitSpace4),
            .place = {.height = prKitPx(kPrKitHeightSm), .flex = PrKitFlex_Fixed},
        });
        prKitLabel(kit, item, {.text = entry.label}, {
            .tone = PrKitTone(active ? PrKitTone_Primary : PrKitTone_Secondary),
            .wrap = PrKitWrap_Clip,
        });
        if (prKitActivated(kit, item)) {
            f.page = entry.page;
            f.listing = false;
        }
    }
}

void buildLog(Features& f, PrKit* kit, PrLayoutNode parent) {
    PrKitPlace place{.width = prKitPx(kLogWidth), .flex = PrKitFlex_Fixed};
    if (f.narrow)
        place = {.height = prKitPx(kLogHeight), .flex = PrKitFlex_Fixed};
    PrLayoutNode panel = prKitPanel(kit, parent, {}, PrKitPanelStyle{
        .box = {.gap = kPrKitSpace3, .padding = prKitEdgesAll(kPrKitSpace4), .place = place},
        .background = PrKitBackground_Panel,
        .rules = PrKitRuleFlags(f.narrow ? PrKitRuleFlag_Top : PrKitRuleFlag_Left),
    });
    PrLayoutNode header = row(kit, panel);
    prKitLabel(kit, header, {.text = "EVENTS"}, {.role = PrKitTextRole_Caption, .tone = PrKitTone_Muted});
    if (button(kit, header, "Clear"))
        f.log.clear();
    prKitToggle(kit, header, {.value = &f.logMoves, .label = "Moves"}, {});
    PrLayoutNode lines = prKitBox(kit, panel, {}, PrKitBoxStyle{
        .overflow = PrKitOverflow_ScrollY,
        .place = {.flex = PrKitFlex_Fill},
    });
    // The latest line is at the top, so that it shows without scrolling.
    for (uint32_t i = f.log.count(); i-- > 0;)
        prKitLabel(kit, lines, {.text = f.log[i]}, {
            .role = PrKitTextRole_Mono,
            .tone = PrKitTone_Secondary,
            .wrap = PrKitWrap_Wrap,
        });
}

// The largest width or height that --extent accepts, in px.
constexpr uint64_t kExtentMax = 16384;

// Returns the extent that the arguments give after --extent, as 1024x768, or `fallback` if they give none, or give
// another form or a side of zero or past kExtentMax.
PrUVec2 extentArgument(const Array<String>& arguments, PrUVec2 fallback) {
    for (uint32_t i = 0; i + 1 < arguments.count(); ++i) {
        if (arguments[i] != "--extent")
            continue;
        PrStringView text = arguments[i + 1];
        uint64_t width = 0;
        uint64_t height = 0;
        size_t digits = prU64ParsePrefix(text.data, text.size, &width, 10);
        if (digits == 0 || digits + 1 >= text.size || text.data[digits] != 'x')
            return fallback;
        PrStringView rest{text.data + digits + 1, text.size - digits - 1};
        if (!prU64Parse(rest.data, rest.size, &height, 10))
            return fallback;
        bool valid = width != 0 && height != 0 && width <= kExtentMax && height <= kExtentMax;
        return valid ? PrUVec2{uint32_t(width), uint32_t(height)} : fallback;
    }
    return fallback;
}

void buildControl(Features& f, Window& window, PrLayoutNode content) {
    PrKit* kit = window.kit;
    f.narrow = window.frame.extent.x < kNarrowWidth;
    PrLayoutNode columns = prKitBox(kit, content, {}, PrKitBoxStyle{
        .direction = PrKitDirection(f.narrow ? PrKitDirection_Column : PrKitDirection_Row),
        .place = {.flex = PrKitFlex_Fill},
    });
    // A narrow window goes back from a page to the list, and from there the system leaves the application.
    if (f.narrow && !f.listing && prUiKeyPressed(window.ui, content, PrAppKey_GoBack, 0))
        f.listing = true;
    if (!f.narrow || f.listing)
        buildSidebar(f, kit, columns);
    if (f.narrow && f.listing)
        return;
    PrLayoutNode page = prKitBox(kit, columns, {}, PrKitBoxStyle{
        .overflow = PrKitOverflow_ScrollY,
        .gap = kPrKitSpace4,
        .padding = prKitEdgesAll(kPrKitSpace4),
        .place = {.flex = PrKitFlex_Fill},
    });
    if (f.narrow && button(kit, row(kit, page), "Pages"))
        f.listing = true;
    for (const SidebarEntry& entry : kSidebar) {
        if (entry.page == f.page)
            entry.build(f, window, page);
    }
    buildLog(f, kit, columns);
}

// Logs the control window's events, and gives them to the areas that take them.
bool controlEvent(Features& f, Window& window, const PrAppEvent& e) {
    bool noisy = e.kind == PrAppEventKind_PointerMove || e.kind == PrAppEventKind_DragOver ||
        e.kind == PrAppEventKind_Scroll || e.kind == PrAppEventKind_Gesture || e.kind == PrAppEventKind_TrackpadTouches;
    if (!noisy || f.logMoves)
        logEvent(f, "control", e);
    bool consumed = inputWindowEvent(f, window, e);
    consumed = menusWindowEvent(f, e) || consumed;
    consumed = dataWindowEvent(f, e) || consumed;
    return consumed;
}

// ---------------------------------------------------------------------------------------------------------------------
// Composition

// The GPU objects that every window shares: the device, its renderer and the display shader. They are created once the
// device is ready. If the device is lost, they are destroyed with every window's presenter and created again on a new
// device. The texture cache realizes textures on the device while the device exists.
struct Gpu {
    PrGpuDevice* PR_NULLABLE device = nullptr;
    PrDrawRenderer* PR_NULLABLE renderer = nullptr;
    PrDrawDisplay* PR_NULLABLE display = nullptr;
};

struct Example;

// A window that main.cpp composed: what the pages see of it (Window), the page's callbacks, the parent window, and the
// objects it renders with. `chrome` holds the title bar that the last frame reported, for prKitWindow. A transparent
// window's swap chain presents alpha. `framed` is true if the window began a frame since the texture cache's last trim.
// reapWindows destroys a window marked `closing` after the callback that closed it returns.
struct Composed final : Window {
    Example* example = nullptr;
    void (*build)(Features& f, Window& window, PrLayoutNode content) = nullptr;
    bool (*PR_NULLABLE event)(Features& f, Window& window, const PrAppEvent& e) = nullptr;
    void (*PR_NULLABLE closed)(Features& f, Window& window) = nullptr;
    PrAppWindow* PR_NULLABLE parent = nullptr;
    PrLayoutTree* tree = nullptr;
    PrLayoutCompositor* compositor = nullptr;
    PrDrawList* list = nullptr;
    PrGpuSwapChain* PR_NULLABLE swapChain = nullptr;
    PrDrawPresenter* PR_NULLABLE presenter = nullptr;
    PrKitWindow chrome{};
    PrAppWindowDecoration decoration = PrAppWindowDecoration_System;
    bool transparent = false;
    bool framed = false;
    bool closing = false;
};

// The model and the objects its windows share. `windows` lists the open windows in the order they opened. `pool`
// creates the GPU device, so that the windows show before the device is ready.
struct Example {
    Features features;
    PrApp* app = nullptr;
    PrCommandRegistry* commands = nullptr;
    PrNet* PR_NULLABLE net = nullptr;           // only while automation is asked for
    PrAppHost* host = nullptr;
    PrFileSystem* PR_NULLABLE files = nullptr;
    PrClock* PR_NULLABLE clock = nullptr;
    PrResources* PR_NULLABLE resources = nullptr;
    PrTaskPool* PR_NULLABLE pool = nullptr;
    PrCompressCodecSet* PR_NULLABLE compress = nullptr;
    PrImageCodecSet* PR_NULLABLE images = nullptr;
    PrFontSet* fonts = nullptr;
    PrFontSystem* PR_NULLABLE system = nullptr;
    PrTextShaper* shaper = nullptr;
    PrTextureCache* textures = nullptr;
    PrDrawGlyphDecoder* glyphs = nullptr;
    Array<Composed*> windows;
    Gpu gpu;
    bool stopping = false;
};

Example& exampleOf(void* context) {
    return *static_cast<Example*>(context);
}

Composed& composedOf(void* context) {
    return *static_cast<Composed*>(context);
}

// Prints `message` and stops the application with a failure.
void fail(Example& x, PrStringView message) {
    printError("app_features: {}\n", message);
    prAppExit(x.app, 1);
}

// Detaches the texture cache from the device, destroys every window's swap chain and presenter and those of its
// portals' windows, then destroys the renderer, the display shader and the device.
void closeGpu(Example& x) {
    prTextureCacheSetDevice(x.textures, nullptr);
    for (Composed* w : x.windows) {
        prUiSetRenderer(w->ui, nullptr, nullptr);
        prGpuSwapChainDestroy(w->swapChain);
        prDrawPresenterDestroy(w->presenter);
        w->swapChain = nullptr;
        w->presenter = nullptr;
    }
    prDrawDisplayDestroy(x.gpu.display);
    prDrawRendererDestroy(x.gpu.renderer);
    prGpuDeviceDestroy(x.gpu.device);
    x.gpu = Gpu{};
}

// Returns true if the windows can render. Creates the device on the pool if there is none, or replaces a lost one. Once
// the device is ready, creates the renderer and the display shader, and attaches the texture cache. The device's ready
// callback wakes the application, whose Wake event requests a frame of every window. A device that fails before a
// window rendered with it stops the application.
bool openGpu(Example& x) {
    Gpu& gpu = x.gpu;
    if (gpu.device != nullptr && prGpuDeviceIsReady(gpu.device) && prGpuDeviceIsLost(gpu.device)) {
        if (gpu.renderer == nullptr) {
            fail(x, "no GPU device to render with");
            return false;
        }
        closeGpu(x);
    }
    if (gpu.device == nullptr) {
        PrGpuDeviceOptions options = prGpuDeviceOptionsDefault();
        options.pool = x.pool;
        options.ready = [](void* PR_NULLABLE context, PrGpuDevice*) { prAppWake(static_cast<PrApp*>(context)); };
        options.readyContext = x.app;
        gpu.device = prGpuDeviceCreate(PrGpuBackend_Default, &options);
        if (gpu.device == nullptr) {
            fail(x, "no GPU device to render with");
            return false;
        }
    }
    if (!prGpuDeviceIsReady(gpu.device) || prGpuDeviceIsLost(gpu.device))
        return false;
    if (gpu.renderer == nullptr) {
        PrDrawRendererOptions options = prDrawRendererOptionsDefault();
        options.glyphDecoder = x.glyphs;
        if (prDrawRendererCreate(PrDrawRendererBackend_Default, gpu.device, &options, &gpu.renderer) != PrStatus_Ok) {
            fail(x, "the GPU device has no renderer");
            return false;
        }
        gpu.display = prDrawDisplayCreate(gpu.device);
        prTextureCacheSetDevice(x.textures, gpu.device);
    }
    return true;
}

// Returns true if `w` can render. Creates the device, and the window's presenter on it, if they do not exist yet, makes
// the swap chain present to the window's surface, and gives the window's UI context the renderer that its portals'
// windows present with. A transparent window's swap chain presents alpha.
bool openPresenter(Example& x, Composed& w) {
    if (!openGpu(x))
        return false;
    if (w.presenter == nullptr)
        w.presenter = prDrawPresenterCreate(x.gpu.renderer, x.gpu.display);
    PrGpuSwapChainDesc desc{
        .intent = PrGpuSwapChainIntent_Sdr,
        .flags = PrGpuSwapChainFlags(w.transparent ? PrGpuSwapChainFlag_Transparent : 0),
    };
    PrStatus status = prGpuSwapChainEnsure(x.gpu.device, prAppWindowSurface(w.window), &desc, &w.swapChain);
    if (status == PrStatus_NotSupported)
        fail(x, "the GPU device cannot render to the window");
    if (status != PrStatus_Ok)
        return false;
    prUiSetRenderer(w.ui, x.gpu.renderer, x.gpu.display);
    return true;
}

// Marks `window` and its child windows for closing (WindowHost::close). reapWindows destroys them after the current
// callback returns.
void closeComposed(void* PR_NULLABLE context, Window& window) {
    Example& x = exampleOf(context);
    Composed& closing = static_cast<Composed&>(window);
    if (closing.closing)
        return;
    closing.closing = true;
    for (Composed* w : x.windows) {
        if (w->parent == closing.window)
            closeComposed(context, *w);
    }
}

// Destroys the windows marked `closing`, the latest first, so that a child window goes before its parent. For each
// window, calls the page's `closed`, then destroys the UI objects, which close the portal windows, the presenter and
// the platform window.
void reapWindows(Example& x) {
    for (uint32_t i = x.windows.count(); i-- > 0;) {
        Composed* w = x.windows[i];
        if (!w->closing)
            continue;
        if (w->closed != nullptr)
            w->closed(x.features, *w);
        x.windows.erase(i);
        prKitDestroy(w->kit);
        prUiDestroy(w->ui);
        prGpuSwapChainDestroy(w->swapChain);
        prDrawPresenterDestroy(w->presenter);
        prAppWindowDestroy(w->window);
        prDrawListRelease(w->list);
        prLayoutCompositorDestroy(w->compositor);
        prLayoutTreeDestroy(w->tree);
        destroy(w);
        // A `closed` callback may close a window that this pass has already passed, so the pass starts over.
        i = x.windows.count();
    }
}

// Sets the texture cache's time. If this window has already begun a frame since the last trim, trims the cache and
// starts a new period for every window. If the trim cancelled a realization that was waiting, a window that has not
// drawn since the last trim may have asked for it, and is asked for a frame.
void beginWindowFrame(Example& x, Composed& w, PrClockTime time) {
    prTextureCacheSetTime(x.textures, time);
    if (w.framed) {
        bool anyCancelled = prTextureCacheTrim(x.textures);
        for (Composed* other : x.windows) {
            if (anyCancelled && !other->framed && !other->closing)
                prAppWindowRequestFrame(other->window);
            other->framed = false;
        }
    }
    w.framed = true;
}

// Declares a round: the window's root, with its title in its own title bar, and the page's content.
void build(void* context, PrUi*, const PrUiRound*) {
    Composed& w = composedOf(context);
    PrKitWindowParts parts = prKitWindow(w.kit, w.chrome);
    if (w.decoration == PrAppWindowDecoration_Custom)
        prKitLabel(w.kit, parts.titleBar, {.text = prAppWindowTitle(w.window)}, {.role = PrKitTextRole_Strong});
    w.build(w.example->features, w, parts.content);
}

// Runs the UI's rounds, records the compositor's frame at the display's pixel ratio, and renders it into the window
// cleared to the scene's canvas color. Then destroys the windows that the frame closed.
PrAppOutput frame(void* context, PrAppWindow* window, const PrAppFrame* f) {
    Composed& w = composedOf(context);
    Example& x = *w.example;
    // Until its device is ready, the window shows nothing of the application.
    if (w.closing || !openPresenter(x, w))
        return PrAppOutput{.settling = true};
    // Waits for the swap chain before building the frame, so that the frame reflects the latest input.
    prGpuSwapChainWait(w.swapChain);
    beginWindowFrame(x, w, f->time);
    w.frame = *f;
    prKitSetStudioPalette(w.kit, f->preferences.colorScheme);
    w.chrome = prKitWindowFromAppFrame(f, window, w.decoration);
    PrUiFrameDesc desc = prUiFrameDescFromAppFrame(f);
    prUiFrame(w.ui, &desc, build, &w);
    float ratio = f->display.pixelRatio;
    prDrawListClear(w.list);
    PrColor16 canvas = prLayoutCompositorPlay(w.compositor, 0, prAffine2Scale(PrVec2{ratio, ratio}), w.list);
    PrDrawPresentDesc present{
        .list = w.list,
        .extent = prAppFrameTargetExtent(f),
        .clear = canvas,
        .display = f->display.color,
    };
    prDrawPresenterPresent(w.presenter, w.swapChain, &present);
    PrAppOutput output = prUiOutput(w.ui);
    // An animated image changes at a known time, so the window requests a frame for then.
    output.frameTime = prClockTimeEarliest(output.frameTime, prTextureCacheNextFrame(x.textures));
    reapWindows(x);
    return output;
}

bool open(void*, PrAppWindow* window, const PrAppFrame*) {
    prAppWindowRequestFrame(window);
    return true;
}

// Passes the event to the page, and then to the window's UI context unless the page took it. The user's request to
// close the window closes it unless the page took the request.
void event(void* context, PrAppWindow* window, const PrAppEvent* e) {
    Composed& w = composedOf(context);
    Example& x = *w.example;
    if (w.closing)
        return;
    bool taken = w.event != nullptr && w.event(x.features, w, *e);
    if (!taken && e->kind == PrAppEventKind_CloseRequested)
        closeComposed(&x, w);
    else if (!taken)
        prUiPushEvent(w.ui, kPrUiViewportMain, e);
    if (!w.closing)
        prAppWindowRequestFrame(window);
    reapWindows(x);
}

// Captures a window's next frame through its presenter, or answers with no pixels before it has one.
void capture(void* context, PrAppCapturedFn captured, void* capturedContext) {
    Composed& w = composedOf(context);
    if (w.presenter != nullptr)
        prDrawPresenterRequestCapture(w.presenter, captured, capturedContext);
    else
        captured(capturedContext, PrPixelView{});
}

// Opens a window as `desc` describes (WindowHost::open), with its own layout tree, compositor, UI context and kit, and
// captured through its presenter. The context shows its portals in separate windows. A window with a backdrop is made
// transparent, so that the backdrop shows through.
PrStatus openComposed(void* PR_NULLABLE context, const WindowDesc& desc, Window* PR_NULLABLE* PR_NONNULL out) {
    Example& x = exampleOf(context);
    *out = nullptr;
    Composed* w = create<Composed>();
    w->example = &x;
    w->build = desc.build;
    w->event = desc.event;
    w->closed = desc.closed;
    w->parent = desc.window.parent;
    w->decoration = desc.window.decoration;
    w->transparent = desc.window.transparent || desc.window.backdrop != PrAppWindowBackdrop_Opaque;
    PrLayoutTreeDesc treeDesc{.shaper = x.shaper};
    w->tree = prLayoutTreeCreate(&treeDesc);
    // The compositor runs on the application's clock, whose time PrAppFrame::time carries.
    PrLayoutCompositorDesc compositorDesc{.clock = x.clock, .canvasFilled = true};
    w->compositor = prLayoutCompositorCreate(&compositorDesc);
    w->list = prDrawListCreate();
    PrUiDesc uiDesc{.tree = w->tree, .compositor = w->compositor};
    w->ui = prUiCreate(&uiDesc);
    PrKitTheme theme = prKitThemeStudio(PrKitThemeVariant_Dark, x.fonts);
    w->kit = prKitCreate(w->ui, &theme);
    prKitSetTextures(w->kit, x.textures);
    PrAppWindowDesc windowDesc = desc.window;
    windowDesc.transparent = w->transparent;
    windowDesc.handler = PrAppWindowHandler{.context = w, .open = open, .frame = frame, .event = event};
    PrStatus status = prAppWindowCreate(x.app, &windowDesc, &w->window);
    if (status != PrStatus_Ok) {
        prKitDestroy(w->kit);
        prUiDestroy(w->ui);
        prDrawListRelease(w->list);
        prLayoutCompositorDestroy(w->compositor);
        prLayoutTreeDestroy(w->tree);
        destroy(w);
        return status;
    }
    prAppWindowSetCapture(w->window, capture, w);
    prUiSetWindow(w->ui, w->window);
    prAppWindowSetSemantics(w->window, prUiWindowSemantics, prUiWindowAct, w->ui);
    x.windows.push(w);
    *out = w;
    return PrStatus_Ok;
}

// Opens the control window, which is the application: closing it quits, whatever other windows are open or hidden.
// --backdrop opens the backdrop window at once, with the backdrop that it names.
bool openControl(Example& x) {
    Features& f = x.features;
    WindowDesc desc{
        .window = {
            .title = "App Features",
            .extent = extentArgument(f.launchArguments, PrUVec2{1360, 880}),
            .minExtent = {960, 560},
            .decoration = PrAppWindowDecoration_Custom,
        },
        .build = buildControl,
        .event = controlEvent,
        .closed = [](Features& f, Window&) {
            f.control = nullptr;
            Example& x = exampleOf(f.host.context);
            if (!x.stopping)
                prAppStop(x.app);
        },
    };
    if (openWindow(f, desc, &f.control) != PrStatus_Ok)
        return false;
    const PrStringView backdrops[] = {"opaque", "transparent", "blur"};
    for (uint32_t i = 0; i + 1 < f.launchArguments.count(); ++i) {
        if (f.launchArguments[i] != "--backdrop")
            continue;
        for (uint32_t b = 0; b < countOf(backdrops); ++b) {
            if (f.launchArguments[i + 1] == backdrops[b]) {
                f.chosenBackdrop = PrAppWindowBackdrop(b);
                openBackdrop(f);
            }
        }
    }
    return true;
}

// Creates the file system and the resources, the host, the pool, the texture cache, the codecs and the decoder of SVG
// and bitmap glyphs, the fonts, the shaper, and the control window, whose first frame creates the GPU device.
bool start(void* context, PrApp* app) {
    Example& x = exampleOf(context);
    x.app = app;
    x.files = prFileSystemCreate(PrFileBackend_Default);
    if (x.files == nullptr) {
        printError("app_features: the build has no file system\n");
        prAppExit(app, 1);
        return false;
    }
    x.clock = prAppClock(app);
    x.resources = prResourcesCreate(PrResourceBackend_Default);
    x.compress = prCompressCodecSetCreateDefault();
    x.commands = prCommandRegistryCreate();
    x.net = prAppHostAutomationRequested() ? prNetCreate(PrNetBackend_Default, x.clock) : nullptr;
    PrAppHostDesc hostDesc{
        .app = app,
        .clock = x.clock,
        .name = "app_features",
        .commands = x.commands,
        .net = x.net,
        .files = x.files,
        .compress = x.compress,
    };
    x.host = prAppHostCreate(&hostDesc);
    x.pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 1);
    // If an image arrives after a frame was drawn without it, the cache wakes the application, and the Wake event
    // requests a frame of every window.
    PrTextureCacheDesc texturesDesc = prTextureCacheDescDefault(nullptr);
    texturesDesc.arrived = [](void* PR_NULLABLE context) { prAppWake(static_cast<PrApp*>(context)); };
    texturesDesc.arrivedContext = x.app;
    x.textures = prTextureCacheCreate(&texturesDesc);
    x.images = x.compress != nullptr ? prImageCodecSetCreateDefault(x.compress) : nullptr;
    x.glyphs = prSvgGlyphDecoderCreate(x.images, x.compress, x.textures);
    // The system's fonts, or the Standard14 bundle among the program's resources if the platform has no font system, as
    // on the web.
    x.fonts = prFontSetCreate(nullptr);
    x.system = prFontSystemCreate(PrFontSystemBackend_Default, x.files);
    const PrFontBundle bundles[] = {PrFontBundle_Standard14};
    if (x.system != nullptr) {
        prFontSetSetSystem(x.fonts, x.system);
    } else if (x.resources == nullptr || prFontBundleInstall(x.fonts, x.resources, bundles, uint32_t(countOf(bundles))) == 0) {
        printError("app_features: the font bundles among its resources could not be installed\n");
        prAppExit(x.app, 1);
        return false;
    }
    x.shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    x.features.app = x.app;
    x.features.files = x.files;
    x.features.host = WindowHost{.open = openComposed, .close = closeComposed, .context = &x};
    if (!openControl(x)) {
        printError("app_features: the control window could not be created\n");
        prAppExit(x.app, 1);
        return false;
    }
    return true;
}

// Logs the application's events and passes them to the areas that take them. A Wake event, which the device or the
// texture cache sends, requests a frame of every window. Then destroys the windows that the areas closed.
void appEvent(void* context, PrApp*, const PrAppEvent* e) {
    Example& x = exampleOf(context);
    if (prAppHostEvent(x.host, e))
        return;
    Features& f = x.features;
    if (e->kind == PrAppEventKind_Wake) {
        for (Composed* w : x.windows) {
            if (!w->closing)
                prAppWindowRequestFrame(w->window);
        }
    }
    bool noisy = e->kind == PrAppEventKind_Sensor || (e->kind == PrAppEventKind_Timer && e->tag == kTimerRepeat);
    if (e->kind != PrAppEventKind_Wake && (!noisy || f.logMoves))
        logEvent(f, "app", *e);
    if (!applicationEvent(f, *e) && !windowsAppEvent(f, *e) && !menusAppEvent(f, *e) && !dataAppEvent(f, *e))
        deviceAppEvent(f, *e);
    reapWindows(x);
}

// Cancels the reads that the pages asked for, destroys the status item, closes every window, then destroys what they
// shared, the device first.
void shutdown(void* context, PrApp*) {
    Example& x = exampleOf(context);
    Features& f = x.features;
    x.stopping = true;
    prAppCancel(x.app, &f);
    prAppStatusItemDestroy(f.statusItem);
    f.statusItem = nullptr;
    for (Composed* w : x.windows)
        w->closing = true;
    reapWindows(x);
    closeGpu(x);
    prTextShaperDestroy(x.shaper);
    prFontSetDestroy(x.fonts);
    prFontSystemDestroy(x.system);
    prDrawGlyphDecoderDestroy(x.glyphs);
    prTextureCacheDestroy(x.textures);
    prImageCodecSetDestroy(x.images);
    prTaskPoolDestroy(x.pool);
    prAppHostDestroy(x.host);
    prCompressCodecSetDestroy(x.compress);
    prNetDestroy(x.net);
    prCommandRegistryDestroy(x.commands);
    prResourcesDestroy(x.resources);
    prFileSystemDestroy(x.files);
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    static Example x;
    Features& f = x.features;
    f.page = kSidebar[0].page;
    for (int i = 1; i < argc; ++i)
        f.launchArguments.push(String(argv[i]));
    for (uint32_t i = 0; i < 4; ++i)
        prKitTabsInsert(f.controlTabs.tabs, f.nextTab++, i);
    // A second launch hands its arguments to this one, which the Open page shows.
    PrAppOptions options = prAppOptionsDefault();
    options.singleInstance = "org.prax.app-features";
    // The application asks for Desktop windows, or Single for --single-window.
    options.windowModel = PrAppWindowModel_Desktop;
    for (const String& argument : f.launchArguments) {
        if (argument == "--single-window")
            options.windowModel = PrAppWindowModel_Single;
    }
    PrApp* app = prAppCreate(PrAppBackend_Default, &options);
    if (app == nullptr) {
        printError("app_features: the build has no platform application\n");
        return 1;
    }
    return prAppRun(app, PrAppHandler{.context = &x, .start = start, .event = appEvent, .shutdown = shutdown});
}
