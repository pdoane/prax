// Scribe: Studio's text editor, in a window.
//
// main() runs the platform's application. Its callbacks create Scribe's window and what it renders with: the GPU
// device, a texture cache for the terminals' images and for color glyphs such as emoji, the layout tree and compositor,
// the UI context and the kit, and Scribe's interface, whose text is set in the window's monospace font.
//
// Usage: scribe [--debug program] [file | --diff old new]
//
// --diff shows the comparison of two files, each editable. --debug makes lldb-dap the debugger, which launches
// `program` (Debug > Start or Continue Debugging).

#include "pr/app.h"
#include "pr/app_host.h"
#include "pr/app_select.h"
#include "pr/command.h"
#include "pr/compress_select.h"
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
#include "pr/image_select.h"
#include "pr/kit.h"
#include "pr/kit_theme.h"
#include "pr/kit_window.h"
#include "pr/layout_compositor.h"
#include "pr/layout_tree.h"
#include "pr/net_select.h"
#include "pr/print.h"
#include "pr/resource_select.h"
#include "pr/string_view.h"
#include "pr/task.h"
#include "pr/task_select.h"
#include "pr/text.h"
#include "pr/text_font.h"
#include "pr/text_select.h"
#include "pr/texture_cache.h"
#include "pr/time.h"
#include "pr/ui.h"

#include "apps/scribe/scribe.h"

using namespace pr;
using namespace scribe;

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

// What the command line asks for, the editor that it opens, and everything main composes for its window. `pool` creates
// the GPU device, so that the window shows before the device is ready.
struct ScribeApp {
    Scribe scribe;
    PrStringView path;
    PrStringView compared;          // the old file of --diff
    PrStringView debuggee;          // the program of --debug
    bool diff = false;

    PrApp* app = nullptr;
    PrCommandRegistry* commands = nullptr;
    PrNet* PR_NULLABLE net = nullptr;           // only while automation is asked for
    PrAppHost* host = nullptr;
    PrFileSystem* PR_NULLABLE files = nullptr;
    PrClock* PR_NULLABLE clock = nullptr;
    PrResources* PR_NULLABLE resources = nullptr;
    PrAppWindow* PR_NULLABLE window = nullptr;
    PrTaskPool* PR_NULLABLE pool = nullptr;
    PrCompressCodecSet* PR_NULLABLE compress = nullptr;
    PrImageCodecSet* PR_NULLABLE images = nullptr;
    PrFontSet* PR_NULLABLE fonts = nullptr;
    PrFontSystem* PR_NULLABLE system = nullptr;
    PrTextShaper* shaper = nullptr;
    PrLayoutTree* tree = nullptr;
    PrLayoutCompositor* compositor = nullptr;
    PrLayoutPlayer* player = nullptr;
    PrUi* ui = nullptr;
    PrKit* kit = nullptr;
    PrTextureCache* textures = nullptr;
    PrDrawGlyphDecoderSet* glyphs = nullptr;
    Gpu gpu;
    PrVec2 extent{};                // the viewport extent of the last frame, in px
};

ScribeApp& appOf(void* context) {
    return *static_cast<ScribeApp*>(context);
}

// Prints `message` and stops the application with a failure.
void fail(ScribeApp& r, PrStringView message) {
    printError("scribe: {}\n", message);
    prAppExit(r.app, 1);
}

// Detaches the texture cache from the device, then destroys the device and every object created on it.
void closeGpu(ScribeApp& r) {
    prTextureCacheSetDevice(r.textures, nullptr);
    prDrawDisplayPresenterDestroy(r.gpu.presenter);
    prDrawDisplayDestroy(r.gpu.display);
    prDrawRendererDestroy(r.gpu.renderer);
    prGpuDeviceDestroy(r.gpu.device);
    r.gpu = Gpu{};
}

// Returns true if the window can render. Creates the device on the pool if there is none, or replaces a lost one. Once
// the device is ready, creates the renderer, the display shader and the presenter, and attaches the texture cache. The
// device's ready callback wakes the application, whose Wake event requests a frame. A device that fails before the
// window rendered with it, or that cannot render to the window, stops the application.
bool openGpu(ScribeApp& r) {
    Gpu& gpu = r.gpu;
    if (gpu.device != nullptr && prGpuDeviceIsReady(gpu.device) && prGpuDeviceIsLost(gpu.device)) {
        if (gpu.presenter == nullptr) {
            fail(r, "no GPU device to render with");
            return false;
        }
        closeGpu(r);
    }
    if (gpu.device == nullptr) {
        PrGpuDeviceOptions options = prGpuDeviceOptionsDefault();
        options.pool = r.pool;
        options.ready = [](void* PR_NULLABLE context, PrGpuDevice*) { prAppWake(static_cast<PrApp*>(context)); };
        options.readyContext = r.app;
        gpu.device = prGpuDeviceCreate(PrGpuBackend_Default, &options);
        if (gpu.device == nullptr) {
            fail(r, "no GPU device to render with");
            return false;
        }
    }
    if (!prGpuDeviceIsReady(gpu.device) || prGpuDeviceIsLost(gpu.device))
        return false;
    if (gpu.presenter != nullptr)
        return true;
    if (gpu.renderer == nullptr) {
        PrDrawRendererOptions options = prDrawRendererOptionsDefault();
        options.glyphDecoders = r.glyphs;
        PrStatus created = prDrawRendererCreateForDevice(gpu.device, &options, &gpu.renderer);
        if (created != PrStatus_Ok) {
            fail(r, "the GPU device has no renderer");
            return false;
        }
        gpu.display = prDrawDisplayCreate(gpu.device);
        prTextureCacheSetDevice(r.textures, gpu.device);
    }
    PrDrawDisplayPresenterDesc desc{
        .renderer = gpu.renderer,
        .display = gpu.display,
        .surface = prAppWindowSurface(r.window),
        .swapChain = {.intent = PrGpuSwapChainIntent_Sdr},
    };
    PrStatus status = prDrawDisplayPresenterCreate(&desc, &gpu.presenter);
    if (status == PrStatus_NotSupported)
        fail(r, "the GPU device cannot render to the window");
    return status == PrStatus_Ok;
}

// Declares a round: the window's root, and Scribe in its content.
void build(void* context, PrUi*, const PrUiRound*) {
    ScribeApp& r = appOf(context);
    buildScribe(r.scribe, prKitWindow(r.kit, {}).content, r.extent);
}

// Runs the UI's rounds, records the compositor's frame at the display's pixel ratio, and renders it into the window
// cleared to the scene's canvas color. Each window frame is also a frame of the texture cache, and an animated image
// requests a frame for its next picture.
PrAppOutput frame(void* context, PrAppWindow*, const PrAppFrame* f) {
    ScribeApp& r = appOf(context);
    // Until its device is ready, the window shows nothing of the application.
    if (!openGpu(r))
        return PrAppOutput{.settling = true};
    // Waits for the swap chain before building the frame, so that the frame reflects the latest input.
    prDrawDisplayPresenterWait(r.gpu.presenter);
    prTextureCacheSetTime(r.textures, f->time);
    prKitSetStudioPalette(r.kit, f->preferences.colorScheme);
    r.extent = f->extent;
    PrUiFrameDesc desc = prUiFrameDescFromAppFrame(f);
    prUiFrame(r.ui, &desc, build, &r);
    if (afterLayout(r.scribe))
        prUiRequestFrame(r.ui);
    float ratio = f->display.pixelRatio;
    PrDrawPlay play{};
    PrColor16 canvas = prLayoutCompositorPlay(r.compositor, 0, prAffine2Scale(PrVec2{ratio, ratio}), r.player, &play);
    PrDrawDisplayPresentDesc present{
        .play = &play,
        .extent = prAppFrameTargetExtent(f),
        .clear = canvas,
        .display = f->display.color,
    };
    PrStatus presented = prDrawDisplayPresenterPresent(r.gpu.presenter, &present);
    // Ends the cache's frame. The trim may evict a texture that no frame drew since the previous trim and that nothing
    // else holds.
    prTextureCacheTrim(r.textures);
    PrAppOutput output = prUiOutput(r.ui);
    output.frameTime = prClockTimeEarliest(output.frameTime, prTextureCacheNextFrame(r.textures));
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

// Passes the event to the UI context. A request to close the window stops Scribe.
void event(void* context, PrAppWindow* window, const PrAppEvent* e) {
    ScribeApp& r = appOf(context);
    if (e->kind == PrAppEventKind_CloseRequested) {
        prAppStop(r.app);
        return;
    }
    prUiPushEvent(r.ui, kPrUiViewportMain, e);
    prAppWindowRequestFrame(window);
}

// Captures the window's next frame through its presenter, or answers with no pixels before it has one.
void capture(void* context, PrAppCapturedFn captured, void* capturedContext) {
    PrDrawDisplayPresenter* presenter = static_cast<ScribeApp*>(context)->gpu.presenter;
    if (presenter != nullptr)
        prDrawDisplayPresenterRequestCapture(presenter, captured, capturedContext);
    else
        captured(capturedContext, PrPixelView{});
}

// Creates the file system and the resources, the host, the pool, the texture cache, the codecs, the fonts and the glyph
// decoder, the layout tree, the compositor, the UI context, the kit, and the editor in the monospace font. Opens the
// command line's documents and creates the window, whose first frame creates the GPU device. Returns false if a
// document cannot be read.
bool start(void* context, PrApp* app) {
    ScribeApp& r = appOf(context);
    r.app = app;
    r.files = prFileSystemCreate(PrFileBackend_Default);
    if (r.files == nullptr) {
        printError("scribe: the build has no file system\n");
        prAppExit(app, 1);
        return false;
    }
    r.clock = prAppClock(app);
    r.resources = prResourcesCreate(PrResourceBackend_Default);
    if (r.resources == nullptr) {
        printError("scribe: the program has no resources\n");
        prAppExit(app, 1);
        return false;
    }
    r.compress = prCompressCodecSetCreateDefault();
    r.commands = prCommandRegistryCreate();
    r.net = prAppHostAutomationRequested() ? prNetCreate(PrNetBackend_Default, r.clock) : nullptr;
    PrAppHostDesc hostDesc{
        .app = app,
        .clock = r.clock,
        .name = "scribe",
        .commands = r.commands,
        .net = r.net,
        .files = r.files,
        .compress = r.compress,
    };
    r.host = prAppHostCreate(&hostDesc);
    r.pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 1);
    // If an image arrives after a frame was drawn without it, the cache wakes the application, and the Wake event
    // requests a frame.
    PrTextureCacheDesc texturesDesc = prTextureCacheDescDefault(nullptr);
    texturesDesc.arrived = [](void* PR_NULLABLE context) { prAppWake(static_cast<PrApp*>(context)); };
    texturesDesc.arrivedContext = r.app;
    r.textures = prTextureCacheCreate(&texturesDesc);
    // The program decodes every format that Prax has.
    r.images = r.compress != nullptr ? prImageCodecSetCreateDefault(r.compress) : nullptr;
    // The text is set in Noto Sans Mono, and the terminal adds icons from Nerd Fonts. Everything else uses the system's
    // fonts.
    r.fonts = prFontSetCreate(nullptr);
    const PrFontBundle bundles[] = {PrFontBundle_NotoMono, PrFontBundle_NerdFontSymbols};
    if (prFontBundleInstall(r.fonts, r.resources, bundles, uint32_t(countOf(bundles))) == 0) {
        printError("scribe: the font bundles among its resources could not be installed\n");
        prAppExit(r.app, 1);
        return false;
    }
    r.system = prFontSystemCreate(PrFontSystemBackend_Default, r.files);
    prFontSetSetSystem(r.fonts, r.system);
    PrDrawGlyphDecoder* decoders[] = {
        prDrawGlyphSvgCreate(r.compress, r.textures),
        prDrawGlyphBitmapCreate(r.images, r.textures),
    };
    r.glyphs = prDrawGlyphDecoderSetCreate(decoders, 2);
    r.shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    PrLayoutTreeDesc treeDesc{.shaper = r.shaper};
    r.tree = prLayoutTreeCreate(&treeDesc);
    // The compositor runs on the application's clock, whose time PrAppFrame::time carries.
    PrLayoutCompositorDesc compositorDesc{.clock = r.clock, .canvasFilled = true};
    r.compositor = prLayoutCompositorCreate(&compositorDesc);
    r.player = prLayoutPlayerCreate();
    PrUiDesc uiDesc{.tree = r.tree, .compositor = r.compositor};
    r.ui = prUiCreate(&uiDesc);
    PrKitTheme theme = prKitThemeStudio(PrKitThemeVariant_Dark, r.fonts);
    r.kit = prKitCreate(r.ui, &theme);
    prKitSetTextures(r.kit, r.textures);
    Scribe& s = r.scribe;
    PrFontFamily mono{.generic = PrFontGeneric_Monospace};
    PrFontStyle style = prFontStyleDefault();
    style.size = 13;
    PrTextFontDesc font{.set = r.fonts, .families = &mono, .familyCount = 1, .style = style};
    s.font = prTextFontCreate(&font);
    s.fonts = r.fonts;
    s.shaper = r.shaper;
    s.kit = r.kit;
    s.ui = r.ui;
    s.app = r.app;
    s.clock = r.clock;
    s.commands = r.commands;
    s.fs = r.files;
    openEditor(s);
    if (!r.debuggee.isEmpty())
        setDebuggee(s, r.debuggee);
    bool opened = r.diff ? openDiff(s, r.compared, r.path) : openDocument(s, r.path);
    if (!opened && r.diff)
        printError("scribe: cannot read {} or {}\n", r.compared, r.path);
    else if (!opened)
        printError("scribe: cannot read {}\n", r.path);
    if (!opened) {
        prAppExit(r.app, 1);
        return false;
    }
    PrAppWindowDesc desc{
        .title = "Scribe",
        .extent = {1200, 900},
        .handler = {.context = &r, .open = open, .frame = frame, .event = event},
    };
    if (prAppWindowCreate(app, &desc, &r.window) != PrStatus_Ok) {
        printError("scribe: the window could not be created\n");
        prAppExit(r.app, 1);
        return false;
    }
    prAppWindowSetCapture(r.window, capture, &r);
    prUiSetWindow(r.ui, r.window);
    prAppWindowSetSemantics(r.window, prUiWindowSemantics, prUiWindowAct, r.ui);
    return true;
}

// Passes the application's events to Scribe. A Wake event, which the device, the texture cache or a terminal sends,
// requests a frame.
void appEvent(void* context, PrApp*, const PrAppEvent* e) {
    ScribeApp& r = appOf(context);
    if (prAppHostEvent(r.host, e))
        return;
    handleEvent(r.scribe, *e);
    if (e->kind == PrAppEventKind_Wake && r.window != nullptr)
        prAppWindowRequestFrame(r.window);
}

// Destroys what start and the frames created, in reverse order of creation. The device goes first, because nothing else
// holds its objects.
void shutdown(void* context, PrApp*) {
    ScribeApp& r = appOf(context);
    closeGpu(r);
    if (r.scribe.editor != nullptr)
        closeEditor(r.scribe);
    prTextFontRelease(r.scribe.font);
    prKitDestroy(r.kit);
    prUiDestroy(r.ui);
    prAppWindowDestroy(r.window);
    r.window = nullptr;
    prLayoutPlayerDestroy(r.player);
    prLayoutCompositorDestroy(r.compositor);
    prLayoutTreeDestroy(r.tree);
    prTextShaperDestroy(r.shaper);
    prDrawGlyphDecoderSetDestroy(r.glyphs);
    prFontSetDestroy(r.fonts);
    prFontSystemDestroy(r.system);
    prTextureCacheDestroy(r.textures);
    prImageCodecSetDestroy(r.images);
    prTaskPoolDestroy(r.pool);
    prAppHostDestroy(r.host);
    prCompressCodecSetDestroy(r.compress);
    prNetDestroy(r.net);
    prCommandRegistryDestroy(r.commands);
    prResourcesDestroy(r.resources);
    prFileSystemDestroy(r.files);
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    static ScribeApp r;
    for (int i = 1; i < argc; ++i) {
        PrStringView argument = argv[i];
        if (argument == "--debug" && i + 1 < argc) {
            r.debuggee = argv[++i];
        } else if (argument == "--diff" && i + 2 < argc) {
            r.diff = true;
            r.compared = argv[++i];
            r.path = argv[++i];
        } else if (r.path.isEmpty()) {
            r.path = argument;
        } else {
            printError("usage: scribe [--debug program] [file | --diff old new]\n");
            return 2;
        }
    }
    PrApp* app = prAppCreate(PrAppBackend_Default, nullptr);
    if (app == nullptr) {
        printError("scribe: the build has no platform application\n");
        return 1;
    }
    return prAppRun(app, PrAppHandler{.context = &r, .start = start, .event = appEvent, .shutdown = shutdown});
}
