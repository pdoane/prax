// The view that the embedding examples share: a counter, over lib/ui, lib/draw and lib/gpu.

#include "embed/embed_view.h"

#include "pr/blob.h"
#include "pr/clock_select.h"
#include "pr/construct.h"
#include "pr/draw_display.h"
#include "pr/draw_list.h"
#include "pr/draw_renderer.h"
#include "pr/draw_select.h"
#include "pr/file_select.h"
#include "pr/font.h"
#include "pr/font_select.h"
#include "pr/font_set.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/integer.h"
#include "pr/layout_compositor.h"
#include "pr/layout_tree.h"
#include "pr/print.h"
#include "pr/task_select.h"
#include "pr/text.h"
#include "pr/text_select.h"
#include "pr/ui.h"
#include "pr/ui_element.h"

using namespace pr;

struct EmbedView {
    EmbedViewWakeFn wake = nullptr;
    void* wakeContext = nullptr;
    uint32_t count = 0;

    PrClock* clock = nullptr;
    PrClockTime lastFrame{};    // absent before the first
    PrFileSystem* files = nullptr;
    PrTaskPool* pool = nullptr;
    PrFontSet* fonts = nullptr;
    PrFontSystem* system = nullptr;
    PrTextShaper* shaper = nullptr;
    PrLayoutTree* tree = nullptr;
    PrLayoutCompositor* compositor = nullptr;
    PrDrawList* list = nullptr;
    PrUi* ui = nullptr;
    UiResources* resources = nullptr;
    UiBuilder* builder = nullptr;

    // The device and what is made on it, once the device is ready. A lost device is replaced with all of them.
    PrGpuDevice* PR_NULLABLE device = nullptr;
    PrDrawRenderer* PR_NULLABLE renderer = nullptr;
    PrDrawDisplay* PR_NULLABLE display = nullptr;
    PrDrawPresenter* PR_NULLABLE presenter = nullptr;
    PrGpuSwapChain* PR_NULLABLE swapChain = nullptr;
    bool failed = false;        // no device can draw the view
};

namespace {

constexpr PrColor kPage = prColorFromHex(0x101820);
constexpr PrColor kText = prColorFromHex(0xf4f6f8);
constexpr PrColor kMuted = prColorFromHex(0x9aa7b4);
constexpr PrColor kAccent = prColorFromHex(0x2f7df6);
constexpr PrColor kAccentLight = prColorFromHex(0x5b9aff);

void build(void* context, PrUi*, const PrUiRound*) {
    EmbedView& v = *static_cast<EmbedView*>(context);
    UiBuilder& ui = *v.builder;
    PrLayoutNode page = ui.window(kPage).flexCol().itemsCenter().justifyCenter().gap(12).textColor(kText);
    ui.div(page).textSm().textColor(kMuted).text("Drawn by Prax");
    char digits[kPrU64TextMaxBytes];
    ui.div(page).text3xl().bold().text(PrStringView{digits, prU64FormatDecimal(v.count, digits)});
    UiElement button = ui.div(page).px(20).py(10).rounded(8).bg(kAccent).hoverBg(kAccentLight).semibold()
        .cursorPointer().text("Count");
    if (button.clicked()) {
        ++v.count;
        prUiRequestRound(v.ui, PrUiRoundTiming_ThisFrame);
    }
}

void closeDevice(EmbedView& v) {
    prGpuSwapChainDestroy(v.swapChain);
    prDrawPresenterDestroy(v.presenter);
    prDrawDisplayDestroy(v.display);
    prDrawRendererDestroy(v.renderer);
    prGpuDeviceDestroy(v.device);
    v.swapChain = nullptr;
    v.presenter = nullptr;
    v.display = nullptr;
    v.renderer = nullptr;
    v.device = nullptr;
}

void fail(EmbedView& v, PrStringView message) {
    printError("embed: {}\n", message);
    v.failed = true;
}

// Returns true if the view can draw to `surface`. Creates the device on the pool, which wakes the host once it is
// ready, and what is made on it.
bool openDevice(EmbedView& v, const PrSurface& surface) {
    if (v.failed)
        return false;
    if (v.device != nullptr && prGpuDeviceIsReady(v.device) && prGpuDeviceIsLost(v.device)) {
        if (v.presenter == nullptr) {
            fail(v, "no GPU device to draw with");
            return false;
        }
        closeDevice(v);
    }
    if (v.device == nullptr) {
        PrGpuDeviceOptions options = prGpuDeviceOptionsDefault();
        options.pool = v.pool;
        options.ready = [](void* PR_NULLABLE context, PrGpuDevice*) {
            EmbedView& view = *static_cast<EmbedView*>(context);
            view.wake(view.wakeContext);
        };
        options.readyContext = &v;
        v.device = prGpuDeviceCreate(PrGpuBackend_Default, &options);
        if (v.device == nullptr) {
            fail(v, "no GPU device to draw with");
            return false;
        }
    }
    if (!prGpuDeviceIsReady(v.device) || prGpuDeviceIsLost(v.device))
        return false;
    if (v.renderer == nullptr) {
        if (prDrawRendererCreate(PrDrawRendererBackend_Default, v.device, nullptr, &v.renderer) != PrStatus_Ok) {
            fail(v, "the GPU device has no renderer");
            return false;
        }
        v.display = prDrawDisplayCreate(v.device);
        v.presenter = prDrawPresenterCreate(v.renderer, v.display);
    }
    PrGpuSwapChainDesc desc{.intent = PrGpuSwapChainIntent_Sdr};
    PrStatus status = prGpuSwapChainEnsure(v.device, surface, &desc, &v.swapChain);
    if (status == PrStatus_NotSupported)
        fail(v, "the GPU device cannot draw to the host's surface");
    return status == PrStatus_Ok;
}

} // namespace

EmbedView* embedViewCreate(EmbedViewWakeFn wake, void* PR_NULLABLE context) {
    EmbedView* v = create<EmbedView>();
    v->wake = wake;
    v->wakeContext = context;
    v->clock = prClockCreate(PrClockBackend_Default);
    v->files = prFileSystemCreate(PrFileBackend_Default);
    v->pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 1);
    v->fonts = prFontSetCreate(nullptr);
    v->system = prFontSystemCreate(PrFontSystemBackend_Default, v->files);
    if (v->system != nullptr)
        prFontSetSetSystem(v->fonts, v->system);
    v->shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    PrLayoutTreeDesc tree{.shaper = v->shaper};
    v->tree = prLayoutTreeCreate(&tree);
    PrLayoutCompositorDesc compositor{.clock = v->clock, .canvasFilled = true};
    v->compositor = prLayoutCompositorCreate(&compositor);
    v->list = prDrawListCreate();
    PrUiDesc ui{.tree = v->tree, .compositor = v->compositor};
    v->ui = prUiCreate(&ui);
    v->resources = create<UiResources>(v->fonts);
    UiBuilderDesc builder{.ui = v->ui, .resources = v->resources};
    v->builder = create<UiBuilder>(builder);
    return v;
}

void embedViewDestroy(EmbedView* PR_NULLABLE view) {
    if (view == nullptr)
        return;
    closeDevice(*view);
    destroy(view->builder);
    destroy(view->resources);
    prUiDestroy(view->ui);
    prDrawListRelease(view->list);
    prLayoutCompositorDestroy(view->compositor);
    prLayoutTreeDestroy(view->tree);
    prTextShaperDestroy(view->shaper);
    prFontSetDestroy(view->fonts);
    prFontSystemDestroy(view->system);
    prTaskPoolDestroy(view->pool);
    prFileSystemDestroy(view->files);
    prClockDestroy(view->clock);
    destroy(view);
}

void embedViewAddFont(EmbedView* view, const void* bytes, size_t size) {
    const PrBlob* file = prBlobCopy(PrByteView{static_cast<const uint8_t*>(bytes), size});
    const PrFont* font = nullptr;
    if (prFontCreate(file, 0, nullptr, &font) == PrStatus_Ok) {
        PrFontFaceDescriptor descriptor = prFontFaceDescriptorDefault();
        prFontSetAdd(view->fonts, &descriptor, font);
        PrFontFallbackFamily family{.family = prFontSetFamily(view->fonts, prFontSetFamilyCount(view->fonts) - 1)};
        prFontSetSetFallbackFamilies(view->fonts, &family, 1);
    } else {
        printError("embed: the host's font is not one\n");
    }
    prFontRelease(font);
    prBlobRelease(file);
}

bool embedViewFrame(EmbedView* view, PrSurface surface, PrVec2 extent, float pixelRatio) {
    EmbedView& v = *view;
    PrUVec2 pixels{uint32_t(extent.x * pixelRatio + 0.5f), uint32_t(extent.y * pixelRatio + 0.5f)};
    if (surface.handle == nullptr || pixels.x == 0 || pixels.y == 0 || !openDevice(v, surface))
        return false;
    prGpuSwapChainWait(v.swapChain);
    PrClockTime now = prClockNow(v.clock);
    PrUiFrameDesc frame{
        .time = now,
        .delta = prClockTimeIsNone(v.lastFrame) ? 0 : now - v.lastFrame,
        .extent = extent,
        .display = prAppDisplayDefault(),
    };
    frame.display.pixelRatio = pixelRatio;
    v.lastFrame = now;
    prUiFrame(v.ui, &frame, build, &v);
    prDrawListClear(v.list);
    PrColor16 canvas = prLayoutCompositorPlay(v.compositor, 0, prAffine2Scale(PrVec2{pixelRatio, pixelRatio}), v.list);
    PrDrawPresentDesc present{.list = v.list, .extent = pixels, .clear = canvas, .display = frame.display.color};
    prDrawPresenterPresent(v.presenter, v.swapChain, &present);
    return prUiOutput(v.ui).wantsFrame;
}

void embedViewReleaseSurface(EmbedView* view) {
    prGpuSwapChainDestroy(view->swapChain);
    view->swapChain = nullptr;
}

void embedViewPointer(EmbedView* view, PrAppEventKind kind, PrAppPointerType type, uint32_t id, PrVec2 position) {
    PrAppEvent event{};
    event.kind = kind;
    event.time = prClockNow(view->clock);
    event.pointer.position = position;
    event.pointer.type = type;
    event.pointer.primary = true;
    event.pointer.clicks = 1;
    event.pointer.id = id;
    prUiPushEvent(view->ui, kPrUiViewportMain, &event);
}

uint32_t embedViewCount(const EmbedView* view) {
    return view->count;
}

void embedViewSetCount(EmbedView* view, uint32_t count) {
    view->count = count;
}
