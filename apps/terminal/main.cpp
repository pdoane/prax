// Terminal: terminals in tabs, in windows of the platform.
//
// main() runs the platform's application with the Desktop window model. Its callbacks compose the app:
// - the host, which serves the app's commands to automation, and through which the windows open (pr/app_host.h);
// - the model (apps/terminal/terminal_app.h), whose windows they open and close (TerminalHost);
// - the GPU device, renderer and display shader that every window shares;
// - a texture cache for the programs' images and for color glyphs such as emoji;
// - the fonts, whose monospace face the terminals use.
//
// Each window has its own layout tree, compositor, UI context and kit, and shows its menus and popups in separate
// platform windows.
//
// Usage: terminal [--grid COLUMNSxROWS] [--scrollback LINES] [program [arguments...]]
//
// Each tab runs the program, or the user's shell if no program is given. --grid sizes the first window for that many
// columns and rows, once its first frame knows the cell size. --scrollback sets the number of lines of scrollback that
// each tab keeps, up to kPrVtermMaxScrollback. A tab closes once its program exits, a window closes when its last tab
// closes, and the app quits when its last window closes.

#include "pr/app.h"
#include "pr/app_host.h"
#include "pr/app_select.h"
#include "pr/command.h"
#include "pr/compress.h"
#include "pr/compress_deflate.h"
#include "pr/construct.h"
#include "pr/count_of.h"
#include "pr/draw_display.h"
#include "pr/draw_glyph.h"
#include "pr/draw_glyph_bitmap.h"
#include "pr/draw_glyph_svg.h"
#include "pr/draw_renderer.h"
#include "pr/draw_select.h"
#include "pr/file_select.h"
#include "pr/font_bundle.h"
#include "pr/font_select.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/image.h"
#include "pr/image_png.h"
#include "pr/integer.h"
#include "pr/kit.h"
#include "pr/kit_theme.h"
#include "pr/kit_window.h"
#include "pr/layout_compositor.h"
#include "pr/layout_tree.h"
#include "pr/net_select.h"
#include "pr/print.h"
#include "pr/resource_select.h"
#include "pr/string_ops.h"
#include "pr/task.h"
#include "pr/task_select.h"
#include "pr/text.h"
#include "pr/text_select.h"
#include "pr/texture_cache.h"
#include "pr/ui.h"
#include "pr/vterm.h"

#include "apps/terminal/terminal_app.h"

using namespace terminal;

namespace {

// The largest number of columns or rows that --grid accepts.
constexpr uint64_t kGridMax = 99999;

// The extent that a new window opens at, in px.
constexpr PrUVec2 kWindowExtent{820, 560};

// The GPU objects that every window shares: the device, its renderer and the display shader. They are created once the
// device is ready. If the device is lost, they are destroyed with every window's presenter and created again on a new
// device. The texture cache realizes textures on the device while the device exists.
struct Gpu {
    PrGpuDevice* PR_NULLABLE device = nullptr;
    PrDrawRenderer* PR_NULLABLE renderer = nullptr;
    PrDrawDisplay* PR_NULLABLE display = nullptr;
};

struct Terminal;

// A window of the app and the objects it renders with. `framed` is true if the window began a frame since the texture
// cache's last trim. reapWindows destroys a window marked `closing` after the callback that closed it returns.
struct Window {
    Terminal* terminal = nullptr;
    TerminalWindow model;
    PrAppWindow* PR_NULLABLE window = nullptr;
    PrLayoutTree* tree = nullptr;
    PrLayoutCompositor* compositor = nullptr;
    PrLayoutPlayer* player = nullptr;
    PrUi* ui = nullptr;
    PrKit* kit = nullptr;
    PrDrawDisplayPresenter* PR_NULLABLE presenter = nullptr;
    PrVec2 extent{};                // the viewport extent of the last frame, in px
    bool framed = false;
    bool closing = false;
};

// The app model and the objects its windows share. `pool` creates the GPU device, so that the windows show before the
// device is ready. `stopping` is true during shutdown, so that the last window's close does not stop the application
// again.
struct Terminal {
    TerminalApp model;
    PrApp* app = nullptr;
    PrCommandRegistry* commands = nullptr;      // the app's own, which the host serves
    PrNet* PR_NULLABLE net = nullptr;           // only while automation is asked for
    PrAppHost* host = nullptr;
    PrFileSystem* PR_NULLABLE files = nullptr;
    PrClock* PR_NULLABLE clock = nullptr;
    PrResources* PR_NULLABLE resources = nullptr;
    PrTaskPool* PR_NULLABLE pool = nullptr;
    PrCompressCodecSet* PR_NULLABLE compress = nullptr;
    PrImageCodecSet* PR_NULLABLE images = nullptr;
    PrFontSet* PR_NULLABLE fonts = nullptr;
    PrFontSystem* PR_NULLABLE system = nullptr;
    PrTextShaper* shaper = nullptr;
    PrTextureCache* textures = nullptr;
    PrDrawGlyphDecoderSet* glyphs = nullptr;
    Array<Window*> windows;
    Gpu gpu;
    bool stopping = false;
};

Terminal& terminalOf(void* context) {
    return *static_cast<Terminal*>(context);
}

Window& windowOf(void* context) {
    return *static_cast<Window*>(context);
}

// Prints `message` and stops the application with a failure.
void fail(Terminal& t, PrStringView message) {
    printError("terminal: {}\n", message);
    prAppExit(t.app, 1);
}

// Detaches the texture cache from the device, destroys every window's presenter and the presenters of its portals'
// windows, then destroys the renderer, the display shader and the device.
void closeGpu(Terminal& t) {
    prTextureCacheSetDevice(t.textures, nullptr);
    for (Window* w : t.windows) {
        prUiSetRenderer(w->ui, nullptr, nullptr);
        prDrawDisplayPresenterDestroy(w->presenter);
        w->presenter = nullptr;
    }
    prDrawDisplayDestroy(t.gpu.display);
    prDrawRendererDestroy(t.gpu.renderer);
    prGpuDeviceDestroy(t.gpu.device);
    t.gpu = Gpu{};
}

// Returns true if the windows can render. Creates the device on the pool if there is none, or replaces a lost one. Once
// the device is ready, creates the renderer and the display shader, and attaches the texture cache. The device's ready
// callback wakes the application, whose Wake event requests a frame of every window. A device that fails before a
// window rendered with it stops the application.
bool openGpu(Terminal& t) {
    Gpu& gpu = t.gpu;
    if (gpu.device != nullptr && prGpuDeviceIsReady(gpu.device) && prGpuDeviceIsLost(gpu.device)) {
        if (gpu.renderer == nullptr) {
            fail(t, "no GPU device to render with");
            return false;
        }
        closeGpu(t);
    }
    if (gpu.device == nullptr) {
        PrGpuDeviceOptions options = prGpuDeviceOptionsDefault();
        options.pool = t.pool;
        options.ready = [](void* PR_NULLABLE context, PrGpuDevice*) { prAppWake(static_cast<PrApp*>(context)); };
        options.readyContext = t.app;
        gpu.device = prGpuDeviceCreate(PrGpuBackend_Default, &options);
        if (gpu.device == nullptr) {
            fail(t, "no GPU device to render with");
            return false;
        }
    }
    if (!prGpuDeviceIsReady(gpu.device) || prGpuDeviceIsLost(gpu.device))
        return false;
    if (gpu.renderer == nullptr) {
        PrDrawRendererOptions options = prDrawRendererOptionsDefault();
        options.glyphDecoders = t.glyphs;
        PrStatus created = prDrawRendererCreateForDevice(gpu.device, &options, &gpu.renderer);
        if (created != PrStatus_Ok) {
            fail(t, "the GPU device has no renderer");
            return false;
        }
        gpu.display = prDrawDisplayCreate(gpu.device);
        prTextureCacheSetDevice(t.textures, gpu.device);
    }
    return true;
}

// Returns true if `w` can render. Creates the device, and the window's presenter on it, if they do not exist yet, and
// gives the window's UI context the renderer that its portals' windows present with.
bool openPresenter(Terminal& t, Window& w) {
    if (!openGpu(t))
        return false;
    if (w.presenter == nullptr) {
        PrDrawDisplayPresenterDesc desc{
            .renderer = t.gpu.renderer,
            .display = t.gpu.display,
            .surface = prAppWindowSurface(w.window),
            .swapChain = {.intent = PrGpuSwapChainIntent_Sdr},
        };
        PrStatus status = prDrawDisplayPresenterCreate(&desc, &w.presenter);
        if (status == PrStatus_NotSupported)
            fail(t, "the GPU device cannot render to the window");
        if (status != PrStatus_Ok)
            return false;
    }
    prUiSetRenderer(w.ui, t.gpu.renderer, t.gpu.display);
    return true;
}

// Destroys the windows marked `closing`: first the model's tabs, then the UI objects, which close the portal windows,
// the presenter and the platform window. Stops the application when no window remains.
void reapWindows(Terminal& t) {
    for (uint32_t i = t.windows.count(); i-- > 0;) {
        Window* w = t.windows[i];
        if (!w->closing)
            continue;
        t.windows.erase(i);
        prAppWindowSetCommands(w->window, nullptr);
        closeWindow(w->model);
        prKitDestroy(w->kit);
        prUiDestroy(w->ui);
        prDrawDisplayPresenterDestroy(w->presenter);
        prAppWindowDestroy(w->window);
        prLayoutPlayerDestroy(w->player);
        prLayoutCompositorDestroy(w->compositor);
        prLayoutTreeDestroy(w->tree);
        destroy(w);
    }
    if (t.windows.isEmpty() && !t.stopping)
        prAppStop(t.app);
}

// Sets the texture cache's time. If this window has already begun a frame since the last trim, trims the cache and
// starts a new period for every window. If the trim cancelled a realization that was waiting, a window that has not
// drawn since the last trim may have asked for it, and is asked for a frame.
void beginWindowFrame(Terminal& t, Window& w, PrClockTime time) {
    prTextureCacheSetTime(t.textures, time);
    if (w.framed) {
        bool anyCancelled = prTextureCacheTrim(t.textures);
        for (Window* other : t.windows) {
            if (anyCancelled && !other->framed && !other->closing)
                prAppWindowRequestFrame(other->window);
            other->framed = false;
        }
    }
    w.framed = true;
}

// Declares a round: the window's root, and the window's tabs in its content.
void build(void* context, PrUi*, const PrUiRound*) {
    Window& w = windowOf(context);
    buildWindow(w.model, prKitWindow(w.kit, {}).content, w.extent);
}

// Runs the UI's rounds, records the compositor's frame at the display's pixel ratio, and renders it into the window
// cleared to the scene's canvas color. Then destroys the windows that the frame closed.
PrAppOutput frame(void* context, PrAppWindow*, const PrAppFrame* f) {
    Window& w = windowOf(context);
    Terminal& t = *w.terminal;
    // Until its device is ready, the window shows nothing of the application.
    if (w.closing || !openPresenter(t, w))
        return PrAppOutput{.settling = true};
    // Waits for the swap chain before building the frame, so that the frame reflects the latest input.
    prDrawDisplayPresenterWait(w.presenter);
    beginWindowFrame(t, w, f->time);
    prKitSetStudioPalette(w.kit, f->preferences.colorScheme);
    w.extent = f->extent;
    PrUiFrameDesc desc = prUiFrameDescFromAppFrame(f);
    prUiFrame(w.ui, &desc, build, &w);
    float ratio = f->display.pixelRatio;
    PrDrawPlay play{};
    PrColor16 canvas = prLayoutCompositorPlay(w.compositor, 0, prAffine2Scale(PrVec2{ratio, ratio}), w.player, &play);
    PrDrawDisplayPresentDesc present{
        .play = &play,
        .extent = prAppFrameTargetExtent(f),
        .clear = canvas,
        .display = f->display.color,
    };
    PrStatus presented = prDrawDisplayPresenterPresent(w.presenter, &present);
    PrAppOutput output = prUiOutput(w.ui);
    // An animated image changes at a known time, so the window requests a frame for then.
    output.frameTime = prClockTimeEarliest(output.frameTime, prTextureCacheNextFrame(t.textures));
    reapWindows(t);
    // A frame whose pipelines compile shows the frame before, and the window asks for another.
    if (presented == PrStatus_Pending) {
        output.wantsFrame = true;
        output.settling = true;
    }
    return output;
}

// Captures the window's next frame through its presenter, or answers with no pixels before it has one.
void capture(void* context, PrAppCapturedFn captured, void* capturedContext) {
    Window& w = windowOf(context);
    if (w.presenter != nullptr)
        prDrawDisplayPresenterRequestCapture(w.presenter, captured, capturedContext);
    else
        captured(capturedContext, PrPixelView{});
}

bool open(void*, PrAppWindow* window, const PrAppFrame*) {
    prAppWindowRequestFrame(window);
    return true;
}

// Passes the event to the window's UI context. A request to close the window closes it, with its tabs.
void event(void* context, PrAppWindow* window, const PrAppEvent* e) {
    Window& w = windowOf(context);
    if (e->kind == PrAppEventKind_CloseRequested) {
        w.closing = true;
        reapWindows(*w.terminal);
        return;
    }
    prUiPushEvent(w.ui, kPrUiViewportMain, e);
    prAppWindowRequestFrame(window);
}

// Opens a window for the model (TerminalHost::open) at `position`, or where the platform chooses if `position` is null,
// with its own layout tree, compositor, UI context and kit. The context shows its portals in separate windows.
TerminalWindow* PR_NULLABLE openTerminalWindow(void* PR_NULLABLE context,
        const PrAppDisplayPosition* PR_NULLABLE position) {
    Terminal& t = terminalOf(context);
    Window* w = create<Window>();
    w->terminal = &t;
    PrLayoutTreeDesc treeDesc{.shaper = t.shaper};
    w->tree = prLayoutTreeCreate(&treeDesc);
    // The compositor runs on the application's clock, whose time PrAppFrame::time carries.
    PrLayoutCompositorDesc compositorDesc{.clock = t.clock, .canvasFilled = true};
    w->compositor = prLayoutCompositorCreate(&compositorDesc);
    w->player = prLayoutPlayerCreate();
    PrUiDesc uiDesc{.tree = w->tree, .compositor = w->compositor};
    w->ui = prUiCreate(&uiDesc);
    PrKitTheme theme = prKitThemeStudio(PrKitThemeVariant_Dark, t.fonts);
    w->kit = prKitCreate(w->ui, &theme);
    prKitSetTextures(w->kit, t.textures);
    PrAppWindowPlacement placement = PrAppWindowPlacement_Default;
    if (position != nullptr)
        placement = PrAppWindowPlacement_Position;
    PrAppWindowDesc desc{
        .title = "Terminal",
        .extent = kWindowExtent,
        .placement = placement,
        .position = position != nullptr ? *position : PrAppDisplayPosition{},
        .handler = {.context = w, .open = open, .frame = frame, .event = event},
    };
    if (prAppWindowCreate(t.app, &desc, &w->window) != PrStatus_Ok) {
        prKitDestroy(w->kit);
        prUiDestroy(w->ui);
        prLayoutPlayerDestroy(w->player);
        prLayoutCompositorDestroy(w->compositor);
        prLayoutTreeDestroy(w->tree);
        destroy(w);
        return nullptr;
    }
    prAppWindowSetCapture(w->window, capture, w);
    prUiSetWindow(w->ui, w->window);
    prAppWindowSetSemantics(w->window, prUiWindowSemantics, prUiWindowAct, w->ui);
    t.windows.push(w);
    w->model.kit = w->kit;
    w->model.ui = w->ui;
    w->model.appWindow = w->window;
    openWindow(t.model, w->model);
    // Automation runs the window's commands on it, as its menus and keys do.
    prAppWindowSetCommands(w->window, w->model.commands);
    return &w->model;
}

// Marks a window that has no tabs left for closing (TerminalHost::close). reapWindows destroys it after the current
// callback returns.
void closeTerminalWindow(void* PR_NULLABLE context, TerminalWindow& model) {
    for (Window* w : terminalOf(context).windows) {
        if (&w->model == &model)
            w->closing = true;
    }
}

// Creates the file system and the resources, the pool, the texture cache, the codecs and the glyph decoders, the host,
// the fonts, the shaper and the model, and opens the first window with one tab. The window's first frame creates the
// GPU device.
bool start(void* context, PrApp* app) {
    Terminal& t = terminalOf(context);
    t.app = app;
    t.files = prFileSystemCreate(PrFileBackend_Default);
    if (t.files == nullptr) {
        printError("terminal: the build has no file system\n");
        prAppExit(app, 1);
        return false;
    }
    t.clock = prAppClock(app);
    t.resources = prResourcesCreate(PrResourceBackend_Default);
    if (t.resources == nullptr) {
        printError("terminal: the program has no resources\n");
        prAppExit(app, 1);
        return false;
    }
    t.pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 1);
    // If an image arrives after a frame was drawn without it, the cache wakes the application, and the Wake event
    // requests a frame of every window.
    PrTextureCacheDesc texturesDesc = prTextureCacheDescDefault(nullptr);
    texturesDesc.arrived = [](void* PR_NULLABLE context) { prAppWake(static_cast<PrApp*>(context)); };
    texturesDesc.arrivedContext = t.app;
    t.textures = prTextureCacheCreate(&texturesDesc);
    // A program shows PNG images in the terminal (kitty's graphics protocol), and the emoji font's glyphs are PNG too.
    // The terminal carries no other format.
    PrCompressCodec* deflate = prCompressDeflateCreate();
    t.compress = prCompressCodecSetCreate(&deflate, 1);
    PrImageCodec* png = prImagePngCreate(t.compress);
    t.images = prImageCodecSetCreate(&png, 1);
    PrDrawGlyphDecoder* decoders[] = {
        prDrawGlyphSvgCreate(t.compress, t.textures),
        prDrawGlyphBitmapCreate(t.images, t.textures),
    };
    t.glyphs = prDrawGlyphDecoderSetCreate(decoders, 2);
    t.commands = prCommandRegistryCreate();
    t.net = prAppHostAutomationRequested() ? prNetCreate(PrNetBackend_Default, t.clock) : nullptr;
    PrAppHostDesc hostDesc{
        .app = app,
        .clock = t.clock,
        .name = "terminal",
        .commands = t.commands,
        .net = t.net,
        .files = t.files,
        .compress = t.compress,
    };
    t.host = prAppHostCreate(&hostDesc);
    // The terminal's text is set in Noto Sans Mono, with icons from Nerd Fonts. Everything else uses the system's
    // fonts.
    t.fonts = prFontSetCreate(nullptr);
    const PrFontBundle bundles[] = {PrFontBundle_NotoMono, PrFontBundle_NerdFontSymbols};
    if (prFontBundleInstall(t.fonts, t.resources, bundles, uint32_t(countOf(bundles))) == 0) {
        printError("terminal: the font bundles among its resources could not be installed\n");
        prAppExit(app, 1);
        return false;
    }
    t.system = prFontSystemCreate(PrFontSystemBackend_Default, t.files);
    prFontSetSetSystem(t.fonts, t.system);
    t.shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    TerminalApp& model = t.model;
    model.app = t.app;
    model.clock = t.clock;
    model.host = TerminalHost{.open = openTerminalWindow, .close = closeTerminalWindow, .context = &t};
    model.fonts = t.fonts;
    model.shaper = t.shaper;
    model.fs = t.files;
    model.compress = t.compress;
    model.images = t.images;
    openApp(model);
    TerminalWindow* first = newWindow(model, nullptr);
    if (first == nullptr) {
        printError("terminal: the window could not be created\n");
        prAppExit(app, 1);
        return false;
    }
    openTab(*first);
    return true;
}

// Passes the application's events to the host, then to the model. A Wake event, which a terminal, the device or the
// texture cache sends, services the tabs and requests a frame of every window. Then destroys the windows that the model
// closed.
void appEvent(void* context, PrApp*, const PrAppEvent* e) {
    Terminal& t = terminalOf(context);
    if (prAppHostEvent(t.host, e))
        return;
    handleEvent(t.model, *e);
    if (e->kind == PrAppEventKind_Wake) {
        for (Window* w : t.windows) {
            if (!w->closing)
                prAppWindowRequestFrame(w->window);
        }
    }
    reapWindows(t);
}

// Closes every window, then destroys what they shared, the device first.
void shutdown(void* context, PrApp*) {
    Terminal& t = terminalOf(context);
    t.stopping = true;
    for (Window* w : t.windows)
        w->closing = true;
    reapWindows(t);
    closeGpu(t);
    closeApp(t.model);
    prTextShaperDestroy(t.shaper);
    prFontSetDestroy(t.fonts);
    prFontSystemDestroy(t.system);
    prAppHostDestroy(t.host);
    prNetDestroy(t.net);
    prCommandRegistryDestroy(t.commands);
    prDrawGlyphDecoderSetDestroy(t.glyphs);
    prTextureCacheDestroy(t.textures);
    prImageCodecSetDestroy(t.images);
    prCompressCodecSetDestroy(t.compress);
    prTaskPoolDestroy(t.pool);
    prResourcesDestroy(t.resources);
    prFileSystemDestroy(t.files);
}

// Parses a decimal number in the range [`least`, `most`] into `out`. Returns false if the text is not such a number.
bool parseNumber(PrStringView text, uint64_t least, uint64_t most, uint32_t* out) {
    uint64_t value = 0;
    if (!prU64Parse(text.data, text.size, &value, 10) || value < least || value > most)
        return false;
    *out = uint32_t(value);
    return true;
}

// Parses `COLUMNSxROWS` into `out`. Returns false unless both numbers are from 1 to kGridMax.
bool parseGrid(PrStringView text, PrUVec2* out) {
    size_t x = prStringFindByte(text, 'x');
    PrUVec2 grid{};
    if (x == text.size || !parseNumber(prStringSlice(text, 0, x), 1, kGridMax, &grid.x) ||
            !parseNumber(prStringSlice(text, x + 1, text.size - x - 1), 1, kGridMax, &grid.y))
        return false;
    *out = grid;
    return true;
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    static Terminal t;
    TerminalApp& model = t.model;
    int first = 1;
    while (argc > first + 1 && argv[first][0] == '-' && argv[first][1] == '-') {
        PrStringView option = argv[first];
        PrStringView value = argv[first + 1];
        if (option == "--grid") {
            if (!parseGrid(value, &model.grid)) {
                printError("terminal: --grid takes COLUMNSxROWS, as in 120x40\n");
                return 2;
            }
        } else if (option == "--scrollback") {
            if (!parseNumber(value, 0, kPrVtermMaxScrollback, &model.scrollback)) {
                uint32_t most = kPrVtermMaxScrollback;
                printError("terminal: --scrollback takes a number of lines, up to {}\n", most);
                return 2;
            }
        } else {
            break;
        }
        first += 2;
    }
    if (argc > first) {
        model.program = argv[first];
        for (int i = first + 1; i < argc; ++i)
            model.arguments.push(String(argv[i]));
    }
    // The menus and popups of the windows show in windows of their own.
    PrAppOptions options = prAppOptionsDefault();
    options.windowModel = PrAppWindowModel_Desktop;
    PrApp* app = prAppCreate(PrAppBackend_Default, &options);
    if (app == nullptr) {
        printError("terminal: the build has no platform application\n");
        return 1;
    }
    return prAppRun(app, PrAppHandler{.context = &t, .start = start, .event = appEvent, .shutdown = shutdown});
}
