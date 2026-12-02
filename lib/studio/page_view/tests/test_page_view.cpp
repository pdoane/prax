#include "pr/array.h"
#include "pr/fetch_intercept.h"
#include "pr/html.h"
#include "pr/kit_box.h"
#include "pr/layout_query.h"
#include "pr/mutex.h"
#include "pr/net.h"
#include "pr/page_view.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/thread.h"

#include "tools/harness/kit_fixture.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

// A page view over a kit fixture, whose fetches are recorded and answered as not found.
struct Viewed {
    KitFixture f;
    PrNet* net = prNetCreate(PrNetBackend_Default);
    PrFetchNetwork* fetcher = nullptr;
    PrTextFont* font = nullptr;
    PrPageView* view = nullptr;
    PrMutex mutex{};
    Array<String> fetched;
    PrLayoutNode box = kPrLayoutNodeNone;

    Viewed() {
        prMutexInit(&mutex);
        PrFetchInterceptDesc fetch{
            .net = net,
            .request = [](void* context, PrFetchInterceptRequest* request) {
                Viewed& v = *static_cast<Viewed*>(context);
                prMutexLock(&v.mutex);
                v.fetched.push(String(request->desc.url));
                prMutexUnlock(&v.mutex);
                PrFetchInterceptResponse missing{.status = 404, .type = PrFetchResponseType_Basic};
                prFetchInterceptRequestRespond(request, &missing);
            },
            .context = this,
        };
        fetcher = prFetchInterceptCreate(&fetch);
        PrTextFontDesc desc{.set = f.fonts, .style = prFontStyleDefault()};
        font = prTextFontCreate(&desc);
        PrPageViewDesc page{.kit = f.kit, .font = font, .shaper = f.shaper, .fetcher = fetcher};
        view = prPageViewCreate(&page);
        f.build = [this](PrLayoutNode root) {
            // The view fills the room that layout gives it.
            PrKitBoxStyle room{.place = {.width = prKitPx(400), .height = prKitPx(300), .flex = PrKitFlex_Fixed}};
            box = prKitBox(f.kit, root, {}, room);
            prPageViewFrame(view, box);
        };
    }

    ~Viewed() {
        prPageViewDestroy(view);
        prTextFontRelease(font);
        prNetPostBlocking(net, [](void* context) { prFetchNetworkDestroy(static_cast<PrFetchNetwork*>(context)); }, fetcher);
        prNetDestroy(net);
        prMutexReset(&mutex);
    }

    // Frames until nothing asks for another: the document has loaded, its fetches are answered, and what scrolls has
    // come to rest. Only a fetch waits in real time, for the network's thread that answers it.
    void settle() {
        for (uint32_t i = 0; i < 1000; ++i) {
            f.frame();
            bool fetching = prHtmlPageIsFetching(prPageViewPage(view));
            if (!fetching && !prUiOutput(f.ui).wantsFrame && !prLayoutCompositorWantsFrame(f.compositor))
                return;
            if (fetching)
                prThreadSleep(1);
        }
        FAIL("the page view still asks for frames");
    }

    // Returns the document's element: the replaced element that fills the view.
    PrLayoutNode document() { return prLayoutNodeFirstChild(f.tree, box); }

    // Returns how far the document has scrolled down its viewport, in CSS pixels.
    double scrollY() { return prHtmlWindowScrollY(prHtmlPageWindow(prPageViewPage(view))); }

    // Frames until a smooth scroll of the document comes to rest, and returns where it rests.
    double scrollRest() {
        settle();
        return scrollY();
    }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a page view fills its room with its Markdown, and fetches its images relative to its URL") {
    Viewed v;
    PrStringView text = "# Title\n\nA paragraph.\n\n![x](img/x.png)\n\n| a | b |\n|---|---|\n| 1 | 2 |\n\n"
        "# Two\n\nMore.\n\n# Three\n\nMore.\n\n# Four\n\nMore.\n\n# Five\n\nMore.\n";
    prPageViewLoad(v.view, "file:///docs/README.md", "text/markdown; charset=utf-8",
        PrByteView{reinterpret_cast<const uint8_t*>(text.data), text.size});
    v.settle();
    prMutexLock(&v.mutex);
    REQUIRE(v.fetched.count() >= 1);
    CHECK(v.fetched[0] == "file:///docs/img/x.png");
    prMutexUnlock(&v.mutex);
    PrRect bounds = v.f.bounds(v.document());
    CHECK(bounds.right - bounds.left == doctest::Approx(400.0));
    CHECK(bounds.bottom - bounds.top == doctest::Approx(300.0));
}

TEST_CASE("a page view gives the document the wheel and the keys, which scroll its viewport") {
    Viewed v;
    String text;
    for (uint32_t i = 0; i < 60; ++i)
        formatTo(text, "Paragraph {}.\n\n", i);
    prPageViewLoad(v.view, "file:///docs/long.md", "text/markdown; charset=utf-8", prStringBytes(text));
    v.settle();
    REQUIRE(v.scrollY() == 0.0);
    // The wheel over the document scrolls it in the compositor, which the document learns.
    PrVec2 at = v.f.center(v.box);
    v.f.move(at);
    v.f.push(PrAppEvent{.kind = PrAppEventKind_Scroll, .scroll = {.position = at, .delta = {0, 120}}});
    v.f.frame();
    v.settle();
    CHECK(v.scrollY() == doctest::Approx(120.0));

    // A click gives the document focus, and End and Home scroll its viewport to its ends.
    v.f.click(at);
    v.f.frame();
    CHECK(prUiFocus(v.f.ui) == v.document());
    v.f.key(PrAppKey_End);
    CHECK(v.scrollRest() > 300.0);
    v.f.key(PrAppKey_Home);
    CHECK(v.scrollRest() == 0.0);
}
