// The reader for HTML messages (html_reader.h).

#include "apps/courier/html_reader.h"

#include "pr/app_shell.h"
#include "pr/array.h"
#include "pr/atomic.h"
#include "pr/clock.h"
#include "pr/dom.h"
#include "pr/html.h"
#include "pr/html_mail.h"
#include "pr/html_view.h"
#include "pr/kit_box.h"
#include "pr/layout_frame.h"
#include "pr/layout_query.h"
#include "pr/layout_tree.h"
#include "pr/net_null.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/ui.h"

namespace courier {

// The mail page and what it runs on. A reader without a remote fetcher runs the page's fetcher on a null network, on
// the window's thread, whose clock stands still, since nothing on it waits.
struct HtmlReader {
    HtmlReaderDesc desc;
    uint64_t embed = 0;             // the compositor's id of the page, which no other reader has had
    PrDomAgent* agent = nullptr;
    PrClock* PR_NULLABLE netClock = nullptr;
    PrNet* PR_NULLABLE ownNet = nullptr;
    PrHtmlMail* mail = nullptr;
    PrHtmlView* view = nullptr;
    PrLayoutNode node = kPrLayoutNodeNone;
    bool showing = false;
};

namespace {

// Passes a link that the user followed to the owner. The page's agent runs on the window's thread.
void follow(void* PR_NULLABLE context, PrStringView url) {
    HtmlReader& r = *static_cast<HtmlReader*>(context);
    if (r.desc.follow != nullptr)
        r.desc.follow(r.desc.followContext, url);
}

// Routes the round's input over the slot to the page, in the slot's coordinates.
void routeInput(HtmlReader& r, PrUi* ui) {
    PrUiEvents events = prUiEvents(ui, r.node);
    for (uint32_t i = 0; i < events.count; ++i) {
        PrAppEvent event = events.events[i];
        PrVec2 at{};
        if (prAppEventPosition(&event, &at)) {
            PrVec2 local{};
            if (!prUiLocalPoint(ui, r.node, at, &local))
                continue;
            prAppEventSetPosition(&event, local);
        }
        prHtmlViewEvent(r.view, &event);
    }
}

} // namespace

HtmlReader* htmlReaderCreate(const HtmlReaderDesc& desc) {
    HtmlReader* r = new HtmlReader;
    static Atomic<uint64_t> embeds;
    r->embed = embeds.fetchAddRelaxed(1) + 1;
    r->desc = desc;
    r->agent = prDomAgentCreate(desc.clock, nullptr);
    if (desc.app != nullptr) {
        prDomAgentSetWake(r->agent, [](void* PR_NULLABLE context) { prAppWake(static_cast<PrApp*>(context)); }, desc.app);
    }
    PrNet* net = nullptr;
    if (desc.remote != nullptr) {
        net = prFetchNetworkNet(desc.remote);
    } else {
        r->netClock = prClockManualCreate(0, PrTimeSystem{});
        r->ownNet = prNetNullCreate(r->netClock);
        net = r->ownNet;
    }
    PrHtmlHost host = prHtmlHostDefault(nullptr);
    host.context = r;
    host.agent = r->agent;
    host.fetcher = desc.remote;
    host.font = desc.font;
    host.shaper = desc.shaper;
    host.images = desc.images;
    host.textures = desc.textures;
    host.compress = desc.compress;
    PrHtmlMailDesc mail{.host = host, .net = net, .follow = follow, .followContext = r};
    r->mail = prHtmlMailCreate(&mail);
    PrHtmlViewDesc view = {.page = prHtmlMailPage(r->mail), .compositor = desc.compositor, .embed = r->embed};
    r->view = prHtmlViewCreate(&view);
    prHtmlViewSetWindow(r->view, desc.window);
    return r;
}

void htmlReaderDestroy(HtmlReader* PR_NULLABLE reader) {
    if (reader == nullptr)
        return;
    prHtmlViewDestroy(reader->view);
    prHtmlMailDestroy(reader->mail);
    prDomAgentDestroy(reader->agent);
    prNetDestroy(reader->ownNet);
    prClockDestroy(reader->netClock);
    delete reader;
}

void htmlReaderShow(HtmlReader* reader, const PrMimeMessage* message, uint32_t part, PrHtmlMailRemote remote) {
    reader->showing = true;
    prHtmlMailShow(reader->mail, message, part, remote);
}

uint32_t htmlReaderBlockedRequests(const HtmlReader* reader) {
    return prHtmlMailBlockedCount(reader->mail);
}

bool htmlReaderShowPart(HtmlReader* reader, const PrMimeMessage* message, uint32_t index) {
    reader->showing = prHtmlMailShowPart(reader->mail, message, index);
    return reader->showing;
}

void htmlReaderClear(HtmlReader* reader) {
    if (!reader->showing)
        return;
    reader->showing = false;
    prHtmlMailClear(reader->mail);
}

PrLayoutNode htmlReaderPlace(HtmlReader* reader, PrKit* kit, PrLayoutNode parent, PrUiKey key) {
    HtmlReader& r = *reader;
    r.node = prLayoutTreeFrameReplaced(kit->tree, parent, prUiLayoutKey(kit->ui, parent, key), 0);
    // The page fills the pane in both directions, so its viewport, which tracks its box, tracks the pane.
    prKitPlace(kit, r.node, {.width = prKitFill(), .flex = PrKitFlex_Fill});
    PrLayoutContent content{.kind = PrLayoutContentKind_Embed, .embed = reader->embed};
    prLayoutTreeFrameSetContent(kit->tree, r.node, &content);
    PrRect box = prLayoutRectToPx(prLayoutNodeBounds(kit->tree, r.node, PrLayoutCoordinates_Viewport));
    if (box.right > box.left && box.bottom > box.top)
        prHtmlViewSetViewport(r.view, PrVec2{box.right - box.left, box.bottom - box.top});
    prHtmlViewFlush(r.view);
    // The page receives pointer and wheel input over it, and key input once a press focuses it, such as to copy a
    // selection.
    prUiSetFlags(kit->ui, r.node, PrUiFlag_Pressable | PrUiFlag_Focusable | PrUiFlag_Wheel);
    routeInput(r, kit->ui);
    prUiSetCursor(kit->ui, r.node, prHtmlViewOutput(r.view).cursor);
    return r.node;
}

bool htmlReaderRun(HtmlReader* reader) {
    HtmlReader& r = *reader;
    bool ran = false;
    // Without a remote fetcher, fetches are answered on the null network's loop, and the agent runs what they deliver.
    for (uint32_t round = 0; round < 16; ++round) {
        bool fetched = r.ownNet != nullptr && prNetNullRun(r.ownNet);
        bool tasks = false;
        while (prDomAgentNextTaskDelay(r.agent) == 0 && prDomAgentRunTask(r.agent))
            tasks = true;
        if (!fetched && !tasks)
            break;
        ran = true;
    }
    return ran;
}

PrHtmlPage* htmlReaderPage(HtmlReader* reader) {
    return prHtmlMailPage(reader->mail);
}

void htmlReaderSetDisplay(HtmlReader* reader, const PrAppDisplay& display, const PrAppUserPreferences& preferences) {
    prHtmlViewSetDisplay(reader->view, &display);
    prHtmlViewSetUserPreferences(reader->view, &preferences);
}

} // namespace courier
