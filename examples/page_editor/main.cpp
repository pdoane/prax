// The page editor example: an HTML page edited through commands, beside a tree of its elements and an inspector, in a
// window of the platform. `page_editor [<file.html>]` opens the file, or a new page.
//
// The page runs on the application's thread. Each frame runs the page's tasks, whose rendering updates commit the page
// to the window's compositor, which shows it in the canvas's box among the editor's controls, as the browser shows a
// tab's page in its chrome. A task that the page posts wakes the application for a frame. The window's semantic tree
// holds the page's below the canvas, so that automation reads and acts on both.
//
// main() runs the platform's application. Its callbacks create the window and what the editor renders with: the GPU
// device, the layout tree and compositor, the UI context and the kit, the fonts, and the page with its agent and view.

#include "pr/app.h"
#include "pr/app_host.h"
#include "pr/app_keymap.h"
#include "pr/app_select.h"
#include "pr/command.h"
#include "pr/compress_select.h"
#include "pr/count_of.h"
#include "pr/dom.h"
#include "pr/draw_display.h"
#include "pr/draw_renderer.h"
#include "pr/draw_select.h"
#include "pr/file.h"
#include "pr/file_select.h"
#include "pr/font_bundle.h"
#include "pr/font_set.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/html_page.h"
#include "pr/html_semantics.h"
#include "pr/html_view.h"
#include "pr/kit.h"
#include "pr/kit_window.h"
#include "pr/layout_compositor.h"
#include "pr/layout_query.h"
#include "pr/layout_tree.h"
#include "pr/net_select.h"
#include "pr/print.h"
#include "pr/resource_select.h"
#include "pr/semantic.h"
#include "pr/string.h"
#include "pr/task.h"
#include "pr/task_select.h"
#include "pr/text.h"
#include "pr/text_select.h"
#include "pr/time.h"
#include "pr/ui.h"
#include "pr/ui_command.h"

#include "examples/page_editor/editor.h"
#include "examples/page_editor/view.h"

using namespace page_editor;
using namespace pr;

namespace {

// The id of the page's content in the window's compositor, which the canvas's box shows.
constexpr uint64_t kPageEmbed = 1;

// The longest that a frame runs the page's tasks, in milliseconds.
constexpr double kPageBudget = 8;

// A new page's markup.
constexpr PrStringView kNewPage = "<!DOCTYPE html>\n<html lang=\"en\">\n<head>\n<title>Untitled</title>\n<style>\n"
    "body { font-family: sans-serif; margin: 32px; line-height: 1.4 }\n</style>\n</head>\n<body>\n"
    "<h1>A new page</h1>\n<p>Select an element on the page or in the tree, and edit it in the inspector.</p>\n"
    "</body>\n</html>\n";

// The GPU objects that the window renders with, which are created once the device is ready, and again on a new device
// if it is lost.
struct Gpu {
    PrGpuDevice* PR_NULLABLE device = nullptr;
    PrDrawRenderer* PR_NULLABLE renderer = nullptr;
    PrDrawDisplay* PR_NULLABLE display = nullptr;
    PrDrawDisplayPresenter* PR_NULLABLE presenter = nullptr;
};

// The editor and everything main composes for its window.
struct Editor {
    PageEditor editor;
    ViewState view;
    String openPath;                                // the file that the command line names, or empty
    PrApp* app = nullptr;
    PrFileSystem* PR_NULLABLE files = nullptr;
    PrClock* PR_NULLABLE clock = nullptr;
    PrResources* PR_NULLABLE resources = nullptr;
    PrCommandRegistry* commands = nullptr;
    PrAppKeymap* keymap = nullptr;
    PrNet* PR_NULLABLE net = nullptr;               // only while automation is asked for
    PrCompressCodecSet* compress = nullptr;
    PrAppHost* host = nullptr;
    PrAppWindow* PR_NULLABLE window = nullptr;
    PrTaskPool* PR_NULLABLE pool = nullptr;
    PrFontSet* PR_NULLABLE fonts = nullptr;
    PrTextShaper* shaper = nullptr;                 // the editor's own, on the window's thread
    PrTextShaper* pageShaper = nullptr;             // the page's shaper, on the window's thread
    PrTextFont* PR_NULLABLE pageFont = nullptr;
    PrLayoutTree* tree = nullptr;
    PrLayoutCompositor* compositor = nullptr;
    PrLayoutPlayer* player = nullptr;
    PrUi* ui = nullptr;
    PrKit* kit = nullptr;
    PrDomAgent* agent = nullptr;
    PrHtmlPage* page = nullptr;
    PrHtmlView* pageView = nullptr;
    Gpu gpu;
};

Editor& editorOf(void* context) {
    return *static_cast<Editor*>(context);
}

void fail(Editor& e, PrStringView message) {
    printError("page_editor: {}\n", message);
    prAppExit(e.app, 1);
}

void closeGpu(Gpu& gpu) {
    prDrawDisplayPresenterDestroy(gpu.presenter);
    prDrawDisplayDestroy(gpu.display);
    prDrawRendererDestroy(gpu.renderer);
    prGpuDeviceDestroy(gpu.device);
    gpu = Gpu{};
}

// Returns true if the window can render: creates the device on the pool, or replaces a lost one, and once it is ready,
// the renderer, the display shader and the presenter.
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
        PrStatus created = prDrawRendererCreateForDevice(gpu.device, nullptr, &gpu.renderer);
        if (created != PrStatus_Ok) {
            fail(e, "the GPU device has no renderer");
            return false;
        }
        gpu.display = prDrawDisplayCreate(gpu.device);
    }
    PrDrawDisplayPresenterDesc desc{
        .renderer = gpu.renderer,
        .display = gpu.display,
        .surface = prAppWindowSurface(e.window),
        .swapChain = {.intent = PrGpuSwapChainIntent_Sdr},
    };
    PrStatus status = prDrawDisplayPresenterCreate(&desc, &gpu.presenter);
    if (status == PrStatus_NotSupported)
        fail(e, "the GPU device cannot render to the window");
    return status == PrStatus_Ok;
}

// Declares a round: the window's root, whose commands run by their chords, and the editor in its content.
void build(void* context, PrUi* ui, const PrUiRound*) {
    Editor& e = editorOf(context);
    PrLayoutNode content = prKitWindow(e.kit, {}).content;
    prUiCommandScope(ui, content, e.commands, e.keymap, "");
    viewBuild(e.kit, content, e.editor, e.view, kPageEmbed);
}

// Runs the page's tasks, whose rendering updates commit the page at the canvas's extent to the compositor, then the
// UI's rounds, and renders the compositor's frame, which shows both. Asks for the next frame when the UI or the
// compositor wants one, or when the page's next task or the compositor's next frame is due.
PrAppOutput frame(void* context, PrAppWindow*, const PrAppFrame* f) {
    Editor& e = editorOf(context);
    // Until its device is ready, the window shows nothing of the application.
    if (!openGpu(e))
        return PrAppOutput{.settling = true};
    prDrawDisplayPresenterWait(e.gpu.presenter);
    prKitSetStudioPalette(e.kit, f->preferences.colorScheme);
    const PrRect& canvas = e.view.canvasBounds;
    PrVec2 extent{canvas.right - canvas.left, canvas.bottom - canvas.top};
    if (extent.x > 0 && extent.y > 0)
        prHtmlViewSetViewport(e.pageView, extent);
    prHtmlViewSetDisplay(e.pageView, &f->display);
    prHtmlViewSetUserPreferences(e.pageView, &f->preferences);
    prDomAgentRun(e.agent, kPageBudget);
    PrUiFrameDesc desc = prUiFrameDescFromAppFrame(f);
    prUiFrame(e.ui, &desc, build, &e);
    if (e.view.canvas != kPrLayoutNodeNone)
        e.view.canvasBounds = prLayoutRectToPx(prLayoutNodeBounds(e.tree, e.view.canvas, PrLayoutCoordinates_Viewport));
    float ratio = f->display.pixelRatio;
    PrDrawPlay play{};
    PrColor16 clear = prLayoutCompositorPlay(e.compositor, 0, prAffine2Scale(PrVec2{ratio, ratio}), e.player, &play);
    PrDrawDisplayPresentDesc present{
        .play = &play,
        .extent = prAppFrameTargetExtent(f),
        .clear = clear,
        .display = f->display.color,
    };
    PrStatus presented = prDrawDisplayPresenterPresent(e.gpu.presenter, &present);
    PrAppOutput output = prUiOutput(e.ui);
    PrAppOutput page = prHtmlViewOutput(e.pageView);
    output.wantsFrame = output.wantsFrame || prLayoutCompositorWantsFrame(e.compositor);
    output.settling = output.settling || page.settling;
    output.frameTime = prClockTimeEarliest(output.frameTime, page.frameTime);
    double delay = prDomAgentNextTaskDelay(e.agent);
    if (delay >= 0)
        output.frameTime = prClockTimeEarliest(output.frameTime, f->time + delay);
    output.frameTime = prClockTimeEarliest(output.frameTime, prLayoutCompositorFrameTime(e.compositor));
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

// Returns true if the pointer at `position` is over the page: in the canvas, with nothing of the editor over it.
bool overPage(const Editor& e, PrVec2 position) {
    const PrRect& canvas = e.view.canvasBounds;
    if (e.view.canvas == kPrLayoutNodeNone || position.x < canvas.left || position.x >= canvas.right ||
            position.y < canvas.top || position.y >= canvas.bottom)
        return false;
    PrLayoutNode top = kPrLayoutNodeNone;
    prLayoutTreeHitTest(e.tree, prLayoutVecFromPx(position), &top, 1);
    return top == e.view.canvas;
}

// The window's input goes to the editor's controls. A press of the primary button on the page selects the element under
// it, and the wheel over the page scrolls it.
void event(void* context, PrAppWindow* window, const PrAppEvent* event) {
    Editor& e = editorOf(context);
    if (event->kind == PrAppEventKind_CloseRequested) {
        prAppStop(e.app);
        return;
    }
    if (event->kind == PrAppEventKind_PointerDown && event->pointer.button == 0 && overPage(e, event->pointer.position)) {
        viewSelectAt(e.editor, e.view, event->pointer.position);
    } else if (event->kind == PrAppEventKind_Scroll && overPage(e, event->scroll.position)) {
        PrAppEvent placed = prAppEventPlaced(event, PrVec2{e.view.canvasBounds.left, e.view.canvasBounds.top}, 1);
        prHtmlViewEvent(e.pageView, &placed);
    }
    prUiPushEvent(e.ui, kPrUiViewportMain, event);
    prAppWindowRequestFrame(window);
}

void capture(void* context, PrAppCapturedFn captured, void* capturedContext) {
    PrDrawDisplayPresenter* presenter = static_cast<Editor*>(context)->gpu.presenter;
    if (presenter != nullptr)
        prDrawDisplayPresenterRequestCapture(presenter, captured, capturedContext);
    else
        captured(capturedContext, PrPixelView{});
}

// Makes the window's semantic tree: the editor's controls, and below the canvas's node, the page's.
void semantics(void* context, PrAppSemanticsFn done, void* doneContext) {
    Editor& e = editorOf(context);
    PrSemanticNodeDesc root = prSemanticNodeDescDefault(PrSemanticRole_Application);
    root.name = prAppWindowTitle(e.window);
    PrSemanticTree* tree = prSemanticTreeCreate(&root);
    prUiSemanticAppend(e.ui, kPrUiViewportMain, tree, kPrSemanticRoot);
    for (PrSemanticNode node = 0; node < prSemanticTreeNodeCount(tree) && e.view.canvas != kPrLayoutNodeNone; ++node) {
        if (prSemanticTreeNodeDesc(tree, node).key != prUiSemanticId(e.ui, e.view.canvas))
            continue;
        PrSemanticTree* page = prSemanticTreeCreate(nullptr);
        prHtmlSemanticsAppend(e.page, page, kPrSemanticRoot, PrHtmlSemanticsFlag_Bounds);
        PrSemanticPlacement placement{
            .offset = PrVec2{e.view.canvasBounds.left, e.view.canvasBounds.top},
            .scale = 1,
            .clip = e.view.canvasBounds,
        };
        prSemanticTreeAppendTree(tree, node, page, &placement, 1);
        prSemanticTreeDestroy(page);
        break;
    }
    done(doneContext, tree);
    prSemanticTreeDestroy(tree);
}

// Acts on a node of the editor's controls, or through the canvas's scope on a node of the page.
void act(void* context, const PrSemanticAddress* address, PrSemanticActionFlags action, PrStringView value,
        PrAppActedFn done, void* doneContext) {
    Editor& e = editorOf(context);
    bool acted = false;
    if (address->scopeCount == 0)
        acted = prUiSemanticAct(e.ui, address->key, action, value);
    else if (address->scopeCount == 1 && address->scopes[0] == prUiSemanticId(e.ui, e.view.canvas))
        acted = prHtmlSemanticsAct(e.page, e.pageView, address->key, action, value, prClockNow(e.clock));
    if (acted && e.window != nullptr)
        prAppWindowRequestFrame(e.window);
    done(doneContext, acted);
}

// Wakes the application for a frame, as the page's agent asks when a task is posted.
void wakeApp(void* PR_NULLABLE context) {
    prAppWake(static_cast<PrApp*>(context));
}

// Creates the file system and the resources, the host, the fonts, the editor's UI, the page and its view, and the
// window, whose first frame creates the GPU device.
bool start(void* context, PrApp* app) {
    Editor& e = editorOf(context);
    e.app = app;
    e.files = prFileSystemCreate(PrFileBackend_Default);
    e.clock = prAppClock(app);
    e.resources = prResourcesCreate(PrResourceBackend_Default);
    if (e.files == nullptr || e.resources == nullptr) {
        fail(e, "the build has no file system, or the program has no resources");
        return false;
    }
    e.editor.files = e.files;
    e.commands = prCommandRegistryCreate();
    e.keymap = prAppKeymapCreate();
    e.net = prAppHostAutomationRequested() ? prNetCreate(PrNetBackend_Default, e.clock) : nullptr;
    e.compress = prCompressCodecSetCreateDefault();
    PrAppHostDesc hostDesc{
        .app = app,
        .clock = e.clock,
        .name = "page_editor",
        .commands = e.commands,
        .net = e.net,
        .files = e.files,
        .compress = e.compress,
    };
    e.host = prAppHostCreate(&hostDesc);
    e.pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 1);
    e.fonts = prFontSetCreate(nullptr);
    const PrFontBundle bundles[] = {PrFontBundle_Complete};
    if (prFontBundleInstall(e.fonts, e.resources, bundles, uint32_t(countOf(bundles))) == 0) {
        fail(e, "the font bundles among its resources could not be installed");
        return false;
    }
    e.shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    PrLayoutTreeDesc treeDesc{.shaper = e.shaper};
    e.tree = prLayoutTreeCreate(&treeDesc);
    PrLayoutCompositorDesc compositorDesc{.clock = e.clock, .canvasFilled = true};
    e.compositor = prLayoutCompositorCreate(&compositorDesc);
    e.player = prLayoutPlayerCreate();
    PrUiDesc uiDesc{.tree = e.tree, .compositor = e.compositor};
    e.ui = prUiCreate(&uiDesc);
    PrKitTheme theme = prKitThemeStudio(PrKitThemeVariant_Dark, e.fonts);
    e.kit = prKitCreate(e.ui, &theme);

    // The page, on an agent of the application's thread, whose view commits to the window's compositor.
    e.agent = prDomAgentCreate(e.clock, nullptr);
    prDomAgentSetWake(e.agent, wakeApp, app);
    PrTextFontDesc fontDesc{.set = e.fonts, .style = prFontStyleDefault()};
    e.pageFont = prTextFontCreate(&fontDesc);
    PrHtmlHost pageHost = prHtmlHostDefault(nullptr);
    pageHost.agent = e.agent;
    pageHost.font = e.pageFont;
    e.pageShaper = prTextShaperCreate(PrTextShaperBackend_Default);
    pageHost.shaper = e.pageShaper;
    pageHost.compress = e.compress;
    e.page = prHtmlPageCreate(&pageHost);
    e.editor.doc.page = e.page;
    editorCommandsAdd(e.editor, e.commands, e.keymap);
    String error;
    if (e.openPath.isEmpty())
        editorOpenSource(e.editor, kNewPage);
    else if (!editorOpenFile(e.editor, e.openPath, &error))
        e.editor.status = move(error);
    PrHtmlViewDesc viewDesc{.page = e.page, .compositor = e.compositor, .embed = kPageEmbed};
    e.pageView = prHtmlViewCreate(&viewDesc);

    PrAppWindowDesc desc{
        .title = "Page Editor",
        .extent = {1440, 900},
        .handler = {.context = &e, .open = open, .frame = frame, .event = event},
    };
    if (prAppWindowCreate(app, &desc, &e.window) != PrStatus_Ok) {
        fail(e, "the window could not be created");
        return false;
    }
    e.editor.app = app;
    e.editor.window = e.window;
    prAppWindowSetCapture(e.window, capture, &e);
    prAppWindowSetSemantics(e.window, semantics, act, &e);
    prUiSetWindow(e.ui, e.window);
    prHtmlViewSetWindow(e.pageView, e.window);
    return true;
}

void wake(void* context, PrApp*, const PrAppEvent* event) {
    Editor& e = editorOf(context);
    if (prAppHostEvent(e.host, event))
        return;
    if (event->kind == PrAppEventKind_Wake && e.window != nullptr)
        prAppWindowRequestFrame(e.window);
}

// Frees what start and the frames created, in reverse. The page goes before its agent, and the device before what draws
// on it is gone.
void shutdown(void* context, PrApp*) {
    Editor& e = editorOf(context);
    closeGpu(e.gpu);
    prHtmlViewDestroy(e.pageView);
    documentClose(e.editor.doc);
    prHtmlPageDestroy(e.page);
    prTextFontRelease(e.pageFont);
    prTextShaperDestroy(e.pageShaper);
    prDomAgentDestroy(e.agent);
    prKitDestroy(e.kit);
    prUiDestroy(e.ui);
    prAppWindowDestroy(e.window);
    prLayoutPlayerDestroy(e.player);
    prLayoutCompositorDestroy(e.compositor);
    prLayoutTreeDestroy(e.tree);
    prTextShaperDestroy(e.shaper);
    prFontSetDestroy(e.fonts);
    prTaskPoolDestroy(e.pool);
    prAppHostDestroy(e.host);
    prAppKeymapDestroy(e.keymap);
    prCompressCodecSetDestroy(e.compress);
    prNetDestroy(e.net);
    prCommandRegistryDestroy(e.commands);
    prResourcesDestroy(e.resources);
    prFileSystemDestroy(e.files);
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    static Editor e;
    if (argc > 2) {
        printError("usage: page_editor [<file.html>]\n");
        return 2;
    }
    if (argc == 2)
        e.openPath = argv[1];
    PrApp* app = prAppCreate(PrAppBackend_Default, nullptr);
    if (app == nullptr) {
        printError("page_editor: the build has no platform application\n");
        return 1;
    }
    return prAppRun(app, PrAppHandler{.context = &e, .start = start, .event = wake, .shutdown = shutdown});
}
