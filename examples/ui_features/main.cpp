// The UI features: each group of the element's style calls, in a window of the platform built with lib/ui's elements, a
// sample of each beside the call that styles it, to look at and try by hand.
//
// main() runs the platform's application. Its callbacks create the window and what it renders with: the GPU device, the
// layout tree, the texture cache of its images and the compositor, the UI context, the kit that draws the window's
// chrome, and the builder of the model's (Features) elements. The fonts are the Plex bundle's on every platform, whose
// families are sans-serif, serif and monospaced. The pages are in the pages_*.cpp files.

#include "pr/app.h"
#include "pr/app_host.h"
#include "pr/app_select.h"
#include "pr/command.h"
#include "pr/compress_select.h"
#include "pr/construct.h"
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
#include "pr/hash.h"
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
#include "pr/texture.h"
#include "pr/texture_cache.h"
#include "pr/ui.h"

#include "examples/ui_features/features.h"
#include "examples/ui_features/pages_box.h"
#include "examples/ui_features/pages_decoration.h"
#include "examples/ui_features/pages_effects.h"
#include "examples/ui_features/pages_elements.h"
#include "examples/ui_features/pages_input.h"
#include "examples/ui_features/pages_interactivity.h"
#include "examples/ui_features/pages_layout.h"
#include "examples/ui_features/pages_motion.h"
#include "examples/ui_features/pages_typography.h"
#include "examples/ui_features/theme.h"

namespace {

using namespace pr;
using namespace ui_features;

// The GPU objects that the window renders with: the device, its renderer, the display shader and the window's
// presenter. They are created once the device is ready. If the device is lost, all of them are destroyed and created
// again on a new device. Nothing else holds objects of the device.
struct Gpu {
    PrGpuDevice* PR_NULLABLE device = nullptr;
    PrDrawRenderer* PR_NULLABLE renderer = nullptr;
    PrDrawDisplay* PR_NULLABLE display = nullptr;
    PrDrawDisplayPresenter* PR_NULLABLE presenter = nullptr;
};

// A command of the window, which the user or automation runs: its id, its title and category, and what it does to the
// model.
struct WindowCommand {
    const char* id;
    const char* title;
    const char* category;
    void (*run)(Features& f);
};

// Returns the page `step` places after the current one in the sidebar's order, wrapping around.
Page stepPage(const Features& f, int32_t step);

constexpr WindowCommand kCommands[] = {
    {"go.next", "Next Page", "Go", [](Features& f) { f.page = stepPage(f, 1); }},
    {"go.previous", "Previous Page", "Go", [](Features& f) { f.page = stepPage(f, -1); }},
    {"direction.ltr", "Left to Right", "Direction", [](Features& f) { f.rtl = false; }},
    {"direction.rtl", "Right to Left", "Direction", [](Features& f) { f.rtl = true; }},
};

// What a command runs on: the model, and the command's place in kCommands.
struct CommandContext {
    Features* features;
    uint32_t index;
};

// The model and everything main composes for its window. `pool` creates the GPU device, so that the window shows before
// the device is ready.
struct UiFeatures {
    Features features;
    PrApp* app = nullptr;
    PrCommandRegistry* commands = nullptr;
    PrNet* PR_NULLABLE net = nullptr;  // only while automation is asked for
    PrCompressCodecSet* compress = nullptr;
    PrAppHost* host = nullptr;
    PrFileSystem* PR_NULLABLE files = nullptr;
    PrResources* PR_NULLABLE resources = nullptr;
    PrAppWindow* PR_NULLABLE window = nullptr;
    PrTaskPool* PR_NULLABLE pool = nullptr;
    PrFontSet* PR_NULLABLE fonts = nullptr;
    PrTextShaper* PR_NULLABLE shaper = nullptr;
    UiResources* PR_NULLABLE uiResources = nullptr;
    PrTextureCache* PR_NULLABLE textures = nullptr;  // the tree's images', on the GPU device while there is one
    PrLayoutTree* PR_NULLABLE tree = nullptr;
    PrLayoutCompositor* PR_NULLABLE compositor = nullptr;
    PrLayoutPlayer* PR_NULLABLE player = nullptr;
    PrUi* PR_NULLABLE ui = nullptr;
    PrKit* PR_NULLABLE kit = nullptr;
    UiBuilder* PR_NULLABLE builder = nullptr;
    CommandContext contexts[countOf(kCommands)] = {};
    Gpu gpu;
};

UiFeatures& featuresOf(void* context) {
    return *static_cast<UiFeatures*>(context);
}

// An entry of the sidebar: its group, which heads the first entry of the group, its label, its page, what builds the
// page, and the name that --page gives it.
struct SidebarEntry {
    const char* group;
    const char* label;
    Page page;
    void (*build)(Features& f, UiBuilder& ui, PrLayoutNode page);
    const char* name;
};

constexpr SidebarEntry kEntries[] = {
    {"Elements", "Kinds of element", Page_Elements, pageElements, "elements"},
    {"Elements", "Overlays", Page_Overlays, pageOverlays, "overlays"},
    {"Elements", "Virtual lists", Page_Lists, pageLists, "lists"},
    {"Ops", "Ops and places", Page_Ops, pageOps, "ops"},
    {"Layout", "Display", Page_Display, pageDisplay, "display"},
    {"Layout", "Position", Page_Position, pagePosition, "position"},
    {"Layout", "Overflow and visibility", Page_Overflow, pageOverflow, "overflow"},
    {"Layout", "Floats and columns", Page_Flow, pageFlow, "flow"},
    {"Layout", "Containment", Page_Containment, pageContainment, "containment"},
    {"Flexbox and grid", "Flex", Page_Flex, pageFlex, "flex"},
    {"Flexbox and grid", "Grid", Page_Grid, pageGrid, "grid"},
    {"Flexbox and grid", "Alignment", Page_Alignment, pageAlignment, "alignment"},
    {"Spacing", "Padding and margin", Page_Spacing, pageSpacing, "spacing"},
    {"Sizing", "Width and height", Page_Sizing, pageSizing, "sizing"},
    {"Typography", "Fonts", Page_Fonts, pageFonts, "fonts"},
    {"Typography", "Numbers", Page_Numbers, pageNumbers, "numbers"},
    {"Typography", "Text", Page_Text, pageText, "text"},
    {"Typography", "Wrapping", Page_Wrapping, pageWrapping, "wrapping"},
    {"Typography", "Writing modes", Page_WritingModes, pageWritingModes, "writing-modes"},
    {"Backgrounds", "Color, images and layers", Page_Backgrounds, pageBackgrounds, "backgrounds"},
    {"Gradients", "Linear, radial and conic", Page_Gradients, pageGradients, "gradients"},
    {"Borders", "Borders", Page_Borders, pageBorders, "borders"},
    {"Borders", "Radii", Page_Radii, pageRadii, "radii"},
    {"Borders", "Outlines, rings and dividers", Page_Outlines, pageOutlines, "outlines"},
    {"Effects", "Shadows", Page_Shadows, pageShadows, "shadows"},
    {"Effects", "Opacity, blending and masks", Page_Blending, pageBlending, "blending"},
    {"Filters", "Filters", Page_Filters, pageFilters, "filters"},
    {"Filters", "Backdrop filters", Page_Backdrop, pageBackdrop, "backdrop"},
    {"Tables", "Table layout", Page_Tables, pageTables, "tables"},
    {"Transitions and animation", "Transitions", Page_Transitions, pageTransitions, "transitions"},
    {"Transitions and animation", "Animations", Page_Animations, pageAnimations, "animations"},
    {"Transforms", "Transforms", Page_Transforms, pageTransforms, "transforms"},
    {"Transforms", "3D transforms", Page_Transforms3d, pageTransforms3d, "transforms-3d"},
    {"Interactivity", "Pointer and selection", Page_Selection, pageSelection, "selection"},
    {"Interactivity", "Cursors", Page_Cursors, pageCursors, "cursors"},
    {"Interactivity", "Scrolling", Page_Scrolling, pageScrolling, "scrolling"},
    {"Accessibility", "Assistive technology", Page_Accessibility, pageAccessibility, "accessibility"},
    {"Variants", "States and preferences", Page_States, pageStates, "states"},
    {"Input", "Pointer", Page_Pointer, pagePointer, "pointer"},
    {"Input", "Keys and focus", Page_Keys, pageKeys, "keys"},
    {"Input", "Text editing", Page_Editing, pageEditing, "editing"},
    {"Memos", "Memos and state", Page_Memos, pageMemos, "memos"},
    {"Time", "Time and progress", Page_Time, pageTime, "time"},
};

Page stepPage(const Features& f, int32_t step) {
    int32_t count = int32_t(countOf(kEntries));
    int32_t at = 0;
    while (at < count && kEntries[at].page != f.page)
        ++at;
    return kEntries[(at + step + count) % count].page;
}

// Adds the window's commands to its registry.
void addCommands(UiFeatures& i) {
    for (uint32_t k = 0; k < countOf(kCommands); ++k) {
        const WindowCommand& command = kCommands[k];
        i.contexts[k] = CommandContext{.features = &i.features, .index = k};
        PrCommandDesc desc{
            .id = command.id,
            .title = command.title,
            .category = command.category,
            .run = [](void* PR_NULLABLE context, PrCommandCall*) {
                const CommandContext& at = *static_cast<const CommandContext*>(context);
                kCommands[at.index].run(*at.features);
            },
            .context = &i.contexts[k],
        };
        prCommandRegistryAdd(i.commands, &desc);
    }
}

void buildSidebar(Features& f, UiBuilder& ui, PrLayoutNode parent) {
    UiElement side = ui.div(parent).w(240).shrink0().flexCol().gap(2).p(12).bg(kSidebar).borderE(1)
        .borderColor(kBorder).overflowYScroll();
    ui.div(side).px(10).py(8).textLg().semibold().text("UI Features");
    PrStringView group{};
    for (const SidebarEntry& entry : kEntries) {
        if (group != entry.group) {
            group = entry.group;
            ui.div(side).px(10).pt(14).pb(4).textXs().semibold().trackingWider().uppercase().textColor(kTextFaint)
                .text(entry.group);
        }
        bool active = f.page == entry.page;
        UiElement item = ui.div(side, entry.page + 1).px(10).py(6).rounded(6).textSm().cursorPointer();
        if (active)
            item.bg(kPanel).medium().shadowSm();
        else
            item.textColor(kTextDim).hoverBg(kHover);
        item.text(entry.label);
        if (item.clicked())
            f.page = entry.page;
    }
}

// The bar above the page: the direction that the page is laid out in.
void buildBar(Features& f, UiBuilder& ui, PrLayoutNode parent) {
    UiElement bar = ui.div(parent).flexRow().itemsCenter().gap(10).px(24).py(10).bg(kPanel).borderB(1)
        .borderColor(kBorder);
    label(ui, bar, "Direction");
    static const PrStringView kDirections[] = {"Left to right", "Right to left"};
    uint32_t direction = f.rtl ? 1 : 0;
    if (segmented(ui, bar, kDirections, countOf(kDirections), &direction))
        f.rtl = direction == 1;
}

void buildWindow(Features& f, UiBuilder& ui, PrLayoutNode root) {
    UiElement columns = ui.div(root).sizeFull().flexRow().bg(kPage).textColor(kText);
    buildSidebar(f, ui, columns);
    UiElement main = ui.div(columns).flex1().minW(0).flexCol();
    buildBar(f, ui, main);
    // Keyed by its page, so that no element of one page carries its state, as a transition or a scroll offset, to the
    // element of the next page that takes its place.
    UiElement page = ui.div(main, f.page + 1).flex1().minH(0).overflowYScroll().flexCol().gap(16).p(24);
    if (f.rtl)
        page.rtl();
    for (const SidebarEntry& entry : kEntries) {
        if (entry.page == f.page)
            entry.build(f, ui, page);
    }
}

// Prints `message` and stops the application with a failure.
void fail(UiFeatures& i, PrStringView message) {
    printError("ui_features: {}\n", message);
    prAppExit(i.app, 1);
}

// Takes the texture cache off the device, and destroys the device and every object created on it.
void closeGpu(UiFeatures& i) {
    Gpu& gpu = i.gpu;
    prTextureCacheSetDevice(i.textures, nullptr);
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
bool openGpu(UiFeatures& i) {
    Gpu& gpu = i.gpu;
    if (gpu.device != nullptr && prGpuDeviceIsReady(gpu.device) && prGpuDeviceIsLost(gpu.device)) {
        if (gpu.presenter == nullptr) {
            fail(i, "no GPU device to render with");
            return false;
        }
        closeGpu(i);
    }
    if (gpu.device == nullptr) {
        PrGpuDeviceOptions options = prGpuDeviceOptionsDefault();
        options.pool = i.pool;
        options.ready = [](void* PR_NULLABLE context, PrGpuDevice*) { prAppWake(static_cast<PrApp*>(context)); };
        options.readyContext = i.app;
        gpu.device = prGpuDeviceCreate(PrGpuBackend_Default, &options);
        if (gpu.device == nullptr) {
            fail(i, "no GPU device to render with");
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
            fail(i, "the GPU device has no renderer");
            return false;
        }
        gpu.display = prDrawDisplayCreate(gpu.device);
        prTextureCacheSetDevice(i.textures, gpu.device);
    }
    PrDrawDisplayPresenterDesc desc{
        .renderer = gpu.renderer,
        .display = gpu.display,
        .surface = prAppWindowSurface(i.window),
        .swapChain = {.intent = PrGpuSwapChainIntent_Sdr},
    };
    PrStatus status = prDrawDisplayPresenterCreate(&desc, &gpu.presenter);
    if (status == PrStatus_NotSupported)
        fail(i, "the GPU device cannot render to the window");
    return status == PrStatus_Ok;
}

// Declares a round: the window's root, and the features in its content.
void build(void* context, PrUi*, const PrUiRound*) {
    UiFeatures& i = featuresOf(context);
    PrKitWindowParts parts = prKitWindow(i.kit, {});
    buildWindow(i.features, *i.builder, parts.content);
}

// Runs the UI's rounds, records the compositor's frame at the display's pixel ratio, and renders it into the window
// cleared to the scene's canvas color.
PrAppOutput frame(void* context, PrAppWindow*, const PrAppFrame* f) {
    UiFeatures& i = featuresOf(context);
    // Until its device is ready, the window shows nothing of the application.
    if (!openGpu(i))
        return PrAppOutput{.settling = true};
    // Waits for the swap chain before building the frame, so that the frame reflects the latest input.
    prDrawDisplayPresenterWait(i.gpu.presenter);
    prTextureCacheSetTime(i.textures, f->time);
    PrUiFrameDesc desc = prUiFrameDescFromAppFrame(f);
    prUiFrame(i.ui, &desc, build, &i);
    float ratio = f->display.pixelRatio;
    PrDrawPlay play{};
    PrColor16 canvas = prLayoutCompositorPlay(i.compositor, 0, prAffine2Scale(PrVec2{ratio, ratio}), i.player, &play);
    PrDrawDisplayPresentDesc present{
        .play = &play,
        .extent = prAppFrameTargetExtent(f),
        .clear = canvas,
        .display = f->display.color,
    };
    PrStatus presented = prDrawDisplayPresenterPresent(i.gpu.presenter, &present);
    // Ends the cache's frame. The trim may evict a texture that no frame drew since the previous trim and that nothing
    // else holds.
    prTextureCacheTrim(i.textures);
    // A frame as early as the texture cache's next, as an animated image asks for.
    PrAppOutput output = prUiOutput(i.ui);
    output.frameTime = prClockTimeEarliest(output.frameTime, prTextureCacheNextFrame(i.textures));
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

// Passes the event to the UI context. A request to close the window stops the application.
void event(void* context, PrAppWindow* window, const PrAppEvent* e) {
    UiFeatures& i = featuresOf(context);
    if (e->kind == PrAppEventKind_CloseRequested) {
        prAppStop(i.app);
        return;
    }
    prUiPushEvent(i.ui, kPrUiViewportMain, e);
    prAppWindowRequestFrame(window);
}

// Captures the window's next frame through its presenter, or answers with no pixels before it has one.
void capture(void* context, PrAppCapturedFn captured, void* capturedContext) {
    PrDrawDisplayPresenter* presenter = static_cast<UiFeatures*>(context)->gpu.presenter;
    if (presenter != nullptr)
        prDrawDisplayPresenterRequestCapture(presenter, captured, capturedContext);
    else
        captured(capturedContext, PrPixelView{});
}

// Creates the file system and the resources, the host, the pool, the fonts, the layout tree and the texture cache of
// its images, the compositor, the UI context, the kit and the builder that the view builds with, the picture that the
// samples draw, and the window, whose first frame creates the GPU device.
bool start(void* context, PrApp* app) {
    UiFeatures& i = featuresOf(context);
    i.app = app;
    i.files = prFileSystemCreate(PrFileBackend_Default);
    if (i.files == nullptr) {
        printError("ui_features: the build has no file system\n");
        prAppExit(app, 1);
        return false;
    }
    i.resources = prResourcesCreate(PrResourceBackend_Default);
    if (i.resources == nullptr) {
        printError("ui_features: the program has no resources\n");
        prAppExit(app, 1);
        return false;
    }
    i.commands = prCommandRegistryCreate();
    addCommands(i);
    i.net = prAppHostAutomationRequested() ? prNetCreate(PrNetBackend_Default, prAppClock(app)) : nullptr;
    i.compress = prCompressCodecSetCreateDefault();
    PrAppHostDesc hostDesc{
        .app = app,
        .clock = prAppClock(app),
        .name = "ui_features",
        .commands = i.commands,
        .net = i.net,
        .files = i.files,
        .compress = i.compress,
    };
    i.host = prAppHostCreate(&hostDesc);
    i.pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 1);
    i.fonts = prFontSetCreate(nullptr);
    const PrFontBundle bundles[] = {PrFontBundle_Plex};
    if (prFontBundleInstall(i.fonts, i.resources, bundles, uint32_t(countOf(bundles))) == 0) {
        printError("ui_features: the font bundles among its resources could not be installed\n");
        prAppExit(i.app, 1);
        return false;
    }
    i.uiResources = create<UiResources>(i.fonts);
    i.features.picture = createPicture();
    i.shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    PrLayoutTreeDesc treeDesc{.shaper = i.shaper};
    i.tree = prLayoutTreeCreate(&treeDesc);
    PrTextureCacheDesc texturesDesc = prTextureCacheDescDefault(nullptr);
    texturesDesc.arrived = [](void* PR_NULLABLE context) { prAppWake(static_cast<PrApp*>(context)); };
    texturesDesc.arrivedContext = app;
    i.textures = prTextureCacheCreate(&texturesDesc);
    prLayoutTreeSetTextures(i.tree, i.textures);
    PrLayoutCompositorDesc compositorDesc{.clock = prAppClock(app), .canvasFilled = true};
    i.compositor = prLayoutCompositorCreate(&compositorDesc);
    i.player = prLayoutPlayerCreate();
    PrUiDesc uiDesc{.tree = i.tree, .compositor = i.compositor};
    i.ui = prUiCreate(&uiDesc);
    PrKitTheme theme = prKitThemeStudio(PrKitThemeVariant_Light, i.fonts);
    i.kit = prKitCreate(i.ui, &theme);
    UiBuilderDesc builder{.ui = i.ui, .resources = i.uiResources, .textColor = kText};
    i.builder = create<UiBuilder>(builder);
    PrAppWindowDesc desc{
        .title = "UI Features",
        .extent = {1280, 860},
        .minExtent = {900, 560},
        .handler = {.context = &i, .open = open, .frame = frame, .event = event},
    };
    if (prAppWindowCreate(app, &desc, &i.window) != PrStatus_Ok) {
        printError("ui_features: the window could not be created\n");
        prAppExit(i.app, 1);
        return false;
    }
    prAppWindowSetCapture(i.window, capture, &i);
    prUiSetWindow(i.ui, i.window);
    prAppWindowSetSemantics(i.window, prUiWindowSemantics, prUiWindowAct, i.ui);
    return true;
}

// Requests a frame of the window on a Wake event, which the device's ready callback sends.
void appEvent(void* context, PrApp*, const PrAppEvent* e) {
    UiFeatures& i = featuresOf(context);
    if (prAppHostEvent(i.host, e))
        return;
    if (e->kind == PrAppEventKind_Wake && i.window != nullptr)
        prAppWindowRequestFrame(i.window);
}

// Destroys what start and the frames created, in reverse order of creation. The device goes first, because nothing else
// holds its objects.
void shutdown(void* context, PrApp*) {
    UiFeatures& i = featuresOf(context);
    closeGpu(i);
    destroy(i.builder);
    prKitDestroy(i.kit);
    prUiDestroy(i.ui);
    prAppWindowDestroy(i.window);
    prLayoutPlayerDestroy(i.player);
    prLayoutCompositorDestroy(i.compositor);
    prLayoutTreeDestroy(i.tree);
    prTextureCacheDestroy(i.textures);
    prTextShaperDestroy(i.shaper);
    prTextureSourceRelease(i.features.picture);
    destroy(i.uiResources);
    prFontSetDestroy(i.fonts);
    prTaskPoolDestroy(i.pool);
    prAppHostDestroy(i.host);
    prCompressCodecSetDestroy(i.compress);
    prNetDestroy(i.net);
    prCommandRegistryDestroy(i.commands);
    prResourcesDestroy(i.resources);
    prFileSystemDestroy(i.files);
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    static UiFeatures features;
    // --page names the page that shows first, by its name in the sidebar's entries, and --rtl lays the pages out right
    // to left.
    for (int i = 1; i < argc; ++i) {
        PrStringView option = argv[i];
        if (option == "--rtl")
            features.features.rtl = true;
        for (const SidebarEntry& entry : kEntries) {
            if (option == "--page" && i + 1 < argc && PrStringView(argv[i + 1]) == entry.name)
                features.features.page = entry.page;
        }
    }
    PrApp* app = prAppCreate(PrAppBackend_Default, nullptr);
    if (app == nullptr) {
        printError("ui_features: the build has no platform application\n");
        return 1;
    }
    return prAppRun(app, PrAppHandler{.context = &features, .start = start, .event = appEvent, .shutdown = shutdown});
}
