// Alchemy: a studio for generating images with a ComfyUI server, in a window of the platform.
//
// main() reads the profile to open from the command line and the configuration from the environment, and runs the
// platform's application with the Desktop window model. Its callbacks compose Alchemy's services: the network with HTTP
// and WebSockets, the host that serves its commands to automation over that network, a task pool that decodes images,
// and the image and compression codecs. The window draws its own title bar and renders with a GPU device, which the
// pool creates. It realizes images in a texture cache on the device and shows its menus, tooltips and dialogs in
// separate platform windows. Each frame applies the server's events and the decoded images to the state before the
// rounds build the interface.
//
// The window asks which profile to open unless the command line names one. A profile holds the gallery, and Alchemy
// connects to the server once one is open.

#include "pr/app.h"
#include "pr/app_host.h"
#include "pr/app_select.h"
#include "pr/array.h"
#include "pr/assert.h"
#include "pr/atomic.h"
#include "pr/callback.h"
#include "pr/command.h"
#include "pr/compress_select.h"
#include "pr/count_of.h"
#include "pr/draw_display.h"
#include "pr/draw_renderer.h"
#include "pr/draw_select.h"
#include "pr/environment.h"
#include "pr/file.h"
#include "pr/file_select.h"
#include "pr/float.h"
#include "pr/float_convert.h"
#include "pr/font_select.h"
#include "pr/format.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/hash.h"
#include "pr/http.h"
#include "pr/http_select.h"
#include "pr/image.h"
#include "pr/image_select.h"
#include "pr/kit.h"
#include "pr/kit_input.h"
#include "pr/kit_profile.h"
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
#include "apps/alchemy/gallery.h"
#include "apps/alchemy/profile.h"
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
    PrDrawDisplayPresenter* PR_NULLABLE presenter = nullptr;
};

// Alchemy in a window: its state, its interface, the services the state uses, and everything main composes for the
// window. `chrome` holds the title bar that the last frame reported, for prKitWindow.
struct Alchemy {
    AppState state;
    Shell shell{&state};
    Commands* commands = nullptr;
    View view;

    PrClock* PR_NULLABLE clock = nullptr;
    PrNet* net = nullptr;
    PrTls* PR_NULLABLE tls = nullptr;
    PrHttp* http = nullptr;
    PrWebSocketNetwork* websockets = nullptr;

    // The application. `waking` holds the same pointer while the application runs and null otherwise. The network's
    // loop and the task pool read it on their own threads to wake the application when they deliver results.
    PrApp* app = nullptr;
    PrCommandRegistry* registry = nullptr;      // of the commands, which the host serves
    PrAppHost* host = nullptr;
    Atomic<PrApp*> waking;      // starts null, as the state is static
    PrClockTime lastTime{};

    PrAppWindow* PR_NULLABLE window = nullptr;
    PrFontSystem* PR_NULLABLE system = nullptr;
    PrFontSet* fonts = nullptr;
    PrTextShaper* shaper = nullptr;
    PrLayoutTree* tree = nullptr;
    PrLayoutCompositor* compositor = nullptr;
    PrLayoutPlayer* player = nullptr;
    PrUi* ui = nullptr;
    PrKit* kit = nullptr;
    PrTextureCache* textures = nullptr;
    Gpu gpu;
    PrKitWindow chrome{};

    // The profile open, which no other process opens meanwhile, and the one that the command line names, if any. While
    // `choosingProfile`, the window asks which of `profileChoices` to open, or the name of a new one, which
    // `newProfile` holds, and says why the profile chosen last did not open, if it did not.
    PrFileHandle* PR_NULLABLE profileHeld = nullptr;
    String profile;
    bool choosingProfile = false;
    Array<String> profileChoices;
    String newProfile;
    String profileProblem;
};

Alchemy& alchemyOf(void* context) {
    return *static_cast<Alchemy*>(context);
}

void wake(Alchemy& a) {
    if (PrApp* app = a.waking.load())
        prAppWake(app);
}

// Prints `message` and stops the application with a failure.
void fail(Alchemy& a, PrStringView message) {
    printError("alchemy: {}\n", message);
    prAppExit(a.app, 1);
}

// Detaches the texture cache from the device, destroys the presenters of the window and its portals' windows, then
// destroys the renderer, the display shader and the device.
void closeGpu(Alchemy& a) {
    prTextureCacheSetDevice(a.textures, nullptr);
    if (a.ui != nullptr)
        prUiSetRenderer(a.ui, nullptr, nullptr);
    prDrawDisplayPresenterDestroy(a.gpu.presenter);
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
        PrStatus created = prDrawRendererCreateForDevice(gpu.device, nullptr, &gpu.renderer);
        if (created != PrStatus_Ok) {
            fail(a, "the GPU device has no renderer");
            return false;
        }
        gpu.display = prDrawDisplayCreate(gpu.device);
        prTextureCacheSetDevice(a.textures, gpu.device);
        prUiSetRenderer(a.ui, gpu.renderer, gpu.display);
    }
    PrDrawDisplayPresenterDesc desc{
        .renderer = gpu.renderer,
        .display = gpu.display,
        .surface = prAppWindowSurface(a.window),
        .swapChain = {.intent = PrGpuSwapChainIntent_Sdr},
    };
    PrStatus status = prDrawDisplayPresenterCreate(&desc, &gpu.presenter);
    if (status == PrStatus_NotSupported)
        fail(a, "the GPU device cannot render to the window");
    return status == PrStatus_Ok;
}

// Asks which profile to open, or the name of a new one, and says why the profile chosen last did not open, if `problem`
// is not empty.
void askProfile(Alchemy& a, String problem) {
    a.choosingProfile = true;
    a.profileChoices = profileNames(a.state.fs, profilesDirectory(a.state.fs));
    a.newProfile.clear();
    a.profileProblem = move(problem);
}

// Opens the profile `name`, creating it if there is none, and its gallery, and connects to the server. A profile that
// does not open is asked for again.
void chooseProfile(Alchemy& a, PrStringView name) {
    // The name may point into the choices, which go.
    String chosen(name);
    String directory;
    PrStatus status = openProfile(a.state.fs, profilesDirectory(a.state.fs), chosen, &a.profileHeld, &directory);
    if (status == PrStatus_InvalidState) {
        askProfile(a, format("The profile {} is open in another Alchemy.", chosen));
        return;
    }
    if (status != PrStatus_Ok) {
        askProfile(a, format("The profile {} could not be opened: {}.", chosen, prStatusName(status)));
        return;
    }
    a.choosingProfile = false;
    a.profileChoices.clear();
    a.newProfile.clear();
    a.profileProblem.clear();
    galleryOpen(a.state.gallery, a.state.fs, galleryDirectory(directory));
    connectServer(a.state);
}

// Declares the choice of the profile to open (pr/kit_profile.h).
void buildProfileChoice(Alchemy& a, PrLayoutNode root) {
    Array<PrStringView> names;
    for (const String& name : a.profileChoices)
        names.push(name.view());
    PrLayoutNode chooser = prKitProfileChooser(a.kit, root, {
        .key = prHashString("profiles", 0),
        .names = names.data(),
        .nameCount = names.count(),
        .newName = a.newProfile,
        .nameValid = profileNameValid,
        .nameHint = "Letters, digits, spaces, - and _.",
        .problem = a.profileProblem,
    });
    PrStringView text{};
    if (prKitTextChanged(a.kit, chooser, &text))
        a.newProfile = text;
    PrStringView chosen{};
    if (prKitProfileChosen(a.kit, chooser, &chosen))
        chooseProfile(a, chosen);
}

// Declares a round: the window's root, with the title bar's row, and the interface in its content, or the choice of a
// profile until one is open.
void build(void* context, PrUi*, const PrUiRound*) {
    Alchemy& a = alchemyOf(context);
    PrKitWindowParts parts = prKitWindow(a.kit, a.chrome);
    if (a.choosingProfile) {
        buildProfileChoice(a, parts.content);
        return;
    }
    buildTitleBarRow(a.kit, parts.titleBar, a.view, *a.commands);
    buildView(a.kit, parts.content, a.view, *a.commands);
}

// Applies what arrived since the last frame to the state before the build reads it, runs the UI's rounds, records the
// compositor's frame at the display's pixel ratio, and renders it into the window cleared to the scene's canvas color.
// Each window frame also ends a frame of the texture cache, and an animated image requests a frame for its next
// picture.
PrAppOutput frame(void* context, PrAppWindow* window, const PrAppFrame* f) {
    Alchemy& a = alchemyOf(context);
    // Until its device is ready, the window shows nothing of the application.
    if (!openGpu(a))
        return PrAppOutput{.settling = true};
    // Waits for the swap chain before building the frame, so that the frame reflects the latest input.
    prDrawDisplayPresenterWait(a.gpu.presenter);
    prTextureCacheSetTime(a.textures, f->time);
    double dt = !prClockTimeIsNone(a.lastTime) ? f->time - a.lastTime : 0;
    a.lastTime = f->time;
    pumpEvents(a.state, dt);
    imageCachePump(a.state.images);
    applyDimensions(a.state);
    noteVisit(a.state);
    prKitSetStudioPalette(a.kit, f->preferences.colorScheme);
    a.chrome = prKitWindowFromAppFrame(f, window, PrAppWindowDecoration_Custom);
    PrUiFrameDesc desc = prUiFrameDescFromAppFrame(f);
    prUiFrame(a.ui, &desc, build, &a);
    float ratio = f->display.pixelRatio;
    PrDrawPlay play{};
    PrColor16 canvas = prLayoutCompositorPlay(a.compositor, 0, prAffine2Scale(PrVec2{ratio, ratio}), a.player, &play);
    PrDrawDisplayPresentDesc present{
        .play = &play,
        .extent = prAppFrameTargetExtent(f),
        .clear = canvas,
        .display = f->display.color,
    };
    PrStatus presented = prDrawDisplayPresenterPresent(a.gpu.presenter, &present);
    // Ends the cache's frame. The trim may evict a texture that no frame drew since the previous trim and that nothing
    // else holds.
    prTextureCacheTrim(a.textures);
    PrAppOutput output = prUiOutput(a.ui);
    output.frameTime = prClockTimeEarliest(output.frameTime, prTextureCacheNextFrame(a.textures));
    // A frame whose pipelines compile shows the frame before, and the window asks for another.
    if (presented == PrStatus_Pending) {
        output.wantsFrame = true;
        output.settling = true;
    }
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

// Captures the window's next frame through its presenter, or answers with no pixels before it has one.
void capture(void* context, PrAppCapturedFn captured, void* capturedContext) {
    Alchemy& a = alchemyOf(context);
    if (a.gpu.presenter != nullptr)
        prDrawDisplayPresenterRequestCapture(a.gpu.presenter, captured, capturedContext);
    else
        captured(capturedContext, PrPixelView{});
}

// Creates the state's file system and services, and the host on the network, the texture cache on the services' pool,
// the system's fonts, the layout tree, the compositor, the UI context and the kit, and the window, whose first frame
// creates the GPU device. The context shows its portals in separate windows. The window asks for a profile, and Alchemy
// connects to the server once one opens.
bool start(void* context, PrApp* app) {
    Alchemy& a = alchemyOf(context);
    a.app = app;
    a.state.fs = prFileSystemCreate(PrFileBackend_Default);
    if (a.state.fs == nullptr) {
        printError("alchemy: the build has no file system\n");
        prAppExit(app, 1);
        return false;
    }
    a.clock = prAppClock(app);
    a.net = prNetCreate(PrNetBackend_Default, a.clock);
    a.state.compress = prCompressCodecSetCreateDefault();
    a.registry = prCommandRegistryCreate();
    PrAppHostDesc hostDesc{
        .app = app,
        .clock = a.clock,
        .name = "alchemy",
        .commands = a.registry,
        .net = a.net,
        .files = a.state.fs,
        .compress = a.state.compress,
    };
    a.host = prAppHostCreate(&hostDesc);
    a.tls = prTlsCreate(PrTlsBackend_Default, a.net);
    PrHttpDesc httpDesc{.net = a.net, .tls = a.tls};
    a.http = prHttpCreate(PrHttpBackend_Default, &httpDesc);
    PrWebSocketNetworkDesc socketDesc{.net = a.net, .tls = a.tls};
    a.websockets = prWebSocketNetworkCreate(PrWebSocketNetworkBackend_Default, &socketDesc);
    a.state.codec = prImageCodecSetCreateDefault(a.state.compress);
    a.state.pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 4);
    a.state.images = imageCacheCreate(a.state.pool, a.state.fs, a.state.codec, [&a] { wake(a); });
    a.state.client = comfyClientCreate({
        .net = a.net,
        .http = a.http,
        .websockets = a.websockets,
        .wake = [&a] { wake(a); },
    });
    viewInit(a.view);
    // If an image arrives after a frame was drawn without it, the cache wakes the application, and the Wake event
    // requests a frame.
    PrTextureCacheDesc texturesDesc = prTextureCacheDescDefault(nullptr);
    texturesDesc.tasks = a.state.pool;
    texturesDesc.arrived = [](void* PR_NULLABLE context) { prAppWake(static_cast<PrApp*>(context)); };
    texturesDesc.arrivedContext = a.app;
    a.textures = prTextureCacheCreate(&texturesDesc);
    // Alchemy uses only the system's fonts.
    a.system = prFontSystemCreate(PrFontSystemBackend_Default, a.state.fs);
    a.fonts = prFontSetCreate(nullptr);
    prFontSetSetSystem(a.fonts, a.system);
    a.shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    PrLayoutTreeDesc treeDesc{.shaper = a.shaper};
    a.tree = prLayoutTreeCreate(&treeDesc);
    // The compositor runs on the application's clock, whose time PrAppFrame::time carries.
    PrLayoutCompositorDesc compositorDesc{.clock = a.clock, .canvasFilled = true};
    a.compositor = prLayoutCompositorCreate(&compositorDesc);
    a.player = prLayoutPlayerCreate();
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
    if (prAppWindowCreate(app, &desc, &a.window) != PrStatus_Ok) {
        printError("alchemy: the window could not be created\n");
        prAppExit(app, 1);
        return false;
    }
    prAppWindowSetCapture(a.window, capture, &a);
    prUiSetWindow(a.ui, a.window);
    prAppWindowSetSemantics(a.window, prUiWindowSemantics, prUiWindowAct, a.ui);
    a.waking.store(a.app);
    a.shell.app = a.app;
    a.shell.window = a.window;
    a.shell.ui = a.ui;
    a.commands = commandsCreate(&a.shell, a.registry);
    // The profile named on the command line opens at once. Otherwise the window asks which, or for a new one, even if
    // there is one or none, since the chooser is where profiles are made.
    if (!a.profile.isEmpty())
        chooseProfile(a, a.profile);
    else
        askProfile(a, String());
    return true;
}

// Requests a frame of the window on a Wake event, which the network, the pool, the device's ready callback and the
// texture cache's arrival callback send. Alchemy launched again on the same profile brings this window forward instead.
void appEvent(void* context, PrApp*, const PrAppEvent* e) {
    Alchemy& a = alchemyOf(context);
    if (prAppHostEvent(a.host, e) || a.window == nullptr)
        return;
    if (e->kind == PrAppEventKind_Wake)
        prAppWindowRequestFrame(a.window);
    else if (e->kind == PrAppEventKind_Open)
        prAppWindowFocus(a.window);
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
    prAppHostDestroy(a.host);
    prNetDestroy(a.net);
    imageCacheDestroy(a.state.images);
    stateReset(a.state);
    // The gallery is closed, so another Alchemy may open the profile.
    prFileHandleClose(a.profileHeld);
    a.profileHeld = nullptr;
    prKitDestroy(a.kit);
    prUiDestroy(a.ui);
    prLayoutPlayerDestroy(a.player);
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
    prCommandRegistryDestroy(a.registry);
    prFileSystemDestroy(a.state.fs);
    a.state.fs = nullptr;
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    static Alchemy a;
    if (argc == 3 && PrStringView(argv[1]) == "--profile" && profileNameValid(argv[2])) {
        a.profile = argv[2];
    } else if (argc != 1) {
        printError("usage: alchemy [--profile <name>]\n");
        return 2;
    }
    String server = String::adopt(prEnvironmentVariable("ALCHEMY_SERVER"));
    if (!server.isEmpty())
        a.state.server = move(server);
    // Alchemy asks for Desktop windows, so that its menus, tooltips and dialogs show in windows of their own.
    PrAppOptions options = prAppOptionsDefault();
    options.windowModel = PrAppWindowModel_Desktop;
    // A launch that names no profile, or one already running, brings the running Alchemy's window forward. What keeps
    // two Alchemy processes off one profile is the profile's lock.
    String instance = a.profile.isEmpty() ? String("Alchemy") : format("Alchemy-{}", a.profile);
    options.singleInstance = instance.view();
    PrApp* app = prAppCreate(PrAppBackend_Default, &options);
    if (app == nullptr) {
        printError("alchemy: the build has no platform application\n");
        return 1;
    }
    return prAppRun(app, PrAppHandler{.context = &a, .start = start, .event = appEvent, .shutdown = shutdown});
}
