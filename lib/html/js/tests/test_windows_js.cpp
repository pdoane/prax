// Windows that scripts open, close and hold: window.open(), opener, close(), and the WindowProxy by which every realm
// holds a browsing context, across navigations and opener policies.

#include "pr/dom.h"
#include "pr/html.h"
#include "pr/html_js.h"
#include "pr/html_page.h"
#include "pr/js.h"
#include "pr/string.h"

#include "tools/harness/harness_clock.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

// Pages whose scripts an engine runs on one agent, as a browser's tabs. The host opens every new top-level browsing
// context that a page asks for, as a browser whose popup blocker is off does, and closes those that scripts close,
// after the task that closed them.
struct Browser {
    PrHtmlJsEngine* engine;
    PrDomAgent* agent;
    PrHtmlPage* page = nullptr;
    Array<PrHtmlPage*> opened;
    Array<PrHtmlPage*> closing;
    String openedUrl; // the URL that the last request for a new context asked for

    // The realm of each page's window, the last that it opened.
    struct PageRealm {
        PrHtmlPage* page;
        PrJsRealm* realm;
    };
    Array<PageRealm> realms;

    Browser() {
        agent = prDomAgentCreate(manualClock(), nullptr);
        PrHtmlJsEngineDesc desc = {.context = this, .clock = manualClock(), .realmOpened = realmOpened};
        engine = prHtmlJsEngineCreate(&desc);
        PrHtmlHost host = hostOf();
        page = prHtmlPageCreate(&host);
    }

    ~Browser() {
        prHtmlJsEngineDestroy(engine);
        for (PrHtmlPage* popup : opened)
            prHtmlPageDestroy(popup);
        prHtmlPageDestroy(page);
        prDomAgentDestroy(agent);
    }

    Browser(const Browser&) = delete;
    Browser& operator=(const Browser&) = delete;

    // The host of each page, before the engine runs its scripts, which the engine gives the pages of its iframes too.
    PrHtmlHost plainHost() {
        PrHtmlHost host = prHtmlHostDefault(manualClock());
        host.agent = agent;
        host.context = this;
        host.frame = frame;
        host.openWindow = openWindow;
        host.closeWindow = closeWindow;
        return host;
    }

    PrHtmlHost hostOf() {
        PrHtmlHost host = plainHost();
        return prHtmlJsEngineHost(engine, &host, true);
    }

    // Runs the agent's tasks that are due, and destroys the pages that scripts closed.
    void settle() {
        for (uint32_t i = 0; i < 100 && prDomAgentNextTaskDelay(agent) == 0; ++i) {
            prDomAgentRunTask(agent);
            prHtmlJsEngineCheckpoint(engine);
        }
        for (PrHtmlPage* popup : closing) {
            opened.removeFirst(popup);
            prHtmlPageDestroy(popup);
        }
        closing.clear();
    }

    // Returns what `source` evaluates to in the realm of `target`'s window, as a string.
    String evaluate(PrHtmlPage* target, PrStringView source) {
        PrJsRealm* realm = nullptr;
        for (const PageRealm& entry : realms) {
            if (entry.page == target)
                realm = entry.realm;
        }
        REQUIRE(realm != nullptr);
        PrJsHeap* heap = prJsRealmHeap(realm);
        uint32_t scope = prJsScopeBegin(heap);
        PrJsValue value = prJsUndefined();
        if (!prJsEvaluate(realm, source, "test", 1, &value))
            value = prJsExceptionTake(heap);
        PrStringView text = {};
        String result = prJsValueToString(realm, value, &text) ? String(text) : String("<unprintable>");
        prJsScopeEnd(heap, scope);
        prHtmlJsEngineCheckpoint(engine);
        return result;
    }

    String evaluate(PrStringView source) {
        return evaluate(page, source);
    }

    static void frame(void* PR_NULLABLE context, PrHtmlPage*, PrHtmlHost* child) {
        *child = static_cast<Browser*>(context)->plainHost();
    }

    static void realmOpened(void* PR_NULLABLE context, PrJsRealm* realm, PrHtmlPage* PR_NULLABLE page, void*) {
        if (page != nullptr)
            static_cast<Browser*>(context)->realms.push({page, realm});
    }

    static PrHtmlPage* PR_NULLABLE openWindow(void* PR_NULLABLE context, PrHtmlPage*, const PrHtmlWindowOpening* opening) {
        Browser& browser = *static_cast<Browser*>(context);
        browser.openedUrl = prHtmlWindowOpeningUrl(opening);
        PrHtmlHost host = browser.hostOf();
        PrHtmlPage* popup = prHtmlPageOpen(&host, opening);
        browser.opened.push(popup);
        return popup;
    }

    static void closeWindow(void* PR_NULLABLE context, PrHtmlPage* popup) {
        static_cast<Browser*>(context)->closing.push(popup);
    }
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

TEST_CASE("a cross-origin window is the this of only its cross-origin members, which run its own operations") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "", "https://example.test/", nullptr) == PrStatus_Ok);
    CHECK(b.evaluate("var popup = open(''); 0") == "0");
    REQUIRE(prHtmlPageLoad(b.opened[0], "<p>secret</p>", "https://other.test/", nullptr) == PrStatus_Ok);
    auto call = [&](PrStringView source) {
        String text = "try { String(";
        text.append(source).append(") } catch (e) { e.name }");
        return b.evaluate(text);
    };
    // A member that is not a cross-origin one, through the WindowProxy or the cross-origin object that stands for it.
    CHECK(call("Object.getOwnPropertyDescriptor(window, 'document').get.call(popup)") == "SecurityError");
    CHECK(call("setTimeout.call(popup, () => {}, 0)") == "SecurityError");
    CHECK(call("EventTarget.prototype.addEventListener.call(popup, 'message', () => {})") == "SecurityError");
    CHECK(call("Object.getOwnPropertyDescriptor(window, 'name').set.call(popup, 'x')") == "SecurityError");
    // The cross-origin members, and the location getter's cross-origin object, whose href script cannot read.
    CHECK(call("Object.getOwnPropertyDescriptor(window, 'closed').get.call(popup)") == "false");
    CHECK(call("Object.getOwnPropertyDescriptor(window, 'length').get.call(popup)") == "0");
    CHECK(call("Object.getOwnPropertyDescriptor(window, 'top').get.call(popup) === popup") == "true");
    CHECK(call("Object.getOwnPropertyDescriptor(window, 'location').get.call(popup).href") == "SecurityError");
    CHECK(call("blur.call(popup)") == "undefined");
    // The cross-origin object's methods run their operations, not what the viewer's global holds under their names.
    CHECK(b.evaluate("var called = false; window.postMessage = () => { called = true; }; popup.postMessage('x', '*');"
        "called") == "false");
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

TEST_CASE("a get or a set through a WindowProxy acts on its receiver, which only the WindowProxy stands in for") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "<iframe srcdoc=x></iframe>", "https://example.test/", nullptr) == PrStatus_Ok);
    b.settle();
    // Of a same-origin window, a set makes the receiver's own property, and a getter checks the receiver.
    CHECK(b.evaluate("var child = Object.create(frames[0]); child.x = 1; "
        "[frames[0].x, Object.getOwnPropertyNames(child).join()].join()") == ",x");
    CHECK(b.evaluate("try { child.location } catch (e) { e.name }") == "TypeError");
    // Of a cross-origin window, the location setter is called with the receiver, which must be a Window.
    CHECK(b.evaluate("var popup = open(''); 0") == "0");
    REQUIRE(prHtmlPageLoad(b.opened[0], "", "https://other.test/", nullptr) == PrStatus_Ok);
    CHECK(b.evaluate("try { Reflect.set(popup, 'location', 'https://third.test/', {}) } catch (e) { e.name }") ==
        "TypeError");
}

TEST_CASE("a window's Location is of its realm, whose href setter converts the URL that its location setter forwards") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "<iframe srcdoc=x></iframe>", "https://example.test/", nullptr) == PrStatus_Ok);
    b.settle();
    CHECK(b.evaluate("var w = frames[0]; var set = Object.getOwnPropertyDescriptor(window, 'location').set; "
        "try { set.call(w, Symbol()); } catch (e) { e.constructor === w.TypeError }") == "true");
    CHECK(b.evaluate("Object.getPrototypeOf(w.location) === w.Location.prototype") == "true");
    CHECK(b.evaluate("Object.getPrototypeOf(w.navigator) === w.Navigator.prototype") == "true");
}

TEST_CASE("a [SameObject] value is of its owner's realm, whichever realm's getter reads it first") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "<iframe srcdoc='<form><input></form><p>x</p>'></iframe>", "https://example.test/",
        nullptr) == PrStatus_Ok);
    b.settle();
    // Each read is by this realm's getter, of an object of the frame's that no getter has read yet. A window's
    // attributes are its own, as a global's are.
    CHECK(b.evaluate(R"(var w = frames[0]; var d = w.document;
        function get(holder, name, object) { return Object.getOwnPropertyDescriptor(holder, name).get.call(object); }
        [Object.getPrototypeOf(get(Node.prototype, 'childNodes', d.body)) === w.NodeList.prototype,
         Object.getPrototypeOf(get(Element.prototype, 'classList', d.body)) === w.DOMTokenList.prototype,
         Object.getPrototypeOf(get(Element.prototype, 'children', d.body)) === w.HTMLCollection.prototype,
         Object.getPrototypeOf(get(Element.prototype, 'attributes', d.body)) === w.NamedNodeMap.prototype,
         Object.getPrototypeOf(get(HTMLElement.prototype, 'dataset', d.body)) === w.DOMStringMap.prototype,
         Object.getPrototypeOf(get(HTMLElement.prototype, 'style', d.body)) === w.CSSStyleProperties.prototype,
         Object.getPrototypeOf(get(Document.prototype, 'implementation', d)) === w.DOMImplementation.prototype,
         Object.getPrototypeOf(get(Document.prototype, 'forms', d)) === w.HTMLCollection.prototype,
         Object.getPrototypeOf(get(HTMLFormElement.prototype, 'elements', d.forms[0])) ===
            w.HTMLFormControlsCollection.prototype,
         Object.getPrototypeOf(get(URL.prototype, 'searchParams', new w.URL('https://a.test/?q=1'))) ===
            w.URLSearchParams.prototype,
         Object.getPrototypeOf(get(window, 'navigator', w).languages) === w.Array.prototype,
         Object.getPrototypeOf(get(PerformanceMark.prototype, 'detail', new w.PerformanceMark('m', {detail: {}}))) ===
            w.Object.prototype,
        ].join())") == "true,true,true,true,true,true,true,true,true,true,true,true");
}

TEST_CASE("a cross-origin object's attributes are accessors, whose getters and setters act for their receiver") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "", "https://example.test/", nullptr) == PrStatus_Ok);
    CHECK(b.evaluate("var popup = open(''); 0") == "0");
    REQUIRE(prHtmlPageLoad(b.opened[0], "", "https://other.test/", nullptr) == PrStatus_Ok);
    CHECK(b.evaluate("var d = Object.getOwnPropertyDescriptor(popup, 'parent'); "
        "[typeof d.get, d.set, d.enumerable, d.configurable, d.get.call(popup) === popup].join()") ==
        "function,,false,true,true");
    CHECK(b.evaluate("var l = Object.getOwnPropertyDescriptor(popup, 'location'); [typeof l.get, typeof l.set].join()") ==
        "function,function");
    // A cross-origin Location's href has a setter alone, and is in it.
    CHECK(b.evaluate("var h = Object.getOwnPropertyDescriptor(popup.location, 'href'); "
        "[h.get, typeof h.set, 'href' in popup.location].join()") == ",function,true");
    // A receiver that is no window meets the getter's check of this.
    CHECK(b.evaluate("try { Reflect.get(popup, 'parent', {}); } catch (e) { e.name }") == "TypeError");
    CHECK(b.evaluate("try { Object.create(popup).location; } catch (e) { e.name }") == "TypeError");
    CHECK(b.evaluate("Reflect.get(popup, 'parent', window) === window") == "true");
}

TEST_CASE("a registry's methods act on the registry that is their this, whichever window's they are") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "", "https://example.test/", nullptr) == PrStatus_Ok);
    CHECK(b.evaluate("var popup = open(''); 0") == "0");
    REQUIRE(prHtmlPageLoad(b.opened[0], "", "https://example.test/b", nullptr) == PrStatus_Ok);
    CHECK(b.evaluate("customElements.define.call(popup.customElements, 'x-a', class extends popup.HTMLElement {}); "
        "[customElements.get('x-a'), typeof popup.customElements.get('x-a'), "
        "typeof customElements.get.call(popup.customElements, 'x-a')].join()") == ",function,function");
}

TEST_CASE("an animation's promises settle in its wrapper's realm, whichever document's timeline it follows") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "<body>", "https://example.test/", nullptr) == PrStatus_Ok);
    CHECK(b.evaluate("var popup = open(''); 0") == "0");
    REQUIRE(prHtmlPageLoad(b.opened[0], "<body>", "https://example.test/b", nullptr) == PrStatus_Ok);
    CHECK(b.evaluate("var result = 'pending'; "
        "var a = new Animation(new KeyframeEffect(document.body, { opacity: [0, 1] }, 1000), popup.document.timeline); "
        "a.play(); a.finished.catch(e => { result = [e.name, e instanceof DOMException].join(); }); a.cancel(); 0") == "0");
    CHECK(b.evaluate("result") == "AbortError,true");
}

TEST_CASE("each realm has its own cross-origin objects, which throw its own SecurityErrors") {
    Browser b;
    // The frame's script reaches its parent's cross-origin objects before the parent reaches the frame's.
    REQUIRE(prHtmlPageLoad(b.page,
        "<script>var got; onmessage = function (e) { try { e.source.location.href; got = 'read' } catch (x) { "
            "got = [x.name, x instanceof DOMException].join() } }</script>"
            "<iframe src='data:text/html,<script>window.parent.postMessage(1, \"*\")</script>'></iframe>",
        "https://example.test/", nullptr) == PrStatus_Ok);
    b.settle();
    CHECK(b.evaluate("got") == "SecurityError,true");
    CHECK(b.evaluate("try { frames[0].location.href; 'read' } catch (e) { [e.name, e instanceof DOMException].join() }") ==
        "SecurityError,true");
    CHECK(b.evaluate("frames[0].close === frames[0].close && frames[0].close instanceof Function") == "true");
}

TEST_CASE("open() resolves its URL against the entry realm's window, not the incumbent's or the opener's") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "<iframe srcdoc='<base href=https://example.test/incumbent/>'></iframe>"
        "<iframe srcdoc='<base href=https://example.test/relevant/>'></iframe>",
        "https://example.test/entry/", nullptr) == PrStatus_Ok);
    b.settle();
    // The host runs script of the top window, which calls a function of the first frame, which opens from the second.
    CHECK(b.evaluate("frames[0].eval('function go() { parent.frames[1].open(\"target.html\") }'); frames[0].go(); 0") == "0");
    CHECK(b.openedUrl == "https://example.test/entry/target.html");
}

TEST_CASE("the realm of a window that a navigation replaces is freed once script no longer reaches it") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "<iframe></iframe>", "https://example.test/", nullptr) == PrStatus_Ok);
    b.settle();
    PrJsHeap* heap = prHtmlJsEngineHeap(b.engine);
    prJsHeapCollect(heap);
    uint32_t realms = prJsHeapStats(heap).realms;
    CHECK(b.evaluate("var count = -1; 0") == "0");
    for (uint32_t i = 0; i < 8; ++i) {
        CHECK(b.evaluate("document.querySelector('iframe').srcdoc = '<p>' + ++count + '</p>'; 0") == "0");
        b.settle();
    }
    CHECK(b.evaluate("frames[0].document.body.textContent") == "7");
    prJsHeapCollect(heap);
    CHECK(prJsHeapStats(heap).realms == realms);
    // A function of a replaced window's realm keeps the realm, which it runs in.
    CHECK(b.evaluate("var kept = frames[0].eval('(function () { return [] instanceof Array })'); 0") == "0");
    CHECK(b.evaluate("document.querySelector('iframe').srcdoc = 'next'; 0") == "0");
    b.settle();
    prJsHeapCollect(heap);
    CHECK(prJsHeapStats(heap).realms == realms + 1);
    CHECK(b.evaluate("kept()") == "true");
    CHECK(b.evaluate("kept = undefined; 0") == "0");
    prJsHeapCollect(heap);
    CHECK(prJsHeapStats(heap).realms == realms);
}

TEST_CASE("the classes that libraries derive from the DOM's are each one class, which every realm's members accept") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "<iframe srcdoc='<p>x</p>'></iframe><svg></svg><math></math>",
        "https://example.test/", nullptr) == PrStatus_Ok);
    b.settle();
    CHECK(b.evaluate("var w = frames[0]; w.XMLHttpRequest.prototype.getAllResponseHeaders.call(new XMLHttpRequest())") == "");
    CHECK(b.evaluate("w.FontFaceSet.prototype.check.call(document.fonts, '10px serif')") == "true");
    CHECK(b.evaluate("Object.getOwnPropertyDescriptor(w.MediaQueryList.prototype, 'matches').get.call(matchMedia('all'))")
        == "true");
    CHECK(b.evaluate("Object.getOwnPropertyDescriptor(w.SVGSVGElement.prototype, 'currentScale')"
        ".get.call(document.querySelector('svg'))") == "1");
    CHECK(b.evaluate("Object.getPrototypeOf(document.querySelector('math')) === MathMLElement.prototype") == "true");
    CHECK(b.evaluate("w.Animation.prototype.pause.call(document.body.animate([{opacity: 0}], 1000))") == "undefined");
}

TEST_CASE("a document's animations and fonts notify its own realm, though a freed realm observed them first") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "<iframe srcdoc='<p>x</p>'></iframe>", "https://example.test/", nullptr) ==
        PrStatus_Ok);
    b.settle();
    PrJsHeap* heap = prHtmlJsEngineHeap(b.engine);
    CHECK(b.evaluate("frames[0].eval('parent.document.getAnimations(); parent.document.fonts; 0')") == "0");
    CHECK(b.evaluate("document.querySelector('iframe').remove(); 0") == "0");
    b.settle();
    prJsHeapCollect(heap);
    CHECK(b.evaluate("var done = ''; const animation = document.body.animate([{opacity: 0}], 1000);\n"
        "animation.finished.then(a => done = a === animation && a instanceof Animation);\n"
        "animation.finish(); document.fonts.ready.then(set => done += ',' + (set === document.fonts)); 0") == "0");
    b.settle();
    CHECK(b.evaluate("done") == "true,true");
}

TEST_CASE("a promise's job of a detached frame's realm runs in its turn among the agent's microtasks") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "<iframe srcdoc='<p>x</p>'></iframe>", "https://example.test/", nullptr) ==
        PrStatus_Ok);
    b.settle();
    CHECK(b.evaluate("var w = frames[0]; var log = []; w.log = log;\n"
        "w.Promise.resolve().then(w.Function('log.push(1)')); 0") == "0");
    CHECK(b.evaluate("log.join()") == "1");
    // The frame's reaction is queued, and then its document leaves its browsing context, which runs the reaction all
    // the same (html/#hostenqueuepromisejob), before the one queued after it.
    CHECK(b.evaluate("w.Promise.resolve().then(w.Function('log.push(2)'));\n"
        "Promise.resolve().then(() => log.push(3)); document.querySelector('iframe').remove(); 0") == "0");
    CHECK(b.evaluate("log.join()") == "1,2,3");
}

TEST_CASE("a waiter's settlement and a registry's cleanup are tasks of the window, which no checkpoint runs") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "<p>x</p>", "https://example.test/", nullptr) == PrStatus_Ok);
    b.settle();
    CHECK(b.evaluate("var log = []; var a = new Int32Array(new SharedArrayBuffer(4));\n"
        "Atomics.waitAsync(a, 0, 0).value.then(v => log.push(v)); Atomics.notify(a, 0);\n"
        "Promise.resolve().then(() => log.push('microtask'));\n"
        "var registry = new FinalizationRegistry(held => log.push(held)); registry.register({}, 'cleanup'); 0") == "0");
    prJsHeapCollect(prHtmlJsEngineHeap(b.engine));
    CHECK(b.evaluate("log.join()") == "microtask");
    b.settle();
    CHECK(b.evaluate("log.join()") == "microtask,ok,cleanup");
}

TEST_CASE("the observers of a document that a window's DOMParser or DOMImplementation made hear in its microtasks") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "<p>x</p>", "https://example.test/", nullptr) == PrStatus_Ok);
    b.settle();
    CHECK(b.evaluate("var log = [];\n"
        "for (const made of [new DOMParser().parseFromString('<r/>', 'text/xml'),\n"
        "        document.implementation.createHTMLDocument('')]) {\n"
        "    const root = made.documentElement;\n"
        "    new MutationObserver(records => log.push(records.length + ':' + made.contentType))\n"
        "        .observe(root, {childList: true});\n"
        "    root.textContent = 'x';\n"
        "}\n"
        "log.join()") == "");
    CHECK(b.evaluate("log.join()") == "1:text/xml,1:text/html");
}

TEST_CASE("a script that script writes runs before the microtasks that the writing script queued") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "<body>", "https://example.test/", nullptr) == PrStatus_Ok);
    b.settle();
    // The parser performs no checkpoint before the written script, as the execution context stack is not empty.
    CHECK(b.evaluate("var log = [];\n"
        "const frame = document.createElement('iframe');\n"
        "document.body.append(frame);\n"
        "frame.contentWindow.log = log;\n"
        "new MutationObserver(() => log.push('observer')).observe(document.body, {attributes: true});\n"
        "document.body.title = 'x';\n"
        "Promise.resolve().then(() => log.push('promise'));\n"
        "const written = frame.contentDocument;\n"
        "written.open();\n"
        "written.write('<script>log.push(\"script\")<\\/script>');\n"
        "log.push('written');\n"
        "written.close();\n"
        "log.join()") == "script,written");
    b.settle();
    CHECK(b.evaluate("log.join()") == "script,written,observer,promise");
}

TEST_CASE("a checkpoint notifies about rejected promises as it ends, after the tasks that its microtasks queued") {
    Browser b;
    // The parser's checkpoint before the second script runs the observer, whose callback rejects a promise and queues a
    // microtask that queues the toggle task: the task that notifies about the rejection comes after it.
    REQUIRE(prHtmlPageLoad(b.page, "<body><script>\n"
        "var log = [];\n"
        "addEventListener('unhandledrejection', event => { event.preventDefault(); log.push('unhandled'); });\n"
        "const details = document.createElement('details');\n"
        "document.body.append(details);\n"
        "details.ontoggle = () => log.push('toggle');\n"
        "new MutationObserver(() => {\n"
        "    log.push('observer');\n"
        "    Promise.reject('observed');\n"
        "    queueMicrotask(() => { log.push('microtask'); details.open = true; });\n"
        "}).observe(document.body, {childList: true});\n"
        "</script><p>parsed</p><script>log.push('script')</script>", "https://example.test/", nullptr) == PrStatus_Ok);
    b.settle();
    CHECK(b.evaluate("log.join()") == "observer,microtask,script,toggle,unhandled");
}

TEST_CASE("an element's token list attribute takes only the elements of the interface that defines it") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "", "https://example.test/", nullptr) == PrStatus_Ok);
    auto get = [&](PrStringView source) {
        String text = "try { String(";
        text.append(source).append(") } catch (e) { e.name }");
        return b.evaluate(text);
    };
    CHECK(get("Object.getOwnPropertyDescriptor(HTMLIFrameElement.prototype, 'sandbox').get.call("
        "document.createElement('div'))") == "TypeError");
    CHECK(get("Object.getOwnPropertyDescriptor(HTMLAnchorElement.prototype, 'relList').get.call("
        "document.createElement('link'))") == "TypeError");
    CHECK(get("Object.getOwnPropertyDescriptor(HTMLStyleElement.prototype, 'blocking').get.call("
        "document.createElement('script'))") == "TypeError");
    CHECK(get("(() => { const f = document.createElement('iframe'); f.sandbox.add('allow-scripts');"
        " return f.getAttribute('sandbox'); })()") == "allow-scripts");
    CHECK(get("document.createElement('link').relList.supports('stylesheet')") == "true");
}

TEST_CASE("a timeout's signal keeps its listeners until it aborts, though script lets the signal go") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "", "https://example.test/", nullptr) == PrStatus_Ok);
    CHECK(b.evaluate("var heard = ''; (() => { const s = AbortSignal.timeout(0); s.onabort = () => heard = s.reason.name;"
        " })(); 0") == "0");
    prJsHeapCollect(prHtmlJsEngineHeap(b.engine));
    b.settle();
    CHECK(b.evaluate("heard") == "TimeoutError");
}

TEST_CASE("a listener that another realm's script adds keeps that realm, whose binding wraps the dispatch") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "<iframe srcdoc='<p>x</p>'></iframe>", "https://example.test/", nullptr) ==
        PrStatus_Ok);
    b.settle();
    CHECK(b.evaluate("var heard = ''; function hear(event) { heard = event.type + ' ' + (event instanceof Event); }"
        "frames[0].eval(\"EventTarget.prototype.addEventListener.call(parent.document, 'ping', parent.hear)\");"
        "document.querySelector('iframe').srcdoc = 'next'; 0") == "0");
    b.settle();
    prJsHeapCollect(prHtmlJsEngineHeap(b.engine));
    CHECK(b.evaluate("document.dispatchEvent(new Event('ping')); heard") == "ping true");
}

TEST_CASE("a timer that script sets on another window is that window's, whose ids and callbacks it shares") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "<iframe srcdoc='<p>x</p>'></iframe>", "https://example.test/", nullptr) ==
        PrStatus_Ok);
    b.settle();
    // Both windows give their first timer the id 1, each in its own table.
    CHECK(b.evaluate("var log = []; [setTimeout(() => log.push('own'), 0),"
        " setTimeout.call(frames[0], () => log.push('frame'), 0)].join()") == "1,1");
    b.settle();
    CHECK(b.evaluate("log.sort().join()") == "frame,own");
}

TEST_CASE("a window's unforgeable attributes cannot be configured, and its prototype chain cannot be replaced") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "", "https://example.test/", nullptr) == PrStatus_Ok);
    CHECK(b.evaluate("['window', 'document', 'location', 'top'].map(name => "
        "Object.getOwnPropertyDescriptor(window, name).configurable).join()") == "false,false,false,false");
    CHECK(b.evaluate("[window, Window.prototype, Object.getPrototypeOf(Window.prototype), EventTarget.prototype]"
        ".map(o => Reflect.setPrototypeOf(o, {})).join()") == "false,false,false,false");
}

TEST_CASE("a window's [Replaceable] setters and customElements require a window") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "", "https://example.test/", nullptr) == PrStatus_Ok);
    CHECK(b.evaluate("try { Object.getOwnPropertyDescriptor(window, 'menubar').set.call({}, 1); 'set' } "
        "catch (e) { e.name }") == "TypeError");
    CHECK(b.evaluate("try { Object.getOwnPropertyDescriptor(window, 'customElements').get.call({}); 'got' } "
        "catch (e) { e.name }") == "TypeError");
    CHECK(b.evaluate("menubar = 1; [menubar, Object.getOwnPropertyDescriptor(window, 'menubar').value].join()") == "1,1");
    // A receiver of null or undefined is the global object.
    CHECK(b.evaluate("Object.getOwnPropertyDescriptor(window, 'origin').set.call(null, 'x'); origin") == "x");
    CHECK(b.evaluate("[focus.call(undefined), blur()].join()") == ",");
}

TEST_CASE("an object that inherits from a WindowProxy reads the window's properties through it") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "", "https://example.test/", nullptr) == PrStatus_Ok);
    CHECK(b.evaluate("var o = Object.create(globalThis); [o.Object === Object, 'self' in o].join()") == "true,true");
    // The getter runs with the object, which is no window.
    CHECK(b.evaluate("try { o.self; 'read' } catch (e) { e.name }") == "TypeError");
}

TEST_CASE("assigning an interface object's property through the WindowProxy or an heir sets a value, as with any") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "", "https://example.test/", nullptr) == PrStatus_Ok);
    CHECK(b.evaluate("window.History = 1; [History, window.propertyIsEnumerable('History')].join()") == "1,false");
    CHECK(b.evaluate("var heir = Object.create(window); heir.Location = 2; "
        "[heir.Location, typeof window.Location, heir.propertyIsEnumerable('Location')].join()") == "2,function,true");
}

TEST_CASE("a window and its frames say which pointers the device has, as a mouse comes and goes") {
    Browser b;
    REQUIRE(prHtmlPageLoad(b.page, "<iframe srcdoc=x></iframe>", "https://a.test/", nullptr) == PrStatus_Ok);
    b.settle();
    constexpr PrStringView kSaid = "[window, frames[0]].map(w => [w.navigator.maxTouchPoints, "
        "w.matchMedia('(pointer: fine)').matches, w.matchMedia('(any-pointer: coarse)').matches, "
        "w.matchMedia('(hover)').matches].join()).join(' ')";
    CHECK(b.evaluate(kSaid) == "0,true,false,true 0,true,false,true");
    prHtmlPageSetPointers(b.page, PrAppPointers{.touchPoints = 5, .mouse = false});
    CHECK(b.evaluate(kSaid) == "5,false,true,false 5,false,true,false");
    prHtmlPageSetPointers(b.page, PrAppPointers{.touchPoints = 5, .mouse = true});
    CHECK(b.evaluate(kSaid) == "5,true,true,true 5,true,true,true");
}
