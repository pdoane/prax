// Secure contexts (html/#secure-contexts): what a window's realm exposes by the URL of its top-level document.

#include "pr/dom.h"
#include "pr/html.h"
#include "pr/html_page.h"
#include "pr/html_quickjs.h"
#include "pr/quickjs_binding.h"
#include "pr/string.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// A page whose scripts, and those of its iframes, an engine runs.
struct Host {
    PrJsHtmlEngine* engine;
    PrDomAgent* agent;
    PrHtmlPage* page = nullptr;

    Host() : engine(prJsHtmlEngineCreate(&kDesc)), agent(prDomAgentCreate(nullptr)) {
        PrHtmlHost host = prHtmlHostDefault();
        host.agent = agent;
        host.context = this;
        host = prJsHtmlEngineHost(engine, &host, PrJsHtmlScripting_Enabled);
        page = prHtmlPageCreate(&host);
    }

    ~Host() {
        prHtmlPageDestroy(page);
        prJsHtmlEngineDestroy(engine);
        prDomAgentDestroy(agent);
    }

    Host(const Host&) = delete;
    Host& operator=(const Host&) = delete;

    void load(PrStringView markup, PrStringView url) {
        REQUIRE(prHtmlPageLoad(page, markup, url, nullptr) == PrStatus_Ok);
        for (uint32_t i = 0; i < 100 && prDomAgentNextTaskDelay(agent) == 0; ++i) {
            prDomAgentRunTask(agent);
            prJsHtmlEngineCheckpoint(engine);
        }
    }

    // Returns what `expression`, a literal, gives as a string in the page's realm. JS_Eval reads the NUL after the
    // text.
    template <size_t N>
    String evaluate(const char (&expression)[N]) {
        JSContext* ctx = prJsHtmlEngineRealm(engine, page);
        REQUIRE(ctx != nullptr);
        jsEnterRealm(ctx);
        JSValue value = JS_Eval(ctx, expression, N - 1, "probe", JS_EVAL_TYPE_GLOBAL);
        jsLeaveRealm(ctx);
        if (JS_IsException(value))
            value = JS_GetException(ctx);
        const char* text = JS_ToCString(ctx, value);
        String result(text != nullptr ? PrStringView(text) : PrStringView{});
        JS_FreeCString(ctx, text);
        JS_FreeValue(ctx, value);
        return result;
    }

    static constexpr PrJsHtmlEngineDesc kDesc{};
};

// What a realm exposes that only a secure context has: isSecureContext, an interface, and members of interfaces that
// any context has, for the window and for a same-origin iframe of it.
constexpr const char kExposed[] = "[isSecureContext, typeof PreferenceManager, 'preferences' in navigator, "
    "'randomUUID' in crypto, 'getCoalescedEvents' in PointerEvent.prototype, frames[0].isSecureContext].join()";

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a window whose top-level document has a potentially trustworthy URL is a secure context, with its iframes") {
    constexpr PrStringView kUrls[] = {"https://host.test/", "http://localhost:8000/", "http://127.0.0.1/", "file:///page.html"};
    for (PrStringView url : kUrls) {
        CAPTURE(String(url));
        Host host;
        host.load("<iframe srcdoc=x></iframe>", url);
        CHECK(host.evaluate(kExposed) == "true,function,true,true,true,true");
    }
}

TEST_CASE("a window whose top-level document has an untrustworthy or data: URL exposes no [SecureContext] member") {
    constexpr PrStringView kUrls[] = {"http://host.test/", "data:text/html,x"};
    for (PrStringView url : kUrls) {
        CAPTURE(String(url));
        Host host;
        host.load("<iframe srcdoc=x></iframe>", url);
        CHECK(host.evaluate(kExposed) == "false,undefined,false,false,false,false");
    }
}

TEST_CASE("a navigation from a secure window to an insecure one gives the new window's realm its own exposure") {
    Host host;
    host.load("<iframe srcdoc=x></iframe>", "https://host.test/");
    CHECK(host.evaluate("isSecureContext") == "true");
    host.load("<iframe srcdoc=x></iframe>", "http://host.test/");
    CHECK(host.evaluate(kExposed) == "false,undefined,false,false,false,false");
}
