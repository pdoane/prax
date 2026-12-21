// The crossword: clued answers to fill in a grid, in a window of the platform.
//
// main() runs the platform's application. Its callbacks create the window and what the game renders with: the GPU
// device, the layout tree and compositor, the UI context and the kit, and the fonts. The game uses the system's fonts,
// or the font that it packages if the platform has none, as on the web.

#include "pr/app.h"
#include "pr/app_host.h"
#include "pr/app_select.h"
#include "pr/array.h"
#include "pr/blob.h"
#include "pr/command.h"
#include "pr/compress_select.h"
#include "pr/construct.h"
#include "pr/draw_display.h"
#include "pr/draw_renderer.h"
#include "pr/draw_select.h"
#include "pr/file.h"
#include "pr/file_select.h"
#include "pr/font.h"
#include "pr/font_select.h"
#include "pr/font_set.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/integer.h"
#include "pr/kit.h"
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
#include "pr/ui.h"

#include "examples/crossword/crossword_view.h"
#include "examples/crossword/puzzles.h"

using namespace crossword;
using namespace pr;

namespace {

// The font that the game packages (examples/CMakeLists.txt), and its family.
constexpr PrStringView kPackagedFont = "font_bundle/NotoSans[wdth,wght].ttf";
constexpr PrStringView kPackagedFamily = "Noto Sans";

// The GPU objects that the window renders with: the device, its renderer, the display shader and the window's
// presenter. They are created once the device is ready. If the device is lost, all of them are destroyed and created
// again on a new device. Nothing else holds objects of the device.
struct Gpu {
    PrGpuDevice* PR_NULLABLE device = nullptr;
    PrDrawRenderer* PR_NULLABLE renderer = nullptr;
    PrDrawDisplay* PR_NULLABLE display = nullptr;
    PrDrawDisplayPresenter* PR_NULLABLE presenter = nullptr;
};

// The game's state and everything main composes for its window. `pool` creates the GPU device, so that the window shows
// before the device is ready.
struct Crossword {
    CrosswordState state{.coins = 172, .streak = 1};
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
    PrFontSet* fonts = nullptr;
    PrFontSystem* PR_NULLABLE system = nullptr;
    PrTextShaper* shaper = nullptr;
    UiResources* uiResources = nullptr;
    PrLayoutTree* tree = nullptr;
    PrLayoutCompositor* compositor = nullptr;
    PrLayoutPlayer* player = nullptr;
    PrUi* ui = nullptr;
    PrKit* kit = nullptr;
    UiBuilder* builder = nullptr;
    Gpu gpu;
    PrVec2 extent{};                // the viewport extent of the last frame, in px
};

Crossword& crosswordOf(void* context) {
    return *static_cast<Crossword*>(context);
}

// Prints `message` and stops the application with a failure.
void fail(Crossword& c, PrStringView message) {
    printError("crossword: {}\n", message);
    prAppExit(c.app, 1);
}

// Gives `fonts` the system's fonts, whose files are of `files`, and returns the font system. If the platform has no
// font system, as on the web, adds the packaged font of `resources` as the system-ui family and returns null.
PrFontSystem* PR_NULLABLE useFonts(PrFontSet* fonts, PrFileSystem* files, PrResources* PR_NULLABLE resources) {
    PrFontSystem* system = prFontSystemCreate(PrFontSystemBackend_Default, files);
    if (system != nullptr) {
        prFontSetSetSystem(fonts, system);
        return system;
    }
    const PrBlob* resource = resources != nullptr ? prResourcesOpen(resources, kPackagedFont) : nullptr;
    const PrFont* font = nullptr;
    if (resource != nullptr && prFontCreate(resource, 0, nullptr, &font) == PrStatus_Ok) {
        PrFontFaceDescriptor descriptor = prFontFaceDescriptorDefault();
        prFontSetAdd(fonts, &descriptor, font);
        prFontRelease(font);
        prFontSetSetGeneric(fonts, PrFontGeneric_SystemUi, kPackagedFamily);
    }
    prBlobRelease(resource);
    return nullptr;
}

// Destroys the device and every object created on it.
void closeGpu(Gpu& gpu) {
    prDrawDisplayPresenterDestroy(gpu.presenter);
    prDrawDisplayDestroy(gpu.display);
    prDrawRendererDestroy(gpu.renderer);
    prGpuDeviceDestroy(gpu.device);
    gpu = Gpu{};
}

// Returns true if the window can render. Creates the device on the pool if there is none, or replaces a lost one. Once
// the device is ready, creates the renderer, the display shader and the presenter. The device's ready callback wakes
// the application, whose Wake event requests a frame. A device that fails before the window rendered with it, or that
// cannot render to the window, stops the application.
bool openGpu(Crossword& c) {
    Gpu& gpu = c.gpu;
    if (gpu.device != nullptr && prGpuDeviceIsReady(gpu.device) && prGpuDeviceIsLost(gpu.device)) {
        if (gpu.presenter == nullptr) {
            fail(c, "no GPU device to render with");
            return false;
        }
        closeGpu(gpu);
    }
    if (gpu.device == nullptr) {
        PrGpuDeviceOptions options = prGpuDeviceOptionsDefault();
        options.pool = c.pool;
        options.ready = [](void* PR_NULLABLE context, PrGpuDevice*) { prAppWake(static_cast<PrApp*>(context)); };
        options.readyContext = c.app;
        gpu.device = prGpuDeviceCreate(PrGpuBackend_Default, &options);
        if (gpu.device == nullptr) {
            fail(c, "no GPU device to render with");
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
            fail(c, "the GPU device has no renderer");
            return false;
        }
        gpu.display = prDrawDisplayCreate(gpu.device);
    }
    PrDrawDisplayPresenterDesc desc{
        .renderer = gpu.renderer,
        .display = gpu.display,
        .surface = prAppWindowSurface(c.window),
        .swapChain = {.intent = PrGpuSwapChainIntent_Sdr},
    };
    PrStatus status = prDrawDisplayPresenterCreate(&desc, &gpu.presenter);
    if (status == PrStatus_NotSupported)
        fail(c, "the GPU device cannot render to the window");
    return status == PrStatus_Ok;
}

// Declares a round: the window's root, and the game's view in its content.
void build(void* context, PrUi*, const PrUiRound*) {
    Crossword& c = crosswordOf(context);
    PrKitWindowParts parts = prKitWindow(c.kit, {});
    buildCrossword(c.state, *c.builder, parts.content, c.extent);
}

// Runs the UI's rounds, records the compositor's frame at the display's pixel ratio, and renders it into the window
// cleared to the scene's canvas color.
PrAppOutput frame(void* context, PrAppWindow*, const PrAppFrame* f) {
    Crossword& c = crosswordOf(context);
    // Until its device is ready, the window shows nothing of the application.
    if (!openGpu(c))
        return PrAppOutput{.settling = true};
    // Waits for the swap chain before building the frame, so that the frame reflects the latest input.
    prDrawDisplayPresenterWait(c.gpu.presenter);
    prKitSetStudioPalette(c.kit, f->preferences.colorScheme);
    c.extent = f->extent;
    PrUiFrameDesc desc = prUiFrameDescFromAppFrame(f);
    prUiFrame(c.ui, &desc, build, &c);
    float ratio = f->display.pixelRatio;
    PrDrawPlay play{};
    PrColor16 canvas = prLayoutCompositorPlay(c.compositor, 0, prAffine2Scale(PrVec2{ratio, ratio}), c.player, &play);
    PrDrawDisplayPresentDesc present{
        .play = &play,
        .extent = prAppFrameTargetExtent(f),
        .clear = canvas,
        .display = f->display.color,
    };
    PrStatus presented = prDrawDisplayPresenterPresent(c.gpu.presenter, &present);
    PrAppOutput output = prUiOutput(c.ui);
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

// Passes the event to the UI context. A request to close the window stops the game.
void event(void* context, PrAppWindow* window, const PrAppEvent* e) {
    Crossword& c = crosswordOf(context);
    if (e->kind == PrAppEventKind_CloseRequested) {
        prAppStop(c.app);
        return;
    }
    prUiPushEvent(c.ui, kPrUiViewportMain, e);
    prAppWindowRequestFrame(window);
}

// Captures the window's next frame through its presenter, or answers with no pixels before it has one.
void capture(void* context, PrAppCapturedFn captured, void* capturedContext) {
    PrDrawDisplayPresenter* presenter = static_cast<Crossword*>(context)->gpu.presenter;
    if (presenter != nullptr)
        prDrawDisplayPresenterRequestCapture(presenter, captured, capturedContext);
    else
        captured(capturedContext, PrPixelView{});
}

// Creates the file system and the resources, the host, the pool, the fonts, the layout tree, the compositor, the UI
// context and the kit that the view builds in, and the window, whose first frame creates the GPU device.
bool start(void* context, PrApp* app) {
    Crossword& c = crosswordOf(context);
    c.app = app;
    c.files = prFileSystemCreate(PrFileBackend_Default);
    if (c.files == nullptr) {
        printError("crossword: the build has no file system\n");
        prAppExit(app, 1);
        return false;
    }
    c.clock = prAppClock(app);
    c.resources = prResourcesCreate(PrResourceBackend_Default);
    c.commands = prCommandRegistryCreate();
    c.net = prAppHostAutomationRequested() ? prNetCreate(PrNetBackend_Default, c.clock) : nullptr;
    c.compress = prCompressCodecSetCreateDefault();
    PrAppHostDesc hostDesc{
        .app = app,
        .clock = c.clock,
        .name = "crossword",
        .commands = c.commands,
        .net = c.net,
        .files = c.files,
        .compress = c.compress,
    };
    c.host = prAppHostCreate(&hostDesc);
    c.pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 1);
    c.fonts = prFontSetCreate(nullptr);
    c.system = useFonts(c.fonts, c.files, c.resources);
    c.uiResources = create<UiResources>(c.fonts);
    c.shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    PrLayoutTreeDesc treeDesc{.shaper = c.shaper};
    c.tree = prLayoutTreeCreate(&treeDesc);
    // The compositor runs on the application's clock, whose time PrAppFrame::time carries.
    PrLayoutCompositorDesc compositorDesc{.clock = c.clock, .canvasFilled = true};
    c.compositor = prLayoutCompositorCreate(&compositorDesc);
    c.player = prLayoutPlayerCreate();
    PrUiDesc uiDesc{.tree = c.tree, .compositor = c.compositor};
    c.ui = prUiCreate(&uiDesc);
    PrKitTheme theme = prKitThemeStudio(PrKitThemeVariant_Dark, c.fonts);
    c.kit = prKitCreate(c.ui, &theme);
    UiBuilderDesc builder{.ui = c.ui, .resources = c.uiResources};
    c.builder = create<UiBuilder>(builder);
    PrAppWindowDesc desc{
        .title = "Crossword",
        .extent = {1280, 860},
        .minExtent = {1040, 700},
        .handler = {.context = &c, .open = open, .frame = frame, .event = event},
    };
    if (prAppWindowCreate(app, &desc, &c.window) != PrStatus_Ok) {
        printError("crossword: the window could not be created\n");
        prAppExit(c.app, 1);
        return false;
    }
    prAppWindowSetCapture(c.window, capture, &c);
    prUiSetWindow(c.ui, c.window);
    prAppWindowSetSemantics(c.window, prUiWindowSemantics, prUiWindowAct, c.ui);
    return true;
}

// Requests a frame of the window on a Wake event, which the device's ready callback sends.
void wake(void* context, PrApp*, const PrAppEvent* e) {
    Crossword& c = crosswordOf(context);
    if (prAppHostEvent(c.host, e))
        return;
    if (e->kind == PrAppEventKind_Wake && c.window != nullptr)
        prAppWindowRequestFrame(c.window);
}

// Destroys what start and the frames created, in reverse order of creation. The device goes first, because nothing else
// holds its objects.
void shutdown(void* context, PrApp*) {
    Crossword& c = crosswordOf(context);
    closeGpu(c.gpu);
    destroy(c.builder);
    prKitDestroy(c.kit);
    prUiDestroy(c.ui);
    prAppWindowDestroy(c.window);
    prLayoutPlayerDestroy(c.player);
    prLayoutCompositorDestroy(c.compositor);
    prLayoutTreeDestroy(c.tree);
    prTextShaperDestroy(c.shaper);
    destroy(c.uiResources);
    prFontSetDestroy(c.fonts);
    prFontSystemDestroy(c.system);
    prTaskPoolDestroy(c.pool);
    prAppHostDestroy(c.host);
    prCompressCodecSetDestroy(c.compress);
    prNetDestroy(c.net);
    prCommandRegistryDestroy(c.commands);
    prResourcesDestroy(c.resources);
    prFileSystemDestroy(c.files);
}

} // namespace

// Usage: crossword [puzzle [progress]]. The arguments start the puzzle at index `puzzle`. A second argument of "solved"
// starts it solved, and any other second argument starts it partly played.
int main(int argc, char** argv) {
    prCrashHandler();
    static Crossword c;
    if (argc >= 2) {
        uint64_t index = 0;
        PrStringView text = argv[1];
        if (!prU64Parse(text.data, text.size, &index, 10) || index >= puzzleCount()) {
            printError("usage: crossword [puzzle [progress]], with puzzle from 0 to {}\n", puzzleCount() - 1);
            return 2;
        }
        c.state.puzzle = uint32_t(index);
        Progress progress = Progress_None;
        if (argc >= 3)
            progress = PrStringView(argv[2]) == "solved" ? Progress_Solved : Progress_Part;
        startGameAt(c.state.game, puzzleAt(c.state.puzzle), progress);
    }
    PrApp* app = prAppCreate(PrAppBackend_Default, nullptr);
    if (app == nullptr) {
        printError("crossword: the build has no platform application\n");
        return 1;
    }
    return prAppRun(app, PrAppHandler{.context = &c, .start = start, .event = wake, .shutdown = shutdown});
}
