#include "pr/array.h"
#include "pr/string.h"
#include "pr/webview.h"
#include "pr/webview_backend.h"
#include "pr/webview_select.h"

#include "tools/harness/test.h"

extern "C" int prTestWebViewCApi(void);

namespace pr_impl {

namespace {

// A view that records the calls made to it.
struct FakeView {
    PrWebView view;
    Array<String> calls;
};

FakeView& fakeOf(PrWebView* view) {
    return *reinterpret_cast<FakeView*>(view);
}

void createFake(FakeView& fake) {
    fake.view.destroyFn = [](PrWebView* view) { fakeOf(view).calls.push("destroy"); };
    fake.view.resizeFn = [](PrWebView* view, PrUVec2) { fakeOf(view).calls.push("resize"); };
    fake.view.loadFn = [](PrWebView* view, PrStringView, PrWebViewDoneFn, void*) { fakeOf(view).calls.push("load"); };
    fake.view.evaluateFn = [](PrWebView* view, PrStringView, PrWebViewResultFn, void*) {
        fakeOf(view).calls.push("evaluate");
    };
    fake.view.captureFn = [](PrWebView* view, PrRect, PrUVec2, PrWebViewCaptureFn, void*) {
        fakeOf(view).calls.push("capture");
    };
    fake.view.showFn = [](PrWebView* view, const PrSurface*, PrRect, PrRect) { fakeOf(view).calls.push("show"); };
    fake.view.hideFn = [](PrWebView* view) { fakeOf(view).calls.push("hide"); };
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the public header compiles as C") {
    CHECK(prTestWebViewCApi() == 0);
}

TEST_CASE("the interface passes calls through, and an engine without printing, input or processes reports none") {
    FakeView fake{};
    createFake(fake);
    PrWebView* view = &fake.view;
    prWebViewResize(view, PrUVec2{10, 10});
    prWebViewLoad(view, "about:blank", [](void*, PrStatus) {}, nullptr);
    prWebViewEvaluate(view, "1", [](void*, PrStatus, PrStringView) {}, nullptr);
    prWebViewCapture(view, PrRect{0, 0, 1, 1}, PrUVec2{1, 1}, [](void*, PrStatus, PrPixelView) {}, nullptr);
    PrSurface host{};
    prWebViewShow(view, &host, PrRect{}, PrRect{});
    prWebViewHide(view);
    CHECK(prWebViewPrint(view, "page.pdf", PrVec2{}, [](void*, PrStatus) {}, nullptr) == PrStatus_NotSupported);
    PrAppEvent key{.kind = PrAppEventKind_KeyDown, .keyboard = {.key = PrAppKey_Left, .code = PrAppKeyCode_ArrowLeft}};
    CHECK(prWebViewSendInput(view, &key, 1, [](void*, PrStatus) {}, nullptr) == PrStatus_NotSupported);
    CHECK(prWebViewProcesses(view, nullptr, 0) == 0);
    fake.view.sendInputFn = [](PrWebView* sent, const PrAppEvent*, uint32_t count, PrWebViewDoneFn, void*) -> PrStatus {
        fakeOf(sent).calls.push(format("input {}", count));
        return PrStatus_Ok;
    };
    CHECK(prWebViewSendInput(view, &key, 1, [](void*, PrStatus) {}, nullptr) == PrStatus_Ok);
    prWebViewDestroy(view);
    prWebViewDestroy(nullptr);
    CHECK(fake.calls == Array<String>({"resize", "load", "evaluate", "capture", "show", "hide", "input 1", "destroy"}));
}

TEST_CASE("backends are named in lowercase, and a backend that the build lacks creates nothing") {
    CHECK(prBackendName(prWebViewSelectInterface(), PrWebViewBackend_WebKit) == "webkit");
    CHECK(prBackendFromName(prWebViewSelectInterface(), "WebView2") == PrWebViewBackend_WebView2);
    CHECK(prBackendFromName(prWebViewSelectInterface(), "gecko") == PrWebViewBackend_Count);
    for (PrWebViewBackend backend = PrWebViewBackend_WebKit; backend < PrWebViewBackend_Count; ++backend) {
        if (prBackendIsBuilt(prWebViewSelectInterface(), backend))
            continue;
        PrWebView* view = nullptr;
        PrWebViewDesc desc{.viewport = PrUVec2{10, 10}};
        CHECK(prWebViewCreate(backend, &desc, &view) == PrStatus_NotSupported);
        CHECK(view == nullptr);
    }
}
