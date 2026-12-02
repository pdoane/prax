// Studio's page view: a document of the web rendered by lib/html in a Studio Kit tree.

#include "pr/page_view.h"

#include "pr/alloc.h"
#include "pr/float.h"
#include "pr/html_page.h"
#include "pr/html_view.h"
#include "pr/kit_box.h"
#include "pr/layout_query.h"
#include "pr/layout_tree.h"
#include "pr/time.h"
#include "pr/ui.h"

namespace pr_impl {

namespace {

// The most time that a frame runs the document's tasks for, in milliseconds of work.
constexpr double kTaskBudget = 8;

struct PageView {
    PrKit* kit;
    PrTextFont* font;
    PrTextShaper* shaper;
    const PrImageCodecSet* PR_NULLABLE images;
    const PrCompressCodecSet* PR_NULLABLE compress;
    PrFetchNetwork* fetcher;
    PrHtmlPage* PR_NULLABLE page;
    PrHtmlView* PR_NULLABLE view;
    PrAppColorScheme scheme;
    bool schemed;                   // the document has the user's color scheme
    bool loading;
    double now;                     // the document's clock: the time of the view's last frame, in milliseconds
};

void closePage(PageView& v) {
    prHtmlViewDestroy(v.view);
    v.view = nullptr;
    prHtmlPageDestroy(v.page);
    v.page = nullptr;
}

void openPage(PageView& v) {
    PrHtmlHost host = prHtmlHostDefault();
    host.context = &v;
    host.fetcher = v.fetcher;
    host.font = v.font;
    host.shaper = v.shaper;
    host.images = v.images;
    host.textures = v.kit->textures;
    host.compress = v.compress;
    // The document's timers, animation frames and animations run on the frames' clock, which the host of the view gives
    // (PrUiRound::time).
    host.now = [](void* context) { return static_cast<PageView*>(context)->now; };
    host.loaded = [](void* context, PrHtmlPage*, PrStatus) { static_cast<PageView*>(context)->loading = false; };
    v.page = prHtmlPageCreate(&host);
    // The document fills the slot that the view's frames declare, as the content embedded by the view's id.
    PrHtmlViewDesc desc{.page = v.page, .compositor = prUiCompositor(v.kit->ui), .embed = uint64_t(uintptr_t(&v))};
    v.view = prHtmlViewCreate(&desc);
    v.schemed = false;
}

// Routes the round's input to the document: the pointer's over the document's element, in the document's own
// coordinates, and the keys and the text while the element has focus. The wheel scrolls in the compositor, the
// document's own containers first and then those around its slot.
void route(PageView& v, PrLayoutNode node) {
    PrUi* ui = v.kit->ui;
    PrUiEvents events = prUiEvents(ui, node);
    for (uint32_t i = 0; i < events.count; ++i) {
        PrAppEvent event = events.events[i];
        switch (event.kind) {
            case PrAppEventKind_PointerDown:
            case PrAppEventKind_PointerUp:
            case PrAppEventKind_PointerMove: {
                PrVec2 at{};
                if (!prUiLocalPoint(ui, node, event.pointer.position, &at))
                    break;
                event.pointer.position = at;
                prHtmlViewEvent(v.view, &event);
                break;
            }
            case PrAppEventKind_KeyDown:
            case PrAppEventKind_KeyUp:
            case PrAppEventKind_Text:
            case PrAppEventKind_CompositionUpdate:
            case PrAppEventKind_CompositionEnd:
                prHtmlViewEvent(v.view, &event);
                break;
            default:
                break;
        }
    }
    PrVec2 wheel{};
    PrVec2 pointer{};
    PrVec2 at{};
    if (prUiWheel(ui, node, &wheel) && prUiPointer(ui, nullptr, &pointer) && prUiLocalPoint(ui, node, pointer, &at)) {
        PrAppEvent scroll{.kind = PrAppEventKind_Scroll, .time = prUiCurrentRound(ui)->time};
        scroll.scroll = PrAppScrollEvent{.position = at, .delta = wheel};
        prHtmlViewEvent(v.view, &scroll);
    }
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrPageView : PageView {};

PrPageView* prPageViewCreate(const PrPageViewDesc* desc) {
    PrPageView* v = allocZeroed<PrPageView>();
    v->kit = desc->kit;
    v->font = desc->font;
    prTextFontRetain(v->font);
    v->shaper = desc->shaper;
    v->images = desc->images;
    v->compress = desc->compress;
    v->fetcher = desc->fetcher;
    openPage(*v);
    return v;
}

void prPageViewDestroy(PrPageView* PR_NULLABLE view) {
    if (view == nullptr)
        return;
    closePage(*view);
    prTextFontRelease(view->font);
    prMemoryFree(view);
}

void prPageViewLoad(PrPageView* view, PrStringView url, PrStringView contentType, PrByteView bytes) {
    PageView& v = *view;
    closePage(v);
    openPage(v);
    PrHtmlResponseHeaders headers{.contentType = contentType};
    v.loading = prHtmlPageBeginLoad(v.page, url, &headers) == PrStatus_Ok;
    if (!v.loading)
        return;
    prHtmlPageAppendLoad(v.page, PrStringView{reinterpret_cast<const char*>(bytes.data), bytes.size});
    prHtmlPageEndLoad(v.page);
}

void prPageViewFrame(PrPageView* view, PrLayoutNode parent) {
    PageView& v = *view;
    PrKit* kit = v.kit;
    PrUi* ui = kit->ui;
    PrDomAgent* agent = prHtmlPageAgent(v.page);
    // The clock never goes back, though a host's frames may.
    double now = prUiCurrentRound(ui)->time * 1000;
    v.now = now > v.now ? now : v.now;
    PrTimePerf began = prTimePerfNow();
    bool ran = false;
    while (prTimePerfMilliseconds(began, prTimePerfNow()) < kTaskBudget && prDomAgentNextTaskDelay(agent) == 0 &&
            prDomAgentRunTask(agent))
        ran = true;
    PrAppUserPreferences preferences = prUiUserPreferences(ui);
    if (!v.schemed || preferences.colorScheme != v.scheme) {
        prHtmlViewSetUserPreferences(v.view, &preferences);
        v.scheme = preferences.colorScheme;
        v.schemed = true;
    }
    // While the document loads or its tasks run, what it shows changes, and the next frame shows it again.
    bool busy = v.loading || prHtmlPageIsFetching(v.page) || prDomAgentNextTaskDelay(agent) >= 0;
    if (busy || ran) {
        prUiRequestFrame(ui);
    }

    // The document fills the view, as a browser's viewport does, and scrolls itself.
    PrLayoutTree* tree = kit->tree;
    PrLayoutNode document = prLayoutTreeFrameReplaced(tree, parent, 0, 0);
    prKitPlace(kit, document, {.width = prKitPercent(100), .height = prKitPercent(100), .flex = PrKitFlex_Fixed});
    // The document takes focus, and the keys while it has it, and the wheel over it.
    prUiSetFlags(ui, document, PrUiFlag_Pressable | PrUiFlag_Focusable | PrUiFlag_Wheel);
    PrLayoutContent content{.kind = PrLayoutContentKind_Embed, .embed = uint64_t(uintptr_t(&v))};
    prLayoutTreeFrameSetContent(tree, document, &content);
    // The document's viewport is the slot's box as the last layout placed it, and the view commits what it shows now.
    PrRect bounds = prLayoutRectToPx(prLayoutNodeBounds(tree, document, PrLayoutCoordinates_Viewport));
    if (bounds.right > bounds.left && bounds.bottom > bounds.top)
        prHtmlViewSetViewport(v.view, PrVec2{bounds.right - bounds.left, bounds.bottom - bounds.top});
    prHtmlViewFlush(v.view);
    route(v, document);
}

PrHtmlPage* prPageViewPage(const PrPageView* view) {
    return view->page;
}
