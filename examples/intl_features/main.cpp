// The internationalization features: each service of lib/locale, lib/intl and lib/date_time, for a locale that the bar
// at the top names, in a window of the platform built with lib/ui's elements, to try by hand.
//
// main() runs the platform's application. Its callbacks create the window and what it renders with: the GPU device, the
// layout tree and compositor, the UI context, the kit that draws the window's chrome, and the builder of the model's
// (Features) elements. The fonts are the Complete bundle's on every platform, so that every script shows alike. The
// pages are in the pages_*.cpp files.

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
#include "pr/ui.h"

#include "examples/intl_features/features.h"
#include "examples/intl_features/pages_dates.h"
#include "examples/intl_features/pages_locale.h"
#include "examples/intl_features/pages_numbers.h"
#include "examples/intl_features/pages_region.h"
#include "examples/intl_features/pages_text.h"
#include "examples/intl_features/theme.h"

namespace {

using namespace intl_features;
using namespace pr;

// The GPU objects that the window renders with: the device, its renderer, the display shader and the window's
// presenter. They are created once the device is ready. If the device is lost, all of them are destroyed and created
// again on a new device. Nothing else holds objects of the device.
struct Gpu {
    PrGpuDevice* PR_NULLABLE device = nullptr;
    PrDrawRenderer* PR_NULLABLE renderer = nullptr;
    PrDrawDisplay* PR_NULLABLE display = nullptr;
    PrDrawDisplayPresenter* PR_NULLABLE presenter = nullptr;
};

// The model and everything main composes for its window. `pool` creates the GPU device, so that the window shows before
// the device is ready.
struct IntlFeatures {
    Features features;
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
    PrTextShaper* PR_NULLABLE shaper = nullptr;
    UiResources* PR_NULLABLE uiResources = nullptr;
    PrLayoutTree* PR_NULLABLE tree = nullptr;
    PrLayoutCompositor* PR_NULLABLE compositor = nullptr;
    PrLayoutPlayer* PR_NULLABLE player = nullptr;
    PrUi* PR_NULLABLE ui = nullptr;
    PrKit* PR_NULLABLE kit = nullptr;
    UiBuilder* PR_NULLABLE builder = nullptr;
    Gpu gpu;
};

IntlFeatures& intlOf(void* context) {
    return *static_cast<IntlFeatures*>(context);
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
    {"Locales", "Identifier", Page_Locale, pageLocale, "locale"},
    {"Locales", "Plural rules", Page_Plurals, pagePlurals, "plurals"},
    {"Numbers", "Decimals and percents", Page_Numbers, pageNumbers, "numbers"},
    {"Numbers", "Currencies", Page_Currency, pageCurrency, "currency"},
    {"Numbers", "Units", Page_Units, pageUnits, "units"},
    {"Numbers", "Ranges", Page_Ranges, pageRanges, "ranges"},
    {"Regions", "Conventions", Page_Region, pageRegion, "region"},
    {"Regions", "Time zones", Page_TimeZones, pageTimeZones, "time-zones"},
    {"Dates", "Dates and times", Page_Dates, pageDates, "dates"},
    {"Dates", "Date ranges", Page_DateRanges, pageDateRanges, "date-ranges"},
    {"Dates", "Relative times", Page_RelativeTimes, pageRelativeTimes, "relative-times"},
    {"Dates", "Durations", Page_Durations, pageDurations, "durations"},
    {"Text", "Lists", Page_Lists, pageLists, "lists"},
    {"Text", "Display names", Page_DisplayNames, pageDisplayNames, "display-names"},
    {"Text", "Segments", Page_Segments, pageSegments, "segments"},
    {"Text", "Collation", Page_Collation, pageCollation, "collation"},
};

// Locales that differ in what the services write: scripts, digits, directions, plural rules, calendars and keywords.
constexpr PrStringView kSamples[] = {
    "en-US", "en-GB", "de-CH", "fr-CA", "es-419", "pt-BR", "pl", "cy", "ar-EG",
    "ar-EG-u-nu-latn", "he-IL", "fa-IR", "hi-IN", "bn-BD", "th-TH-u-nu-thai",
    "zh-Hant-TW", "ja-JP-u-ca-japanese", "ko-KR", "sr-Latn-RS",
    "en-US-u-rg-gbzzzz",
};

void buildSidebar(Features& f, UiBuilder& ui, PrLayoutNode parent) {
    UiElement side = ui.div(parent).w(230).shrink0().flexCol().gap(2).p(12).bg(kSidebar).borderR(1)
        .borderColor(kBorder).overflowYScroll();
    ui.div(side).px(10).py(8).textLg().semibold().text("Intl Features");
    PrStringView group{};
    for (const SidebarEntry& entry : kEntries) {
        if (group != entry.group) {
            group = entry.group;
            ui.div(side).px(10).pt(14).pb(4).textXs().semibold().tracking(0.8f).uppercase().textColor(kTextFaint)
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

// The bar of the locale: its field, and chips of the user's languages and of the samples.
void buildLocaleBar(Features& f, UiBuilder& ui, PrLayoutNode parent) {
    UiElement bar = ui.div(parent).flexCol().gap(10).px(24).py(16).bg(kPanel).borderB(1).borderColor(kBorder);
    if (textField(ui, bar, "locale", "Locale", f.typed)) {
        String typed = f.typed;
        setLocale(f, typed);
    }
    UiElement chips = ui.div(bar).flexRow().flexWrap().itemsCenter().gap(6);
    ui.div(chips).textXs().textColor(kTextDim).mr(4).text("Yours");
    PrStringView rest = f.languages;
    while (rest.size > 0) {
        size_t comma = 0;
        while (comma < rest.size && rest.data[comma] != ',')
            ++comma;
        PrStringView language{rest.data, comma};
        if (chip(ui, chips, prHashString(language, 1), language, f.typed == language))
            setLocale(f, language);
        rest = comma < rest.size ? PrStringView{rest.data + comma + 1, rest.size - comma - 1} : PrStringView{};
    }
    ui.div(chips).textXs().textColor(kTextDim).ml(12).mr(4).text("Samples");
    for (PrStringView sample : kSamples) {
        if (chip(ui, chips, prHashString(sample, 2), sample, f.typed == sample))
            setLocale(f, sample);
    }
}

void buildWindow(Features& f, UiBuilder& ui, PrLayoutNode root) {
    UiElement columns = ui.div(root).sizeFull().flexRow().bg(kPage).textColor(kText);
    buildSidebar(f, ui, columns);
    UiElement main = ui.div(columns).flex1().minW(0).flexCol();
    buildLocaleBar(f, ui, main);
    UiElement page = ui.div(main).flex1().minH(0).overflowYScroll().flexCol().gap(16).p(24);
    for (const SidebarEntry& entry : kEntries) {
        if (entry.page == f.page)
            entry.build(f, ui, page);
    }
}

// Prints `message` and stops the application with a failure.
void fail(IntlFeatures& i, PrStringView message) {
    printError("intl_features: {}\n", message);
    prAppExit(i.app, 1);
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
bool openGpu(IntlFeatures& i) {
    Gpu& gpu = i.gpu;
    if (gpu.device != nullptr && prGpuDeviceIsReady(gpu.device) && prGpuDeviceIsLost(gpu.device)) {
        if (gpu.presenter == nullptr) {
            fail(i, "no GPU device to render with");
            return false;
        }
        closeGpu(gpu);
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
    IntlFeatures& i = intlOf(context);
    PrKitWindowParts parts = prKitWindow(i.kit, {});
    buildWindow(i.features, *i.builder, parts.content);
}

// Runs the UI's rounds, records the compositor's frame at the display's pixel ratio, and renders it into the window
// cleared to the scene's canvas color.
PrAppOutput frame(void* context, PrAppWindow*, const PrAppFrame* f) {
    IntlFeatures& i = intlOf(context);
    // Until its device is ready, the window shows nothing of the application.
    if (!openGpu(i))
        return PrAppOutput{.settling = true};
    // Waits for the swap chain before building the frame, so that the frame reflects the latest input.
    prDrawDisplayPresenterWait(i.gpu.presenter);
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
    PrAppOutput output = prUiOutput(i.ui);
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
    IntlFeatures& i = intlOf(context);
    if (e->kind == PrAppEventKind_CloseRequested) {
        prAppStop(i.app);
        return;
    }
    prUiPushEvent(i.ui, kPrUiViewportMain, e);
    prAppWindowRequestFrame(window);
}

// Captures the window's next frame through its presenter, or answers with no pixels before it has one.
void capture(void* context, PrAppCapturedFn captured, void* capturedContext) {
    PrDrawDisplayPresenter* presenter = static_cast<IntlFeatures*>(context)->gpu.presenter;
    if (presenter != nullptr)
        prDrawDisplayPresenterRequestCapture(presenter, captured, capturedContext);
    else
        captured(capturedContext, PrPixelView{});
}

// Reads the user's languages and the local time zone, and creates the file system and the resources, the host, the
// pool, the fonts, the layout tree, the compositor, the UI context, the kit and the builder that the view builds with,
// and the window, whose first frame creates the GPU device.
bool start(void* context, PrApp* app) {
    IntlFeatures& i = intlOf(context);
    i.app = app;
    i.files = prFileSystemCreate(PrFileBackend_Default);
    if (i.files == nullptr) {
        printError("intl_features: the build has no file system\n");
        prAppExit(app, 1);
        return false;
    }
    i.clock = prAppClock(app);
    i.resources = prResourcesCreate(PrResourceBackend_Default);
    if (i.resources == nullptr) {
        printError("intl_features: the program has no resources\n");
        prAppExit(app, 1);
        return false;
    }
    i.commands = prCommandRegistryCreate();
    i.net = prAppHostAutomationRequested() ? prNetCreate(PrNetBackend_Default, i.clock) : nullptr;
    i.compress = prCompressCodecSetCreateDefault();
    PrAppHostDesc hostDesc{
        .app = app,
        .clock = i.clock,
        .name = "intl_features",
        .commands = i.commands,
        .net = i.net,
        .files = i.files,
        .compress = i.compress,
    };
    i.host = prAppHostCreate(&hostDesc);
    i.features.app = app;
    i.features.clock = i.clock;
    refreshLanguages(i.features);
    refreshTimeZone(i.features);
    i.pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 1);
    i.fonts = prFontSetCreate(nullptr);
    const PrFontBundle bundles[] = {PrFontBundle_Complete};
    if (prFontBundleInstall(i.fonts, i.resources, bundles, uint32_t(countOf(bundles))) == 0) {
        printError("intl_features: the font bundles among its resources could not be installed\n");
        prAppExit(i.app, 1);
        return false;
    }
    i.uiResources = create<UiResources>(i.fonts);
    i.shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    PrLayoutTreeDesc treeDesc{.shaper = i.shaper};
    i.tree = prLayoutTreeCreate(&treeDesc);
    PrLayoutCompositorDesc compositorDesc{.clock = i.clock, .canvasFilled = true};
    i.compositor = prLayoutCompositorCreate(&compositorDesc);
    i.player = prLayoutPlayerCreate();
    PrUiDesc uiDesc{.tree = i.tree, .compositor = i.compositor};
    i.ui = prUiCreate(&uiDesc);
    PrKitTheme theme = prKitThemeStudio(PrKitThemeVariant_Light, i.fonts);
    i.kit = prKitCreate(i.ui, &theme);
    UiBuilderDesc builder{.ui = i.ui, .resources = i.uiResources, .textColor = kText};
    i.builder = create<UiBuilder>(builder);
    PrAppWindowDesc desc{
        .title = "Intl Features",
        .extent = {1280, 860},
        .minExtent = {900, 560},
        .handler = {.context = &i, .open = open, .frame = frame, .event = event},
    };
    if (prAppWindowCreate(app, &desc, &i.window) != PrStatus_Ok) {
        printError("intl_features: the window could not be created\n");
        prAppExit(i.app, 1);
        return false;
    }
    prAppWindowSetCapture(i.window, capture, &i);
    prUiSetWindow(i.ui, i.window);
    prAppWindowSetSemantics(i.window, prUiWindowSemantics, prUiWindowAct, i.ui);
    return true;
}

// Requests a frame of the window on a Wake event, which the device's ready callback sends. The user's languages are
// read again when they change, which changes the default locale, and so is the local time zone.
void appEvent(void* context, PrApp*, const PrAppEvent* e) {
    IntlFeatures& i = intlOf(context);
    if (prAppHostEvent(i.host, e))
        return;
    if (e->kind == PrAppEventKind_LocaleChanged)
        refreshLanguages(i.features);
    if (e->kind == PrAppEventKind_TimeZoneChanged)
        refreshTimeZone(i.features);
    bool redraw = e->kind == PrAppEventKind_Wake || e->kind == PrAppEventKind_LocaleChanged ||
        e->kind == PrAppEventKind_TimeZoneChanged;
    if (redraw && i.window != nullptr)
        prAppWindowRequestFrame(i.window);
}

// Destroys what start and the frames created, in reverse order of creation. The device goes first, because nothing else
// holds its objects.
void shutdown(void* context, PrApp*) {
    IntlFeatures& i = intlOf(context);
    closeGpu(i.gpu);
    destroy(i.builder);
    prKitDestroy(i.kit);
    prUiDestroy(i.ui);
    prAppWindowDestroy(i.window);
    prLayoutPlayerDestroy(i.player);
    prLayoutCompositorDestroy(i.compositor);
    prLayoutTreeDestroy(i.tree);
    prTextShaperDestroy(i.shaper);
    destroy(i.uiResources);
    prFontSetDestroy(i.fonts);
    prTaskPoolDestroy(i.pool);
    i.features.app = nullptr;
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
    static IntlFeatures intl;
    // --locale names the locale in place of the user's first language, and --page the page that shows first, by its
    // name in the sidebar's entries.
    for (int i = 1; i + 1 < argc; ++i) {
        PrStringView option = argv[i];
        PrStringView value = argv[i + 1];
        if (option == "--locale")
            setLocale(intl.features, value);
        for (const SidebarEntry& entry : kEntries) {
            if (option == "--page" && value == entry.name)
                intl.features.page = entry.page;
        }
    }
    PrApp* app = prAppCreate(PrAppBackend_Default, nullptr);
    if (app == nullptr) {
        printError("intl_features: the build has no platform application\n");
        return 1;
    }
    return prAppRun(app, PrAppHandler{.context = &intl, .start = start, .event = appEvent, .shutdown = shutdown});
}
