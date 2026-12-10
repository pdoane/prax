// The editor example: a level editor of Studio Kit's widgets and a HUD library of its own, composed in one tree, in a
// window of the platform.
//
// main() runs the platform's application. Its callbacks create the window and what the editor renders with: the GPU
// device, the layout tree and compositor, the UI context that the editor and its HUD build in, the kit, and the fonts
// that the editor carries.

#include "pr/app.h"
#include "pr/app_host.h"
#include "pr/app_select.h"
#include "pr/command.h"
#include "pr/compress_select.h"
#include "pr/count_of.h"
#include "pr/draw_display.h"
#include "pr/draw_list.h"
#include "pr/draw_renderer.h"
#include "pr/draw_select.h"
#include "pr/font_bundle.h"
#include "pr/font_set.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/kit.h"
#include "pr/kit_window.h"
#include "pr/layout_compositor.h"
#include "pr/layout_tree.h"
#include "pr/net_select.h"
#include "pr/print.h"
#include "pr/string.h"
#include "pr/task.h"
#include "pr/task_select.h"
#include "pr/text.h"
#include "pr/text_select.h"
#include "pr/ui.h"

#include "examples/editor/editor_view.h"
#include "examples/editor/hud.h"

using namespace editor;
using namespace pr;

namespace {

// The GPU objects that the window renders with: the device, its renderer, the display shader and the window's
// presenter. They are created once the device is ready. If the device is lost, all of them are destroyed and created
// again on a new device. Nothing else holds objects of the device.
struct Gpu {
    PrGpuDevice* PR_NULLABLE device = nullptr;
    PrDrawRenderer* PR_NULLABLE renderer = nullptr;
    PrDrawDisplay* PR_NULLABLE display = nullptr;
    PrDrawPresenter* PR_NULLABLE presenter = nullptr;
};

// The editor's state and everything main composes for its window. `chrome` holds the title bar, safe area and backdrop
// that the last frame reported, for the round that builds the window's root (prKitWindow). `pool` creates the GPU
// device, so that the window shows before the device is ready.
struct Editor {
    EditorState state;
    PrApp* app = nullptr;
    PrCommandRegistry* commands = nullptr;
    PrNet* PR_NULLABLE net = nullptr;           // only while automation is asked for
    PrCompressCodecSet* compress = nullptr;
    PrAppHost* host = nullptr;
    PrAppWindow* PR_NULLABLE window = nullptr;
    PrTaskPool* PR_NULLABLE pool = nullptr;
    PrFontSet* PR_NULLABLE fonts = nullptr;
    PrTextShaper* shaper = nullptr;
    PrLayoutTree* tree = nullptr;
    PrLayoutCompositor* compositor = nullptr;
    PrDrawList* list = nullptr;
    PrUi* ui = nullptr;
    PrKit* kit = nullptr;
    Gpu gpu;
    String title;                   // the window's title, which names the level
    PrKitWindow chrome{};
};

Editor& editorOf(void* context) {
    return *static_cast<Editor*>(context);
}

// Prints `message` and stops the application with a failure.
void fail(Editor& e, PrStringView message) {
    printError("editor: {}\n", message);
    prAppExit(e.app, 1);
}

// Destroys the device and every object created on it.
void closeGpu(Gpu& gpu) {
    prDrawPresenterDestroy(gpu.presenter);
    prDrawDisplayDestroy(gpu.display);
    prDrawRendererDestroy(gpu.renderer);
    prGpuDeviceDestroy(gpu.device);
    gpu = Gpu{};
}

// Returns true if the window can render. Creates the device on the pool if there is none, or replaces a lost one. Once
// the device is ready, creates the renderer, the display shader and the presenter. The device's ready callback wakes
// the application, whose Wake event requests a frame. A device that fails before the window rendered with it, or that
// cannot render to the window, stops the application.
bool openGpu(Editor& e) {
    Gpu& gpu = e.gpu;
    if (gpu.device != nullptr && prGpuDeviceIsReady(gpu.device) && prGpuDeviceIsLost(gpu.device)) {
        if (gpu.presenter == nullptr) {
            fail(e, "no GPU device to render with");
            return false;
        }
        closeGpu(gpu);
    }
    if (gpu.device == nullptr) {
        PrGpuDeviceOptions options = prGpuDeviceOptionsDefault();
        options.pool = e.pool;
        options.ready = [](void* PR_NULLABLE context, PrGpuDevice*) { prAppWake(static_cast<PrApp*>(context)); };
        options.readyContext = e.app;
        gpu.device = prGpuDeviceCreate(PrGpuBackend_Default, &options);
        if (gpu.device == nullptr) {
            fail(e, "no GPU device to render with");
            return false;
        }
    }
    if (!prGpuDeviceIsReady(gpu.device) || prGpuDeviceIsLost(gpu.device))
        return false;
    if (gpu.presenter != nullptr)
        return true;
    if (gpu.renderer == nullptr) {
        if (prDrawRendererCreate(PrDrawRendererBackend_Default, gpu.device, nullptr, &gpu.renderer) != PrStatus_Ok) {
            fail(e, "the GPU device has no renderer");
            return false;
        }
        gpu.display = prDrawDisplayCreate(gpu.device);
    }
    PrDrawPresenterDesc desc{
        .renderer = gpu.renderer,
        .display = gpu.display,
        .surface = prAppWindowSurface(e.window),
        .swapChain = {.intent = PrGpuSwapChainIntent_Sdr},
    };
    PrStatus status = prDrawPresenterCreate(&desc, &gpu.presenter);
    if (status == PrStatus_NotSupported)
        fail(e, "the GPU device cannot render to the window");
    return status == PrStatus_Ok;
}

// Declares a round: the window's root, and the editor in its content.
void build(void* context, PrUi*, const PrUiRound*) {
    Editor& e = editorOf(context);
    buildEditor(e.kit, prKitWindow(e.kit, &e.chrome).content, e.state);
}

// Runs the UI's rounds, records the compositor's frame at the display's pixel ratio, and renders it into the window
// cleared to the scene's canvas color.
PrAppOutput frame(void* context, PrAppWindow* window, const PrAppFrame* f) {
    Editor& e = editorOf(context);
    if (!openGpu(e))
        return PrAppOutput{};
    // Waits for the swap chain before building the frame, so that the frame reflects the latest input.
    prDrawPresenterWait(e.gpu.presenter);
    prKitSetStudioPalette(e.kit, f->preferences.colorScheme);
    e.chrome = prKitWindowFromAppFrame(f, window, PrAppWindowDecoration_System);
    PrUiFrameDesc desc = prUiFrameDescFromAppFrame(f);
    prUiFrame(e.ui, &desc, build, &e);
    float ratio = f->display.pixelRatio;
    prDrawListClear(e.list);
    PrColor16 canvas = prLayoutCompositorPlay(e.compositor, 0, prAffine2Scale(PrVec2{ratio, ratio}), e.list);
    PrDrawPresentDesc present{
        .list = e.list,
        .extent = prAppFrameTargetExtent(f),
        .clear = canvas,
        .display = f->display.color,
    };
    prDrawPresenterPresent(e.gpu.presenter, &present);
    return prUiOutput(e.ui);
}

bool open(void*, PrAppWindow* window, const PrAppFrame*) {
    prAppWindowRequestFrame(window);
    return true;
}

// Passes the event to the UI context. A request to close the window stops the editor.
void event(void* context, PrAppWindow* window, const PrAppEvent* event) {
    Editor& e = editorOf(context);
    if (event->kind == PrAppEventKind_CloseRequested) {
        prAppStop(e.app);
        return;
    }
    prUiPushEvent(e.ui, kPrUiViewportMain, event);
    prAppWindowRequestFrame(window);
}

// Captures the window's next frame through its presenter, or answers with no pixels before it has one.
void capture(void* context, PrAppCapturedFn captured, void* capturedContext) {
    PrDrawPresenter* presenter = static_cast<Editor*>(context)->gpu.presenter;
    if (presenter != nullptr)
        prDrawPresenterRequestCapture(presenter, captured, capturedContext);
    else
        captured(capturedContext, PrPixelView{});
}

// Creates the host, the pool, the fonts, the layout tree, the compositor, the UI context that the editor and its HUD
// build in, the kit, and the window, whose first frame creates the GPU device. The HUD lives as long as the context,
// which holds its records.
bool start(void* context, PrApp* app) {
    Editor& e = editorOf(context);
    e.app = app;
    e.commands = prCommandRegistryCreate();
    e.net = prAppHostAutomationRequested() ? prNetCreate(PrNetBackend_Default) : nullptr;
    e.compress = prCompressCodecSetCreateDefault();
    PrAppHostDesc hostDesc{.app = app, .name = "editor", .commands = e.commands, .net = e.net, .compress = e.compress};
    e.host = prAppHostCreate(&hostDesc);
    e.pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 1);
    e.fonts = prFontSetCreate(nullptr);
    const PrFontBundle bundles[] = {PrFontBundle_Complete};
    if (prFontBundleInstall(e.fonts, bundles, uint32_t(countOf(bundles))) == 0) {
        printError("editor: the font bundles among its resources could not be installed\n");
        prAppExit(e.app, 1);
        return false;
    }
    e.shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    PrLayoutTreeDesc treeDesc{.shaper = e.shaper};
    e.tree = prLayoutTreeCreate(&treeDesc);
    // The compositor's clock is the monotonic clock in milliseconds, the clock that PrAppFrame::time counts in seconds.
    PrLayoutCompositorDesc compositorDesc{.canvasFilled = true};
    e.compositor = prLayoutCompositorCreate(&compositorDesc);
    e.list = prDrawListCreate();
    PrUiDesc uiDesc{.tree = e.tree, .compositor = e.compositor};
    e.ui = prUiCreate(&uiDesc);
    PrKitTheme theme = prKitThemeStudio(PrKitThemeVariant_Dark, e.fonts);
    e.kit = prKitCreate(e.ui, &theme);
    e.state.hud = hudCreate(e.ui, e.fonts);
    PrAppWindowDesc desc{
        .title = e.title,
        .extent = {1440, 900},
        .handler = {.context = &e, .open = open, .frame = frame, .event = event},
    };
    if (prAppWindowCreate(app, &desc, &e.window) != PrStatus_Ok) {
        printError("editor: the window could not be created\n");
        prAppExit(e.app, 1);
        return false;
    }
    prAppWindowSetCapture(e.window, capture, &e);
    prUiSetWindow(e.ui, e.window);
    prAppWindowSetSemantics(e.window, prUiWindowSemantics, prUiWindowAct, e.ui);
    return true;
}

// Requests a frame of the window on a Wake event, which the device's ready callback sends.
void wake(void* context, PrApp*, const PrAppEvent* event) {
    Editor& e = editorOf(context);
    if (prAppHostEvent(e.host, event))
        return;
    if (event->kind == PrAppEventKind_Wake && e.window != nullptr)
        prAppWindowRequestFrame(e.window);
}

// Destroys what start and the frames created, in reverse order of creation. The device goes first, because nothing else
// holds its objects.
void shutdown(void* context, PrApp*) {
    Editor& e = editorOf(context);
    closeGpu(e.gpu);
    hudDestroy(e.state.hud);
    prKitDestroy(e.kit);
    prUiDestroy(e.ui);
    prAppWindowDestroy(e.window);
    prDrawListRelease(e.list);
    prLayoutCompositorDestroy(e.compositor);
    prLayoutTreeDestroy(e.tree);
    prTextShaperDestroy(e.shaper);
    prFontSetDestroy(e.fonts);
    prTaskPoolDestroy(e.pool);
    prAppHostDestroy(e.host);
    prCompressCodecSetDestroy(e.compress);
    prNetDestroy(e.net);
    prCommandRegistryDestroy(e.commands);
}

} // namespace

int main() {
    prCrashHandler();
    static Editor e;
    e.state.loadLevel();
    e.title = format("Editor: {}", e.state.levelName);
    PrApp* app = prAppCreate(PrAppBackend_Default, nullptr);
    if (app == nullptr) {
        printError("editor: the build has no platform application\n");
        return 1;
    }
    return prAppRun(app, PrAppHandler{.context = &e, .start = start, .event = wake, .shutdown = shutdown});
}
