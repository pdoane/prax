// Windows that scripts open, close and hold: window.open(), opener, close(), and the WindowProxy by which every realm
// holds a browsing context, across navigations and opener policies.

#include "pr/dom.h"
#include "pr/html.h"
#include "pr/html_page.h"
#include "pr/html_quickjs.h"
#include "pr/quickjs_binding.h"
#include "pr/raw_string.h"
#include "pr/string.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// Pages whose scripts an engine runs on one agent, as a browser's tabs. The host opens every new top-level browsing
// context that a page asks for, as a browser whose popup blocker is off does, and closes those that scripts close,
// after the task that closed them.
struct Browser {
    PrJsHtmlEngine* engine;
    PrDomAgent* agent;
    PrHtmlPage* page = nullptr;
    Array<PrHtmlPage*> opened;
    Array<PrHtmlPage*> closing;

    Browser() : engine(prJsHtmlEngineCreate(&kDesc)), agent(prDomAgentCreate(nullptr)) {
        PrHtmlHost host = hostOf();
        page = prHtmlPageCreate(&host);
    }

    ~Browser() {
        prJsHtmlEngineDestroy(engine);
        for (PrHtmlPage* popup : opened)
            prHtmlPageDestroy(popup);
        prHtmlPageDestroy(page);
        prDomAgentDestroy(agent);
    }

    Browser(const Browser&) = delete;
    Browser& operator=(const Browser&) = delete;

    // The host of each page, before the engine runs its scripts, which the engine gives the pages of its iframes too.
    PrHtmlHost plainHost() {
        PrHtmlHost host = prHtmlHostDefault();
        host.agent = agent;
        host.context = this;
        host.frame = frame;
        host.openWindow = openWindow;
        host.closeWindow = closeWindow;
        return host;
    }

    PrHtmlHost hostOf() {
        PrHtmlHost host = plainHost();
        return prJsHtmlEngineHost(engine, &host, PrJsHtmlScripting_Enabled);
    }

    // Runs the agent's tasks that are due, and destroys the pages that scripts closed.
    void settle() {
        for (uint32_t i = 0; i < 100 && prDomAgentNextTaskDelay(agent) == 0; ++i) {
            prDomAgentRunTask(agent);
            prJsHtmlEngineCheckpoint(engine);
        }
        for (PrHtmlPage* popup : closing) {
            opened.removeFirst(popup);
            prHtmlPageDestroy(popup);
        }
        closing.clear();
    }

    // Returns what `source` evaluates to in `target`'s realm, as a string.
    String evaluate(PrHtmlPage* target, const char* source) {
        JSContext* ctx = prJsHtmlEngineRealm(engine, target);
        REQUIRE(ctx != nullptr);
        String terminated = source;
        terminated.append('\0');
        JSValue value = JS_Eval(ctx, terminated.data(), PrStringView(source).size, "test", JS_EVAL_TYPE_GLOBAL);
        if (JS_IsException(value)) {
            JSValue error = JS_GetException(ctx);
            value = JS_ToString(ctx, error);
            JS_FreeValue(ctx, error);
        }
        const char* text = JS_ToCString(ctx, value);
        String result = text != nullptr ? String(text) : String("<unprintable>");
        JS_FreeCString(ctx, text);
        JS_FreeValue(ctx, value);
        prJsHtmlEngineCheckpoint(engine);
        return result;
    }

    String evaluate(const char* source) {
        return evaluate(page, source);
    }

    static void frame(void* PR_NULLABLE context, PrHtmlPage*, PrHtmlHost* child) {
        *child = static_cast<Browser*>(context)->plainHost();
    }

    static PrHtmlPage* PR_NULLABLE openWindow(void* PR_NULLABLE context, PrHtmlPage*, const PrHtmlWindowOpening* opening) {
        Browser& browser = *static_cast<Browser*>(context);
        PrHtmlHost host = browser.hostOf();
        PrHtmlPage* popup = prHtmlPageOpen(&host, opening);
        browser.opened.push(popup);
        return popup;
    }

    static void closeWindow(void* PR_NULLABLE context, PrHtmlPage* popup) {
        static_cast<Browser*>(context)->closing.push(popup);
    }

    static constexpr PrJsHtmlEngineDesc kDesc{};
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("window.open() opens a page through the host, and returns its WindowProxy, which follows its navigations") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "<title>opener</title>", "https://example.test/", nullptr) == PrStatus_Ok);
    CHECK(b.evaluate("var popup = open('', 'child'); typeof popup") == "object");
    REQUIRE(b.opened.count() == 1);
    PrHtmlPage* popup = b.opened[0];
    // The initial about:blank has its opener's origin, so the opener reaches into it.
    CHECK(b.evaluate("[popup.name, popup.opener === window, popup.closed, popup.document.URL].join()") ==
        "child,true,false,about:blank");
    CHECK(b.evaluate(popup, "[name, opener === opener.window, opener.document.title].join()") == "child,true,opener");
    // A name that a context of the group has reaches that context again, with no new page.
    CHECK(b.evaluate("open('', 'child') === popup") == "true");
    CHECK(b.opened.count() == 1);
    // The page commits another document in a new window, which the WindowProxy presents.
    REQUIRE(prHtmlPageLoad(popup, "<title>second</title>", "https://example.test/second", nullptr) == PrStatus_Ok);
    CHECK(b.evaluate("[popup.document.title, popup.closed, popup.opener === window].join()") == "second,false,true");
}

TEST_CASE("every realm holds a browsing context as its one WindowProxy, which window, self and this are") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "<iframe srcdoc='<p>frame</p>'></iframe>", "https://example.test/", nullptr) ==
        PrStatus_Ok);
    b.settle();
    CHECK(b.evaluate("[window === self, window === globalThis, window === this, window === frames, "
        "(function () { return this; })() === window].join()") == "true,true,true,true,true");
    CHECK(b.evaluate("var frame = frames[0]; [frame === document.querySelector('iframe').contentWindow, "
        "frame.parent === window, frame.top === window, frame.window === frame, frame.document.body.textContent].join()")
        == "true,true,true,true,frame");
    // A value that the frame's realm computes and passes back is the same object.
    CHECK(b.evaluate("frame.eval('top') === window && frame.eval('window') === frame") == "true");
    CHECK(b.evaluate("[window instanceof Window, Object.getPrototypeOf(window) === Object.getPrototypeOf(globalThis), "
        "Object.isExtensible(window), Reflect.setPrototypeOf(window, null)].join()") == "true,true,true,false");
}

TEST_CASE("close() closes a page that a script opened, at once for scripts and through the host after the task") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "", "https://example.test/", nullptr) == PrStatus_Ok);
    CHECK(b.evaluate("var popup = open(''); popup.close(); popup.closed") == "true");
    REQUIRE(b.opened.count() == 1);
    b.settle();
    CHECK(b.opened.isEmpty());
    CHECK(b.evaluate("popup.closed") == "true");
    // A page that the user opened, whose history holds more than one entry, is not the script's to close
    // (html/#script-closable).
    REQUIRE(prHtmlPageLoad(b.page, "", "https://example.test/next", nullptr) == PrStatus_Ok);
    CHECK(b.evaluate("close(); closed") == "false");
}

TEST_CASE("opener can be forgotten, or replaced by any value, and noopener opens a context with none") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "", "https://example.test/", nullptr) == PrStatus_Ok);
    CHECK(b.evaluate("var popup = open(''); popup.opener = null; popup.opener") == "null");
    CHECK(b.evaluate("popup.opener = 5; popup.opener") == "5");
    CHECK(b.evaluate("String(open('', '', 'noopener'))") == "null");
    REQUIRE(b.opened.count() == 2);
    CHECK(b.evaluate(b.opened[1], "String(opener)") == "null");
    CHECK(b.evaluate("String(open('', '', 'noreferrer'))") == "null");
}

TEST_CASE("a popup's response whose opener policy separates it from its opener moves it to a new browsing context") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "", "https://example.test/", nullptr) == PrStatus_Ok);
    CHECK(b.evaluate("var popup = open('', 'child'); popup.closed") == "false");
    PrHtmlPage* popup = b.opened[0];
    PrHtmlResponseHeaders headers{.crossOriginOpenerPolicy = "same-origin"};
    REQUIRE(prHtmlPageLoad(popup, "<title>isolated</title>", "https://other.test/", &headers) == PrStatus_Ok);
    // The opener's WindowProxy holds the discarded context, which is closed. The popup has no opener, and its name is
    // no longer one that the opener's group reaches.
    CHECK(b.evaluate("popup.closed") == "true");
    CHECK(b.evaluate(popup, "[String(opener), document.title].join()") == "null,isolated");
    CHECK(b.evaluate("open('', 'child') === popup") == "false");
}

TEST_CASE("an opener policy only applies over a secure connection, and a header that is not a token is none") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "", "https://example.test/", nullptr) == PrStatus_Ok);
    CHECK(b.evaluate("var plain = open(''); var malformed = open(''); 0") == "0");
    PrHtmlResponseHeaders policy{.crossOriginOpenerPolicy = "same-origin"};
    REQUIRE(prHtmlPageLoad(b.opened[0], "", "http://other.test/", &policy) == PrStatus_Ok);
    PrHtmlResponseHeaders string{.crossOriginOpenerPolicy = "\"same-origin\""};
    REQUIRE(prHtmlPageLoad(b.opened[1], "", "https://other.test/", &string) == PrStatus_Ok);
    CHECK(b.evaluate("[plain.closed, malformed.closed].join()") == "false,false");
}

TEST_CASE("two contexts that reach each other by name become each other's openers, and both pages are freed") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "", "https://example.test/", nullptr) == PrStatus_Ok);
    CHECK(b.evaluate("var popup = open('', 'b'); name = 'a'; 0") == "0");
    REQUIRE(b.opened.count() == 1);
    CHECK(b.evaluate(b.opened[0], "open('', 'a') === opener") == "true");
    CHECK(b.evaluate("opener === popup") == "true");
}

TEST_CASE("another realm's window answers named and indexed access with its own frames and elements") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "<p id=mine></p>", "https://example.test/", nullptr) == PrStatus_Ok);
    CHECK(b.evaluate("var popup = open('', 'child'); 0") == "0");
    REQUIRE(prHtmlPageLoad(b.opened[0], "<p id=theirs></p><iframe name=inner srcdoc=x></iframe>",
        "https://example.test/popup", nullptr) == PrStatus_Ok);
    b.settle();
    CHECK(b.evaluate("[popup.theirs.id, 'mine' in popup, popup[0] === popup.inner, popup[0] === popup.frames[0], "
        "popup[0].parent === popup, String(popup[1])].join()") == "theirs,false,true,true,true,undefined");
}

TEST_CASE("a frame's named elements are reachable from its parent's realm") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "<iframe srcdoc='<p id=referrer>x</p><script>var y = 1</script>'></iframe>",
        "https://example.test/", nullptr) == PrStatus_Ok);
    b.settle();
    CHECK(b.evaluate("frames[0].y + frames[0].referrer.textContent") == "1x");
    CHECK(b.evaluate("document.querySelector('iframe').contentWindow.referrer.textContent") == "x");
}

TEST_CASE("a WindowProxy's child navigables are its own read-only index properties, which cannot be redefined") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "<iframe srcdoc=x></iframe>", "https://example.test/", nullptr) == PrStatus_Ok);
    b.settle();
    CHECK(b.evaluate("var d = Object.getOwnPropertyDescriptor(window, '0'); "
        "[d.value === frames[0], d.writable, d.enumerable, d.configurable].join()") == "true,false,true,true");
    CHECK(b.evaluate("[0 in window, 1 in window, Object.keys(window).indexOf('0') === 0].join()") == "true,false,true");
    CHECK(b.evaluate("[Reflect.defineProperty(window, '0', {value: 1}), Reflect.defineProperty(window, '5', {value: 1}), "
        "Reflect.deleteProperty(window, '0'), Reflect.deleteProperty(window, '5')].join()") == "false,false,false,true");
    CHECK(b.evaluate("window[0] = 1; window[0] === frames[0]") == "true");
}

TEST_CASE("defining or deleting a property of a cross-origin WindowProxy throws a SecurityError") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "", "https://example.test/", nullptr) == PrStatus_Ok);
    CHECK(b.evaluate("var popup = open(''); 0") == "0");
    REQUIRE(prHtmlPageLoad(b.opened[0], "", "https://other.test/", nullptr) == PrStatus_Ok);
    CHECK(b.evaluate("try { Object.defineProperty(popup, 'x', {value: 1}); 'defined' } catch (e) { e.name }") ==
        "SecurityError");
    CHECK(b.evaluate("try { delete popup.closed; 'deleted' } catch (e) { e.name }") == "SecurityError");
}

TEST_CASE("a BarProp reports the popup state of its own window, whichever realm reads it") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "", "https://example.test/", nullptr) == PrStatus_Ok);
    CHECK(b.evaluate("var popup = open('', '', 'popup'); [menubar.visible, popup.menubar.visible].join()") ==
        "true,false");
}

TEST_CASE("close() counts only the top-level traversable's entries, not those that its frames add") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "<iframe srcdoc=x></iframe>", "https://example.test/", nullptr) == PrStatus_Ok);
    b.settle();
    CHECK(b.evaluate("frames[0].history.pushState(null, ''); history.length") == "2");
    CHECK(b.evaluate("close(); closed") == "true");
    // The host closes the page from a task, which the test does not run: the browser destroys it.
    b.closing.clear();
}

TEST_CASE("a popup's initial about:blank takes its opener's secureness, and keeps its window for its opener's origin") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "", "http://example.test/", nullptr) == PrStatus_Ok);
    CHECK(b.evaluate("var popup = open(''); popup.marker = 1; popup.isSecureContext") == "false");
    REQUIRE(prHtmlPageLoad(b.opened[0], "", "http://example.test/next", nullptr) == PrStatus_Ok);
    CHECK(b.evaluate(b.opened[0], "[isSecureContext, typeof PreferenceManager, window.marker].join()") ==
        "false,undefined,1");
}
