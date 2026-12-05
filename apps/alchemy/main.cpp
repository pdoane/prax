// Alchemy: a studio for generating images with a ComfyUI server, in a window of the platform.
//
// main() reads the configuration from the environment and runs the platform's application with the Desktop window
// model. Its callbacks compose Alchemy's services: the network with HTTP and WebSockets, a task pool that decodes
// images, and the image and compression codecs. The window draws its own title bar and renders with a GPU device, which
// the pool creates. It realizes images in a texture cache on the device and shows its menus, tooltips and dialogs in
// separate platform windows. Each frame applies the server's events and the decoded images to the state before the
// rounds build the interface.

#include "pr/app.h"
#include "pr/app_select.h"
#include "pr/array.h"
#include "pr/assert.h"
#include "pr/atomic.h"
#include "pr/callback.h"
#include "pr/compress_select.h"
#include "pr/count_of.h"
#include "pr/draw_display.h"
#include "pr/draw_list.h"
#include "pr/draw_renderer.h"
#include "pr/draw_select.h"
#include "pr/environment.h"
#include "pr/file.h"
#include "pr/float.h"
#include "pr/float_convert.h"
#include "pr/font_select.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/http.h"
#include "pr/http_select.h"
#include "pr/image.h"
#include "pr/image_select.h"
#include "pr/kit.h"
#include "pr/kit_theme.h"
#include "pr/kit_window.h"
#include "pr/layout_compositor.h"
#include "pr/layout_tree.h"
#include "pr/min_max.h"
#include "pr/net.h"
#include "pr/net_select.h"
#include "pr/print.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/task_select.h"
#include "pr/text.h"
#include "pr/text_select.h"
#include "pr/texture_cache.h"
#include "pr/tls.h"
#include "pr/tls_select.h"
#include "pr/ui.h"
#include "pr/websocket.h"
#include "pr/websocket_select.h"

#include "apps/alchemy/commands.h"
#include "apps/alchemy/view.h"

namespace {

using namespace alchemy;

// The GPU objects that the window and its portals' windows render with: the device, its renderer, the display shader
// and the window's presenter. They are created once the device is ready. If the device is lost, they are destroyed with
// the presenters of the portals' windows and created again on a new device. The texture cache realizes textures on the
// device while the device exists.
struct Gpu {
    PrGpuDevice* PR_NULLABLE device = nullptr;
    PrDrawRenderer* PR_NULLABLE renderer = nullptr;
    PrDrawDisplay* PR_NULLABLE display = nullptr;
    PrDrawPresenter* PR_NULLABLE presenter = nullptr;
};

// Alchemy in a window: its state, its interface, the services the state uses, and everything main composes for the
// window. `chrome` holds the title bar, safe area and backdrop that the last frame reported, for the round that builds
// the window's root (prKitWindow).
struct Alchemy {
    AppState state;
    Shell shell{&state};
    Commands* commands = nullptr;
    View view;

    PrNet* net = nullptr;
    PrTls* PR_NULLABLE tls = nullptr;
    PrHttp* http = nullptr;
    PrWebSocketNetwork* websockets = nullptr;

    // The application. `waking` holds the same pointer while the application runs and null otherwise. The network's
    // loop and the task pool read it on their own threads to wake the application when they deliver results.
    PrApp* app = nullptr;
    Atomic<PrApp*> waking;      // starts null, as the state is static
    double lastTime = 0;

    PrAppWindow* PR_NULLABLE window = nullptr;
    PrFontSystem* PR_NULLABLE system = nullptr;
    PrFontSet* fonts = nullptr;
    PrTextShaper* shaper = nullptr;
    PrLayoutTree* tree = nullptr;
    PrLayoutCompositor* compositor = nullptr;
    PrDrawList* list = nullptr;
    PrUi* ui = nullptr;
    PrKit* kit = nullptr;
    PrTextureCache* textures = nullptr;
    Gpu gpu;
    PrKitWindow chrome{};
    bool failed = false;        // true if the run stopped on a failure

    // A capture for scripts. If $ALCHEMY_CAPTURE names a file, the frame drawn $ALCHEMY_CAPTURE_SECONDS after the start
    // is read back from the swap chain and written to that file as a PNG, and the application then quits. The readback
    // works whether or not the window is visible. $ALCHEMY_CAPTURE_COMMANDS lists commands, separated by commas, that
    // run halfway to the capture to bring up what it shows.
    String capturePath;         // the file to capture the window into, or empty for none
    String captureCommands;     // the commands to run before the capture, or empty for none
    double captureSeconds = 5;
    double startTime = -1;
    bool captureRequested = false;
    Atomic<bool> captured;      // the capture was written, or failed to be, on the device's thread
};

Alchemy& alchemyOf(void* context) {
    return *static_cast<Alchemy*>(context);
}

void wake(Alchemy& a) {
    if (PrApp* app = a.waking.load())
        prAppWake(app);
}

// Writes the captured pixels to the capture's file as a PNG, and wakes the application, whose next frame quits. Called
// on the device's thread.
void writeCapture(void* PR_NULLABLE context, PrPixelView rgba) {
    Alchemy& a = alchemyOf(context);
    bool written = false;
    size_t size = 0;
    if (rgba.data != nullptr &&
            prImageCodecSetEncode(a.state.codec, "image/png", rgba, nullptr, 0, &size) == PrStatus_Ok) {
        Array<uint8_t> png(size);
        written = prImageCodecSetEncode(a.state.codec, "image/png", rgba, png.data(), png.count(), &size) ==
            PrStatus_Ok && prFileWrite(a.capturePath, PrByteView{png.data(), size});
    }
    if (!written)
        printError("alchemy: could not write {}\n", a.capturePath);
    a.captured.store(true);
    wake(a);
}

// Prints `message` and stops the application with a failure.
void fail(Alchemy& a, PrStringView message) {
    printError("alchemy: {}\n", message);
    a.failed = true;
    prAppStop(a.app);
}

// Detaches the texture cache from the device, destroys the presenters of the window and its portals' windows, then
// destroys the renderer, the display shader and the device.
void closeGpu(Alchemy& a) {
    prTextureCacheSetDevice(a.textures, nullptr);
    if (a.ui != nullptr)
        prUiSetRenderer(a.ui, nullptr, nullptr);
    prDrawPresenterDestroy(a.gpu.presenter);
    prDrawDisplayDestroy(a.gpu.display);
    prDrawRendererDestroy(a.gpu.renderer);
    prGpuDeviceDestroy(a.gpu.device);
    a.gpu = Gpu{};
}

// Returns true if the window can render. Creates the device on the task pool if there is none, or replaces a lost one.
// Once the device is ready, creates the renderer, the display shader and the presenter, attaches the texture cache, and
// gives the UI context the renderer that its portals' windows present with. The device's ready callback wakes the
// application. A device that fails before the window rendered with it, or that cannot render to the window, stops the
// application.
bool openGpu(Alchemy& a) {
    Gpu& gpu = a.gpu;
    if (gpu.device != nullptr && prGpuDeviceIsReady(gpu.device) && prGpuDeviceIsLost(gpu.device)) {
        if (gpu.presenter == nullptr) {
            fail(a, "no GPU device to render with");
            return false;
        }
        closeGpu(a);
    }
    if (gpu.device == nullptr) {
        PrGpuDeviceOptions options = prGpuDeviceOptionsDefault();
        options.pool = a.state.pool;
        options.ready = [](void* PR_NULLABLE context, PrGpuDevice*) { prAppWake(static_cast<PrApp*>(context)); };
        options.readyContext = a.app;
        gpu.device = prGpuDeviceCreate(PrGpuBackend_Default, &options);
        if (gpu.device == nullptr) {
            fail(a, "no GPU device to render with");
            return false;
        }
    }
    if (!prGpuDeviceIsReady(gpu.device) || prGpuDeviceIsLost(gpu.device))
        return false;
    if (gpu.presenter != nullptr)
        return true;
    if (gpu.renderer == nullptr) {
        if (prDrawRendererCreate(PrDrawRendererBackend_Default, gpu.device, nullptr, &gpu.renderer) != PrStatus_Ok) {
            fail(a, "the GPU device has no renderer");
            return false;
        }
        gpu.display = prDrawDisplayCreate(gpu.device);
        prTextureCacheSetDevice(a.textures, gpu.device);
        prUiSetRenderer(a.ui, gpu.renderer, gpu.display);
    }
    PrDrawPresenterDesc desc{
        .renderer = gpu.renderer,
        .display = gpu.display,
        .surface = prAppWindowSurface(a.window),
        .swapChain = {.intent = PrGpuSwapChainIntent_Sdr},
    };
    PrStatus status = prDrawPresenterCreate(&desc, &gpu.presenter);
    if (status == PrStatus_NotSupported)
        fail(a, "the GPU device cannot render to the window");
    return status == PrStatus_Ok;
}

// Declares a round: the window's root, with the title bar's row, and the interface in its content.
void build(void* context, PrUi*, const PrUiRound*) {
    Alchemy& a = alchemyOf(context);
    PrKitWindowParts parts = prKitWindow(a.kit, &a.chrome);
    buildTitleBarRow(a.kit, parts.titleBar, a.view, *a.commands);
    buildView(a.kit, parts.content, a.view, *a.commands);
}

// Runs the capture's commands once half the capture delay has passed. Returns true if the frame at `time` is the first
// at or after the delay. No input marks that moment, so each frame requests the next one until the capture is
// requested.
bool captureDue(Alchemy& a, PrAppWindow* window, double time) {
    if (a.startTime < 0)
        a.startTime = time;
    double elapsed = time - a.startTime;
    if (!a.captureCommands.isEmpty() && elapsed >= a.captureSeconds / 2) {
        String commands = move(a.captureCommands);
        PrStringView rest = commands;
        for (;;) {
            size_t end = prStringFindByte(rest, ',');
            runCommand(*a.commands, prStringSlice(rest, 0, end));
            if (end == rest.size)
                break;
            rest = prStringSlice(rest, end + 1, rest.size - end - 1);
        }
    }
    if (a.capturePath.isEmpty() || a.captureRequested)
        return false;
    prAppWindowRequestFrame(window);
    if (elapsed < a.captureSeconds)
        return false;
    a.captureRequested = true;
    return true;
}

// Applies what arrived since the last frame to the state before the build reads it, runs the UI's rounds, records the
// compositor's frame at the display's pixel ratio, and renders it into the window cleared to the scene's canvas color.
// The frame that a capture takes renders into a texture of the swap chain and shows nothing, and another frame follows
// it, whether or not the display shows the window, which quits once the capture is written. Each window frame also ends
// a frame of the texture cache, and an animated image requests a frame for its next picture.
PrAppOutput frame(void* context, PrAppWindow* window, const PrAppFrame* f) {
    Alchemy& a = alchemyOf(context);
    if (a.captured.load()) {
        prAppStop(a.app);
        return PrAppOutput{};
    }
    if (!openGpu(a))
        return PrAppOutput{};
    // Waits for the swap chain before building the frame, so that the frame reflects the latest input.
    prDrawPresenterWait(a.gpu.presenter);
    prTextureCacheSetTime(a.textures, f->time);
    double dt = a.lastTime != 0 ? f->time - a.lastTime : 0;
    a.lastTime = f->time;
    pumpEvents(a.state, dt);
    imageCachePump(a.state.images);
    applyDimensions(a.state);
    noteVisit(a.state);
    bool capturing = captureDue(a, window, f->time);
    prKitSetStudioPalette(a.kit, f->preferences.colorScheme);
    a.chrome = prKitWindowFromAppFrame(f, window, PrAppWindowDecoration_Custom);
    PrUiFrameDesc desc = prUiFrameDescFromAppFrame(f, 4);
    prUiFrame(a.ui, &desc, build, &a);
    float ratio = f->display.pixelRatio;
    prDrawListClear(a.list);
    PrColor16 canvas = prLayoutCompositorPlay(a.compositor, 0, prAffine2Scale(PrVec2{ratio, ratio}), a.list);
    if (capturing)
        prDrawPresenterRequestCapture(a.gpu.presenter, writeCapture, &a);
    PrDrawPresentDesc present{
        .list = a.list,
        .extent = prAppFrameTargetExtent(f),
        .clear = canvas,
        .headroom = f->display.headroom,
        .gamut = f->display.gamut,
    };
    prDrawPresenterPresent(a.gpu.presenter, &present);
    if (capturing)
        prAppWindowRequestUnpacedFrame(window);
    // Ends the cache's frame. The trim may evict a texture that no frame drew since the previous trim and that nothing
    // else holds.
    prTextureCacheTrim(a.textures);
    PrAppOutput output = prUiOutput(a.ui);
    double next = prTextureCacheNextFrame(a.textures);
    if (next != 0 && (output.frameTime == 0 || next < output.frameTime))
        output.frameTime = next;
    return output;
}

bool open(void*, PrAppWindow* window, const PrAppFrame*) {
    prAppWindowRequestFrame(window);
    return true;
}

// Passes the event to the UI context. A request to close the window stops Alchemy.
void event(void* context, PrAppWindow* window, const PrAppEvent* e) {
    Alchemy& a = alchemyOf(context);
    if (e->kind == PrAppEventKind_CloseRequested) {
        prAppStop(a.app);
        return;
    }
    prUiPushEvent(a.ui, kPrUiViewportMain, e);
    prAppWindowRequestFrame(window);
}

// Creates the state's services, the texture cache on the services' pool, the system's fonts, the layout tree, the
// compositor, the UI context and the kit, and the window, whose first frame creates the GPU device. The context shows
// its portals in separate windows. Connects to the server once the window opens.
bool start(void* context, PrApp*) {
    Alchemy& a = alchemyOf(context);
    a.net = prNetCreate(PrNetBackend_Default);
    a.tls = prTlsCreate(PrTlsBackend_Default, a.net);
    PrHttpDesc httpDesc{.net = a.net, .tls = a.tls};
    a.http = prHttpCreate(PrHttpBackend_Default, &httpDesc);
    PrWebSocketNetworkDesc socketDesc{.net = a.net, .tls = a.tls};
    a.websockets = prWebSocketNetworkCreate(PrWebSocketNetworkBackend_Default, &socketDesc);
    a.state.compress = prCompressCodecSetCreateDefault();
    a.state.codec = prImageCodecSetCreateDefault(a.state.compress);
    a.state.pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 4);
    a.state.images = imageCacheCreate(a.state.pool, a.state.codec, [&a] { wake(a); });
    a.state.client = comfyClientCreate({
        .net = a.net,
        .http = a.http,
        .websockets = a.websockets,
        .wake = [&a] { wake(a); },
    });
    galleryOpen(a.state.gallery, galleryDirectory());
    viewInit(a.view);
    // If an image arrives after a frame was drawn without it, the cache wakes the application, and the Wake event
    // requests a frame.
    PrTextureCacheDesc texturesDesc = prTextureCacheDescDefault(nullptr);
    texturesDesc.tasks = a.state.pool;
    texturesDesc.arrived = [](void* PR_NULLABLE context) { prAppWake(static_cast<PrApp*>(context)); };
    texturesDesc.arrivedContext = a.app;
    a.textures = prTextureCacheCreate(&texturesDesc);
    // Alchemy uses only the system's fonts.
    a.system = prFontSystemCreate(PrFontSystemBackend_Default);
    a.fonts = prFontSetCreate(nullptr);
    prFontSetSetSystem(a.fonts, a.system);
    a.shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    PrLayoutTreeDesc treeDesc{.shaper = a.shaper};
    a.tree = prLayoutTreeCreate(&treeDesc);
    // The compositor's clock is the monotonic clock in milliseconds, the clock that PrAppFrame::time counts in seconds.
    PrLayoutCompositorDesc compositorDesc{.canvasFilled = true};
    a.compositor = prLayoutCompositorCreate(&compositorDesc);
    a.list = prDrawListCreate();
    PrUiDesc uiDesc{.tree = a.tree, .compositor = a.compositor};
    a.ui = prUiCreate(&uiDesc);
    PrKitTheme theme = prKitThemeStudio(PrKitThemeVariant_Dark, a.fonts);
    a.kit = prKitCreate(a.ui, &theme);
    prKitSetTextures(a.kit, a.textures);
    PrAppWindowDesc desc{
        .title = "Alchemy",
        .extent = {1500, 940},
        .decoration = PrAppWindowDecoration_Custom,
        .handler = {.context = &a, .open = open, .frame = frame, .event = event},
    };
    if (prAppWindowCreate(a.app, &desc, &a.window) != PrStatus_Ok) {
        printError("alchemy: the window could not be created\n");
        a.failed = true;
        return false;
    }
    prUiSetWindow(a.ui, a.window);
    a.waking.store(a.app);
    a.shell.app = a.app;
    a.shell.window = a.window;
    a.shell.ui = a.ui;
    a.commands = commandsCreate(&a.shell);
    connectServer(a.state);
    return true;
}

// Requests a frame of the window on a Wake event, which the network, the pool, the device's ready callback and the
// texture cache's arrival callback send.
void appEvent(void* context, PrApp*, const PrAppEvent* e) {
    Alchemy& a = alchemyOf(context);
    if (e->kind == PrAppEventKind_Wake && a.window != nullptr)
        prAppWindowRequestFrame(a.window);
}

// Destroys Alchemy in reverse order of creation. The device goes first, then the window, whose UI context closes the
// portals' windows. The services go in the reverse of their making: the client lets go of the loop, the sources on the
// loop go on it, and the pool finishes its decodes and surveys before the state that they write to, and before the
// texture cache that it realizes images for.
void shutdown(void* context, PrApp*) {
    Alchemy& a = alchemyOf(context);
    a.waking.store(nullptr);
    if (a.shell.app != nullptr)
        prAppCancel(a.shell.app, &a.shell);
    closeGpu(a);
    prUiSetWindow(a.ui, nullptr);
    prAppWindowDestroy(a.window);
    a.window = nullptr;
    comfyClientDestroy(a.state.client);
    auto destroyOnLoop = [&] {
        prWebSocketNetworkDestroy(a.websockets);
        prHttpDestroy(a.http);
    };
    prNetPostBlocking(a.net, PR_SCOPED_CALLBACK(destroyOnLoop));
    prTlsDestroy(a.tls);
    prNetDestroy(a.net);
    imageCacheDestroy(a.state.images);
    stateReset(a.state);
    prKitDestroy(a.kit);
    prUiDestroy(a.ui);
    prDrawListRelease(a.list);
    prLayoutCompositorDestroy(a.compositor);
    prLayoutTreeDestroy(a.tree);
    prTextShaperDestroy(a.shaper);
    prFontSetDestroy(a.fonts);
    prFontSystemDestroy(a.system);
    prTextureCacheDestroy(a.textures);
    prTaskPoolDestroy(a.state.pool);
    prImageCodecSetDestroy(a.state.codec);
    prCompressCodecSetDestroy(a.state.compress);
    viewReset(a.view);
    commandsDestroy(a.commands);
}

} // namespace

int main() {
    prCrashHandler();
    static Alchemy a;
    String server = String::adopt(prEnvironmentVariable("ALCHEMY_SERVER"));
    if (!server.isEmpty())
        a.state.server = move(server);
    a.capturePath = String::adopt(prEnvironmentVariable("ALCHEMY_CAPTURE"));
    a.captureCommands = String::adopt(prEnvironmentVariable("ALCHEMY_CAPTURE_COMMANDS"));
    String seconds = String::adopt(prEnvironmentVariable("ALCHEMY_CAPTURE_SECONDS"));
    prF64ParsePrefix(seconds, &a.captureSeconds);
    // Alchemy asks for Desktop windows, so that its menus, tooltips and dialogs show in windows of their own. A capture
    // asks for Single, so that the captured window shows what its commands open.
    PrAppOptions options = prAppOptionsDefault();
    options.windowModel = a.capturePath.isEmpty() ? PrAppWindowModel_Desktop : PrAppWindowModel_Single;
    a.app = prAppCreate(PrAppBackend_Default, &options);
    if (a.app == nullptr) {
        printError("alchemy: the build has no platform application\n");
        return 1;
    }
    prAppRun(a.app, PrAppHandler{.context = &a, .start = start, .event = appEvent, .shutdown = shutdown});
    prAppDestroy(a.app);
    return a.failed ? 1 : 0;
}
