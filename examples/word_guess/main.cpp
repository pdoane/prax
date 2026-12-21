// The word guess game: guess a hidden five-letter word in six tries, in a window of the platform.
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

#include "examples/word_guess/word_guess_view.h"

using namespace pr;
using namespace word_guess;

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
struct WordGuess {
    WordGuessState state{};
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
};

WordGuess& wordGuessOf(void* context) {
    return *static_cast<WordGuess*>(context);
}

// Prints `message` and stops the application with a failure.
void fail(WordGuess& w, PrStringView message) {
    printError("word_guess: {}\n", message);
    prAppExit(w.app, 1);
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
bool openGpu(WordGuess& w) {
    Gpu& gpu = w.gpu;
    if (gpu.device != nullptr && prGpuDeviceIsReady(gpu.device) && prGpuDeviceIsLost(gpu.device)) {
        if (gpu.presenter == nullptr) {
            fail(w, "no GPU device to render with");
            return false;
        }
        closeGpu(gpu);
    }
    if (gpu.device == nullptr) {
        PrGpuDeviceOptions options = prGpuDeviceOptionsDefault();
        options.pool = w.pool;
        options.ready = [](void* PR_NULLABLE context, PrGpuDevice*) { prAppWake(static_cast<PrApp*>(context)); };
        options.readyContext = w.app;
        gpu.device = prGpuDeviceCreate(PrGpuBackend_Default, &options);
        if (gpu.device == nullptr) {
            fail(w, "no GPU device to render with");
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
            fail(w, "the GPU device has no renderer");
            return false;
        }
        gpu.display = prDrawDisplayCreate(gpu.device);
    }
    PrDrawDisplayPresenterDesc desc{
        .renderer = gpu.renderer,
        .display = gpu.display,
        .surface = prAppWindowSurface(w.window),
        .swapChain = {.intent = PrGpuSwapChainIntent_Sdr},
    };
    PrStatus status = prDrawDisplayPresenterCreate(&desc, &gpu.presenter);
    if (status == PrStatus_NotSupported)
        fail(w, "the GPU device cannot render to the window");
    return status == PrStatus_Ok;
}

// Declares a round: the window's root, and the game's view in its content.
void build(void* context, PrUi*, const PrUiRound*) {
    WordGuess& w = wordGuessOf(context);
    PrKitWindowParts parts = prKitWindow(w.kit, {});
    buildWordGuess(w.state, *w.builder, parts.content);
}

// Runs the UI's rounds, records the compositor's frame at the display's pixel ratio, and renders it into the window
// cleared to the scene's canvas color.
PrAppOutput frame(void* context, PrAppWindow*, const PrAppFrame* f) {
    WordGuess& w = wordGuessOf(context);
    // Until its device is ready, the window shows nothing of the application.
    if (!openGpu(w))
        return PrAppOutput{.settling = true};
    // Waits for the swap chain before building the frame, so that the frame reflects the latest input.
    prDrawDisplayPresenterWait(w.gpu.presenter);
    prKitSetStudioPalette(w.kit, f->preferences.colorScheme);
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
    PrStatus presented = prDrawDisplayPresenterPresent(w.gpu.presenter, &present);
    PrAppOutput output = prUiOutput(w.ui);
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
    WordGuess& w = wordGuessOf(context);
    if (e->kind == PrAppEventKind_CloseRequested) {
        prAppStop(w.app);
        return;
    }
    prUiPushEvent(w.ui, kPrUiViewportMain, e);
    prAppWindowRequestFrame(window);
}

// Captures the window's next frame through its presenter, or answers with no pixels before it has one.
void capture(void* context, PrAppCapturedFn captured, void* capturedContext) {
    PrDrawDisplayPresenter* presenter = static_cast<WordGuess*>(context)->gpu.presenter;
    if (presenter != nullptr)
        prDrawDisplayPresenterRequestCapture(presenter, captured, capturedContext);
    else
        captured(capturedContext, PrPixelView{});
}

// Creates the file system and the resources, the host, the pool, the fonts, the layout tree, the compositor, the UI
// context and the kit that the view builds in, and the window, whose first frame creates the GPU device.
bool start(void* context, PrApp* app) {
    WordGuess& w = wordGuessOf(context);
    w.app = app;
    w.files = prFileSystemCreate(PrFileBackend_Default);
    if (w.files == nullptr) {
        printError("word_guess: the build has no file system\n");
        prAppExit(app, 1);
        return false;
    }
    w.clock = prAppClock(app);
    w.resources = prResourcesCreate(PrResourceBackend_Default);
    w.commands = prCommandRegistryCreate();
    w.net = prAppHostAutomationRequested() ? prNetCreate(PrNetBackend_Default, w.clock) : nullptr;
    w.compress = prCompressCodecSetCreateDefault();
    PrAppHostDesc hostDesc{
        .app = app,
        .clock = w.clock,
        .name = "word_guess",
        .commands = w.commands,
        .net = w.net,
        .files = w.files,
        .compress = w.compress,
    };
    w.host = prAppHostCreate(&hostDesc);
    w.pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 1);
    w.fonts = prFontSetCreate(nullptr);
    w.system = useFonts(w.fonts, w.files, w.resources);
    w.uiResources = create<UiResources>(w.fonts);
    w.shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    PrLayoutTreeDesc treeDesc{.shaper = w.shaper};
    w.tree = prLayoutTreeCreate(&treeDesc);
    // The compositor runs on the application's clock, whose time PrAppFrame::time carries.
    PrLayoutCompositorDesc compositorDesc{.clock = w.clock, .canvasFilled = true};
    w.compositor = prLayoutCompositorCreate(&compositorDesc);
    w.player = prLayoutPlayerCreate();
    PrUiDesc uiDesc{.tree = w.tree, .compositor = w.compositor};
    w.ui = prUiCreate(&uiDesc);
    PrKitTheme theme = prKitThemeStudio(PrKitThemeVariant_Dark, w.fonts);
    w.kit = prKitCreate(w.ui, &theme);
    UiBuilderDesc builder{.ui = w.ui, .resources = w.uiResources};
    w.builder = create<UiBuilder>(builder);
    PrAppWindowDesc desc{
        .title = "Word Guess",
        .extent = {540, 900},
        .minExtent = {480, 780},
        .handler = {.context = &w, .open = open, .frame = frame, .event = event},
    };
    if (prAppWindowCreate(app, &desc, &w.window) != PrStatus_Ok) {
        printError("word_guess: the window could not be created\n");
        prAppExit(w.app, 1);
        return false;
    }
    prAppWindowSetCapture(w.window, capture, &w);
    prUiSetWindow(w.ui, w.window);
    prAppWindowSetSemantics(w.window, prUiWindowSemantics, prUiWindowAct, w.ui);
    return true;
}

// Requests a frame of the window on a Wake event, which the device's ready callback sends.
void wake(void* context, PrApp*, const PrAppEvent* e) {
    WordGuess& w = wordGuessOf(context);
    if (prAppHostEvent(w.host, e))
        return;
    if (e->kind == PrAppEventKind_Wake && w.window != nullptr)
        prAppWindowRequestFrame(w.window);
}

// Destroys what start and the frames created, in reverse order of creation. The device goes first, because nothing else
// holds its objects.
void shutdown(void* context, PrApp*) {
    WordGuess& w = wordGuessOf(context);
    closeGpu(w.gpu);
    destroy(w.builder);
    prKitDestroy(w.kit);
    prUiDestroy(w.ui);
    prAppWindowDestroy(w.window);
    prLayoutPlayerDestroy(w.player);
    prLayoutCompositorDestroy(w.compositor);
    prLayoutTreeDestroy(w.tree);
    prTextShaperDestroy(w.shaper);
    destroy(w.uiResources);
    prFontSetDestroy(w.fonts);
    prFontSystemDestroy(w.system);
    prTaskPoolDestroy(w.pool);
    prAppHostDestroy(w.host);
    prCompressCodecSetDestroy(w.compress);
    prNetDestroy(w.net);
    prCommandRegistryDestroy(w.commands);
    prResourcesDestroy(w.resources);
    prFileSystemDestroy(w.files);
}

} // namespace

// Usage: word_guess [answer [guess...]]. The arguments start a game with `answer`, with each `guess` already made. Each
// word has five ASCII letters.
int main(int argc, char** argv) {
    prCrashHandler();
    static WordGuess w;
    if (argc >= 2) {
        Array<PrStringView> guesses;
        for (int i = 2; i < argc; ++i)
            guesses.push(PrStringView(argv[i]));
        w.state.started = startGameWith(w.state.game, PrStringView(argv[1]), guesses.span());
        if (!w.state.started) {
            printError("usage: word_guess [answer [guess...]], each word five letters\n");
            return 2;
        }
    }
    PrApp* app = prAppCreate(PrAppBackend_Default, nullptr);
    if (app == nullptr) {
        printError("word_guess: the build has no platform application\n");
        return 1;
    }
    return prAppRun(app, PrAppHandler{.context = &w, .start = start, .event = wake, .shutdown = shutdown});
}
