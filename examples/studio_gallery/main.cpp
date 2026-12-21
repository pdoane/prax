// The Studio Kit gallery: every widget of Studio Kit, live, in a window of the platform.
//
// main() runs the platform's application. Its callbacks create the window and what the gallery renders with: the GPU
// device, the texture cache that the gallery's images realize in, the layout tree and compositor, the UI context and
// the kit, and the fonts that the gallery carries. The kit uses the palette that the gallery selects, or the one for
// the user's color scheme. The swap chain asks for HDR, so that the color pickers can show colors outside sRGB.

#include "pr/app.h"
#include "pr/app_host.h"
#include "pr/app_select.h"
#include "pr/command.h"
#include "pr/compress_select.h"
#include "pr/count_of.h"
#include "pr/draw_display.h"
#include "pr/draw_renderer.h"
#include "pr/draw_select.h"
#include "pr/file.h"
#include "pr/file_select.h"
#include "pr/font_bundle.h"
#include "pr/font_set.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/kit.h"
#include "pr/kit_theme.h"
#include "pr/kit_window.h"
#include "pr/layout_compositor.h"
#include "pr/layout_tree.h"
#include "pr/net_select.h"
#include "pr/print.h"
#include "pr/resource_select.h"
#include "pr/task.h"
#include "pr/task_select.h"
#include "pr/text.h"
#include "pr/text_select.h"
#include "pr/texture_cache.h"
#include "pr/ui.h"

#include "examples/studio_gallery/gallery_view.h"

using namespace gallery;
using namespace pr;

namespace {

// The GPU objects that the window renders with: the device, its renderer, the display shader and the window's
// presenter. They are created once the device is ready. If the device is lost, all of them are destroyed and created
// again on a new device. The texture cache realizes textures on the device while the device exists.
struct Gpu {
    PrGpuDevice* PR_NULLABLE device = nullptr;
    PrDrawRenderer* PR_NULLABLE renderer = nullptr;
    PrDrawDisplay* PR_NULLABLE display = nullptr;
    PrDrawDisplayPresenter* PR_NULLABLE presenter = nullptr;
};

// The gallery's state and everything main composes for its window. `pool` creates the GPU device, so that the window
// shows before the device is ready.
struct Gallery {
    GalleryState state;
    PrApp* app = nullptr;
    PrCommandRegistry* commands = nullptr;
    PrNet* PR_NULLABLE net = nullptr;           // only while automation is asked for
    PrCompressCodecSet* compress = nullptr;
    PrAppHost* host = nullptr;
    PrFileSystem* PR_NULLABLE files = nullptr;
    PrClock* PR_NULLABLE clock = nullptr;
    PrResources* PR_NULLABLE resources = nullptr;
    PrAppWindow* PR_NULLABLE window = nullptr;
    PrTaskPool* PR_NULLABLE pool = nullptr;
    PrFontSet* PR_NULLABLE fonts = nullptr;
    PrTextShaper* shaper = nullptr;
    PrLayoutTree* tree = nullptr;
    PrLayoutCompositor* compositor = nullptr;
    PrLayoutPlayer* player = nullptr;
    PrUi* ui = nullptr;
    PrKit* kit = nullptr;
    PrTextureCache* PR_NULLABLE textures = nullptr;
    Gpu gpu;
};

Gallery& galleryOf(void* context) {
    return *static_cast<Gallery*>(context);
}

// Prints `message` and stops the application with a failure.
void fail(Gallery& g, PrStringView message) {
    printError("studio_gallery: {}\n", message);
    prAppExit(g.app, 1);
}

// Detaches the texture cache from the device, then destroys the device and every object created on it.
void closeGpu(Gallery& g) {
    prTextureCacheSetDevice(g.textures, nullptr);
    prDrawDisplayPresenterDestroy(g.gpu.presenter);
    prDrawDisplayDestroy(g.gpu.display);
    prDrawRendererDestroy(g.gpu.renderer);
    prGpuDeviceDestroy(g.gpu.device);
    g.gpu = Gpu{};
}

// Returns true if the window can render. Creates the device on the pool if there is none, or replaces a lost one. Once
// the device is ready, creates the renderer, the display shader and the presenter, and attaches the texture cache. The
// device's ready callback wakes the application, whose Wake event requests a frame. A device that fails before the
// window rendered with it, or that cannot render to the window, stops the application.
bool openGpu(Gallery& g) {
    Gpu& gpu = g.gpu;
    if (gpu.device != nullptr && prGpuDeviceIsReady(gpu.device) && prGpuDeviceIsLost(gpu.device)) {
        if (gpu.presenter == nullptr) {
            fail(g, "no GPU device to render with");
            return false;
        }
        closeGpu(g);
    }
    if (gpu.device == nullptr) {
        PrGpuDeviceOptions options = prGpuDeviceOptionsDefault();
        options.pool = g.pool;
        options.ready = [](void* PR_NULLABLE context, PrGpuDevice*) { prAppWake(static_cast<PrApp*>(context)); };
        options.readyContext = g.app;
        gpu.device = prGpuDeviceCreate(PrGpuBackend_Default, &options);
        if (gpu.device == nullptr) {
            fail(g, "no GPU device to render with");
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
            fail(g, "the GPU device has no renderer");
            return false;
        }
        gpu.display = prDrawDisplayCreate(gpu.device);
        prTextureCacheSetDevice(g.textures, gpu.device);
    }
    PrDrawDisplayPresenterDesc desc{
        .renderer = gpu.renderer,
        .display = gpu.display,
        .surface = prAppWindowSurface(g.window),
        .swapChain = {.intent = PrGpuSwapChainIntent_Hdr},
    };
    PrStatus status = prDrawDisplayPresenterCreate(&desc, &gpu.presenter);
    if (status == PrStatus_NotSupported)
        fail(g, "the GPU device cannot render to the window");
    return status == PrStatus_Ok;
}

// Declares a round: the window's root, and the gallery in its content.
void build(void* context, PrUi*, const PrUiRound*) {
    Gallery& g = galleryOf(context);
    buildGallery(g.kit, prKitWindow(g.kit, {}).content, g.state);
}

// Sets the palette of the theme that the gallery chose, or of the user's color scheme.
void setPalette(Gallery& g, PrAppColorScheme scheme) {
    switch (g.state.theme) {
        case GalleryTheme_Dark: scheme = PrAppColorScheme_Dark; break;
        case GalleryTheme_Light: scheme = PrAppColorScheme_Light; break;
        default: break;
    }
    prKitSetStudioPalette(g.kit, scheme);
}

// Runs the UI's rounds, records the compositor's frame at the display's pixel ratio, and renders it into the window
// cleared to the scene's canvas color. Each window frame is also a frame of the texture cache, and an animated image
// requests a frame for its next picture.
PrAppOutput frame(void* context, PrAppWindow*, const PrAppFrame* f) {
    Gallery& g = galleryOf(context);
    // Until its device is ready, the window shows nothing of the application.
    if (!openGpu(g))
        return PrAppOutput{.settling = true};
    // Waits for the swap chain before building the frame, so that the frame reflects the latest input.
    prDrawDisplayPresenterWait(g.gpu.presenter);
    prTextureCacheSetTime(g.textures, f->time);
    setPalette(g, f->preferences.colorScheme);
    PrUiFrameDesc desc = prUiFrameDescFromAppFrame(f);
    prUiFrame(g.ui, &desc, build, &g);
    float ratio = f->display.pixelRatio;
    PrDrawPlay play{};
    PrColor16 canvas = prLayoutCompositorPlay(g.compositor, 0, prAffine2Scale(PrVec2{ratio, ratio}), g.player, &play);
    PrDrawDisplayPresentDesc present{
        .play = &play,
        .extent = prAppFrameTargetExtent(f),
        .clear = canvas,
        .display = f->display.color,
    };
    PrStatus presented = prDrawDisplayPresenterPresent(g.gpu.presenter, &present);
    // Ends the cache's frame. The trim may evict a texture that no frame drew since the previous trim and that nothing
    // else holds.
    prTextureCacheTrim(g.textures);
    PrAppOutput output = prUiOutput(g.ui);
    output.frameTime = prClockTimeEarliest(output.frameTime, prTextureCacheNextFrame(g.textures));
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

// Passes the event to the UI context. A request to close the window stops the gallery.
void event(void* context, PrAppWindow* window, const PrAppEvent* e) {
    Gallery& g = galleryOf(context);
    if (e->kind == PrAppEventKind_CloseRequested) {
        prAppStop(g.app);
        return;
    }
    prUiPushEvent(g.ui, kPrUiViewportMain, e);
    prAppWindowRequestFrame(window);
}

// Captures the window's next frame through its presenter, or answers with no pixels before it has one.
void capture(void* context, PrAppCapturedFn captured, void* capturedContext) {
    PrDrawDisplayPresenter* presenter = static_cast<Gallery*>(context)->gpu.presenter;
    if (presenter != nullptr)
        prDrawDisplayPresenterRequestCapture(presenter, captured, capturedContext);
    else
        captured(capturedContext, PrPixelView{});
}

// Creates the file system and the resources, the host, the pool, the texture cache, the fonts, the layout tree, the
// compositor, the UI context and the kit that the gallery builds in, and the window, whose first frame creates the GPU
// device.
bool start(void* context, PrApp* app) {
    Gallery& g = galleryOf(context);
    g.app = app;
    g.files = prFileSystemCreate(PrFileBackend_Default);
    if (g.files == nullptr) {
        printError("studio_gallery: the build has no file system\n");
        prAppExit(app, 1);
        return false;
    }
    g.clock = prAppClock(app);
    g.resources = prResourcesCreate(PrResourceBackend_Default);
    if (g.resources == nullptr) {
        printError("studio_gallery: the program has no resources\n");
        prAppExit(app, 1);
        return false;
    }
    g.commands = prCommandRegistryCreate();
    g.net = prAppHostAutomationRequested() ? prNetCreate(PrNetBackend_Default, g.clock) : nullptr;
    g.compress = prCompressCodecSetCreateDefault();
    PrAppHostDesc hostDesc{
        .app = app,
        .clock = g.clock,
        .name = "studio_gallery",
        .commands = g.commands,
        .net = g.net,
        .files = g.files,
        .compress = g.compress,
    };
    g.host = prAppHostCreate(&hostDesc);
    g.pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 1);
    // If an image arrives after a frame was drawn without it, the cache wakes the application, and the Wake event
    // requests a frame.
    PrTextureCacheDesc texturesDesc = prTextureCacheDescDefault(nullptr);
    texturesDesc.arrived = [](void* PR_NULLABLE context) { prAppWake(static_cast<PrApp*>(context)); };
    texturesDesc.arrivedContext = g.app;
    g.textures = prTextureCacheCreate(&texturesDesc);
    g.fonts = prFontSetCreate(nullptr);
    const PrFontBundle bundles[] = {PrFontBundle_Complete};
    if (prFontBundleInstall(g.fonts, g.resources, bundles, uint32_t(countOf(bundles))) == 0) {
        printError("studio_gallery: the font bundles among its resources could not be installed\n");
        prAppExit(g.app, 1);
        return false;
    }
    g.shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    PrLayoutTreeDesc treeDesc{.shaper = g.shaper};
    g.tree = prLayoutTreeCreate(&treeDesc);
    // The compositor runs on the application's clock, whose time PrAppFrame::time carries.
    PrLayoutCompositorDesc compositorDesc{.clock = g.clock, .canvasFilled = true};
    g.compositor = prLayoutCompositorCreate(&compositorDesc);
    g.player = prLayoutPlayerCreate();
    PrUiDesc uiDesc{.tree = g.tree, .compositor = g.compositor};
    g.ui = prUiCreate(&uiDesc);
    PrKitTheme theme = prKitThemeStudio(PrKitThemeVariant_Dark, g.fonts);
    g.kit = prKitCreate(g.ui, &theme);
    prKitSetTextures(g.kit, g.textures);
    PrAppWindowDesc desc{
        .title = "Studio Kit Gallery",
        .extent = {1440, 900},
        .handler = {.context = &g, .open = open, .frame = frame, .event = event},
    };
    if (prAppWindowCreate(app, &desc, &g.window) != PrStatus_Ok) {
        printError("studio_gallery: the window could not be created\n");
        prAppExit(g.app, 1);
        return false;
    }
    prAppWindowSetCapture(g.window, capture, &g);
    prUiSetWindow(g.ui, g.window);
    prAppWindowSetSemantics(g.window, prUiWindowSemantics, prUiWindowAct, g.ui);
    return true;
}

// Requests a frame of the window on a Wake event, which the device's ready callback and the texture cache's arrival
// callback send.
void wake(void* context, PrApp*, const PrAppEvent* e) {
    Gallery& g = galleryOf(context);
    if (prAppHostEvent(g.host, e))
        return;
    if (e->kind == PrAppEventKind_Wake && g.window != nullptr)
        prAppWindowRequestFrame(g.window);
}

// Destroys what start and the frames created, in reverse order of creation. The device goes first, because nothing else
// holds its objects.
void shutdown(void* context, PrApp*) {
    Gallery& g = galleryOf(context);
    closeGpu(g);
    prKitDestroy(g.kit);
    prUiDestroy(g.ui);
    prAppWindowDestroy(g.window);
    prLayoutPlayerDestroy(g.player);
    prLayoutCompositorDestroy(g.compositor);
    prLayoutTreeDestroy(g.tree);
    prTextShaperDestroy(g.shaper);
    prFontSetDestroy(g.fonts);
    prTextureCacheDestroy(g.textures);
    prTaskPoolDestroy(g.pool);
    prAppHostDestroy(g.host);
    prCompressCodecSetDestroy(g.compress);
    prNetDestroy(g.net);
    prCommandRegistryDestroy(g.commands);
    prResourcesDestroy(g.resources);
    prFileSystemDestroy(g.files);
}

} // namespace

int main() {
    prCrashHandler();
    static Gallery g;
    PrApp* app = prAppCreate(PrAppBackend_Default, nullptr);
    if (app == nullptr) {
        printError("studio_gallery: the build has no platform application\n");
        return 1;
    }
    return prAppRun(app, PrAppHandler{.context = &g, .start = start, .event = wake, .shutdown = shutdown});
}
