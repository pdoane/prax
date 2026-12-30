// A page's scripts in lib/js: the window as the realm's global, its timers and microtasks, and its document.

#include "pr/compress_select.h"
#include "pr/dom.h"
#include "pr/font.h"
#include "pr/font_set.h"
#include "pr/html.h"
#include "pr/html_js.h"
#include "pr/html_page.h"
#include "pr/html_storage.h"
#include "pr/html_view.h"
#include "pr/image_select.h"
#include "pr/layout_compositor.h"
#include "pr/raw_string.h"
#include "pr/string_ops.h"
#include "pr/text_font.h"
#include "pr/text_select.h"

#include "tools/harness/harness_clock.h"
#include "tools/harness/test_files.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

// A host whose scripts report to a log, through log(text), which the engine's realmOpened defines.
struct Host {
    PrHtmlJsEngine* engine = nullptr;
    PrRawString log = prRawStringNull();
    PrRawString report = prRawStringNull(); // the last report, whole
    double now = 0;                         // the clock, which moves only when the test steps it
    VariableClock clock{&now};

    ~Host() {
        prRawStringReset(&log);
        prRawStringReset(&report);
    }
};

bool logText(void* PR_NULLABLE context, PrJsCall* call) {
    Host* host = static_cast<Host*>(context);
    PrStringView text = {};
    if (!prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &text))
        return false;
    if (prRawStringView(&host->log).size != 0)
        prRawStringAppend(&host->log, " ");
    prRawStringAppend(&host->log, text);
    return true;
}

void realmOpened(void* PR_NULLABLE context, PrJsRealm* realm, PrHtmlPage* PR_NULLABLE, void* PR_NULLABLE) {
    PrJsObject* function = prJsObjectCreateFunction(realm, "log", 1, logText, context);
    prJsObjectDefine(prJsRealmHeap(realm), prJsRealmGlobal(realm), "log", prJsObjectValue(function),
        PrJsAttribute_Writable | PrJsAttribute_Configurable);
}

// The fonts of a page that is laid out: Tinos, as the default family and the serif family.
struct Fonts {
    PrFontSet* set = prFontSetCreate(nullptr);
    PrTextShaper* shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    PrTextFont* font = nullptr;

    Fonts() {
        const PrFont* face = nullptr;
        REQUIRE(prFontCreate(openFile(format("{}/Tinos-Regular.ttf", PR_FONTS_DIR)), 0, nullptr, &face) == PrStatus_Ok);
        PrFontFaceDescriptor descriptor = prFontFaceDescriptorDefault();
        prFontSetAdd(set, &descriptor, face);
        prFontRelease(face);
        prFontSetSetGeneric(set, PrFontGeneric_Serif, "Tinos");
        prFontSetSetDefaultFamily(set, prFontFamilyFromName("Tinos"));
        PrTextFontDesc desc = {.set = set, .style = prFontStyleDefault()};
        font = prTextFontCreate(&desc);
    }

    ~Fonts() {
        prTextFontRelease(font);
        prTextShaperDestroy(shaper);
        prFontSetDestroy(set);
    }

    Fonts(const Fonts&) = delete;
    Fonts& operator=(const Fonts&) = delete;
};

// An engine whose realms log to the host, with a host whose clock moves only when the test steps it, which decodes
// images with the default codecs, and whose iframes' browsing contexts have the same host.
struct Engine {
    Host host;
    PrHtmlHost base = prHtmlHostDefault(manualClock());
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);

    // The storage of the pages' documents, kept in memory.
    PrHtmlStorageProvider* localStorage;
    PrHtmlStorageProvider* sessionStorage;

    Engine() {
        PrHtmlJsEngineDesc desc = {
            .context = &host,
            .clock = &host.clock,
            .realmOpened = realmOpened,
            // The log keeps the report's first line, the exception, and the whole report is kept apart.
            .report = [](void* context, PrJsRealm*, PrStringView text) {
                Host* host = static_cast<Host*>(context);
                prRawStringReset(&host->report);
                host->report = prRawStringCopy(text);
                size_t end = 0;
                while (end < text.size && text.data[end] != '\n')
                    ++end;
                prRawStringAppend(&host->log, prRawStringView(&host->log).size == 0 ? "uncaught:" : " uncaught:");
                prRawStringAppend(&host->log, PrStringView{text.data, end});
            },
            .console = [](void* context, PrJsRealm*, PrHtmlJsConsoleLevel level, uint32_t depth, PrStringView text) {
                Host* host = static_cast<Host*>(context);
                constexpr PrStringView kLevels[] = {"log", "info", "warn", "error", "debug"};
                if (prRawStringView(&host->log).size != 0)
                    prRawStringAppend(&host->log, " ");
                prRawStringAppend(&host->log, kLevels[level]);
                for (uint32_t i = 0; i < depth; ++i)
                    prRawStringAppend(&host->log, ">");
                prRawStringAppend(&host->log, ":");
                prRawStringAppend(&host->log, text);
            },
        };
        host.engine = prHtmlJsEngineCreate(&desc);
        base.context = this;
        base.clock = &host.clock;
        base.frame = [](void* context, PrHtmlPage*, PrHtmlHost* child) { *child = static_cast<Engine*>(context)->base; };
        PrHtmlStorageProviderDesc memory = {.quotaBytes = 1 << 20};
        localStorage = prHtmlStorageProviderCreate(&memory);
        sessionStorage = prHtmlStorageProviderCreate(&memory);
        base.localStorage = localStorage;
        base.sessionStorage = sessionStorage;
        base.images = images;
    }

    ~Engine() {
        prHtmlJsEngineDestroy(host.engine);
        prHtmlStorageProviderDestroy(localStorage);
        prHtmlStorageProviderDestroy(sessionStorage);
        prImageCodecSetDestroy(images);
        prCompressCodecSetDestroy(compress);
    }

    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;
};

// Loads `source` from `url` in a page that the engine runs scripts for, and runs its tasks until none is left, stepping
// the clock to each that waits, and collecting the heap before each, so what a task keeps for the next is what script
// can still reach. A page with `fonts` is laid out, and its rendering updates run its observers. Returns the log.
String run(PrStringView source, PrStringView url = "https://example.test/a/b?q=1#h", const Fonts* fonts = nullptr) {
    Engine engine;
    Host& host = engine.host;
    if (fonts != nullptr) {
        engine.base.font = fonts->font;
        engine.base.shaper = fonts->shaper;
    }
    PrHtmlHost scripted = prHtmlJsEngineHost(host.engine, &engine.base, true);
    PrHtmlPage* page = prHtmlPageCreate(&scripted);
    CHECK(prHtmlPageLoad(page, source, url, nullptr) == PrStatus_Ok);
    prHtmlJsEngineCheckpoint(host.engine);
    PrDomAgent* agent = prHtmlPageAgent(page);
    for (double delay = prDomAgentNextTaskDelay(agent); delay >= 0; delay = prDomAgentNextTaskDelay(agent)) {
        host.now += delay;
        prJsHeapCollect(prHtmlJsEngineHeap(host.engine));
        prDomAgentRunTask(agent);
        prHtmlJsEngineCheckpoint(host.engine);
    }
    String log(prRawStringView(&host.log));
    prHtmlJsEngineDestroy(host.engine);
    host.engine = nullptr;
    prHtmlPageDestroy(page);
    return log;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// What a realm exposes only in a secure context (html/#secure-contexts), for the window and for a same-origin iframe of
// it, which takes its top-level window's secureness.
constexpr PrStringView kSecureExposed = R"(<iframe srcdoc=x></iframe><script>
    onload = () => log([isSecureContext, typeof PreferenceManager, typeof PreferenceObject, 'preferences' in navigator,
        'randomUUID' in crypto, frames[0].isSecureContext, crossOriginIsolated].join());
    </script>)";

TEST_CASE("a window whose top-level document has a potentially trustworthy URL is a secure context, with its iframes") {
    constexpr PrStringView kUrls[] = {
        "https://host.test/", "http://localhost:8000/", "http://127.0.0.1/",
        "file:///page.html",
    };
    for (PrStringView url : kUrls) {
        CAPTURE(String(url));
        CHECK(run(kSecureExposed, url) == "true,function,function,true,true,true,false");
    }
}

TEST_CASE("a window whose top-level document has an untrustworthy or data: URL exposes no [SecureContext] member") {
    constexpr PrStringView kUrls[] = {"http://host.test/", "data:text/html,x"};
    for (PrStringView url : kUrls) {
        CAPTURE(String(url));
        CHECK(run(kSecureExposed, url) == "false,undefined,undefined,false,false,false,false");
    }
}

TEST_CASE("script meets an element that left the document under the pointer again, with what it stored on it") {
    Fonts fonts;
    Engine engine;
    Host& host = engine.host;
    engine.base.font = fonts.font;
    engine.base.shaper = fonts.shaper;
    PrHtmlHost scripted = prHtmlJsEngineHost(host.engine, &engine.base, true);
    PrHtmlPage* page = prHtmlPageCreate(&scripted);
    CHECK(prHtmlPageLoad(page, R"(<style>body { margin: 0 } div { height: 50px }</style><div class=old></div><div></div>
        <script>
        document.querySelector('.old').mark = 'kept';
        const seen = e => log(e.type + ' ' + e.relatedTarget?.mark);
        document.addEventListener('pointerdown', () => document.querySelector('.old').remove());
        document.addEventListener('pointerover', seen);
        document.addEventListener('mouseover', seen);
        </script>)", "https://example.test/", nullptr) == PrStatus_Ok);
    PrLayoutCompositorDesc compositorDesc{
        .clock = &host.clock,
        .present = [](void* PR_NULLABLE, PrDrawList*, PrColor16) {},
        .target = [](void* PR_NULLABLE) { return prAffine2Identity(); },
        .wantFrame = [](void* PR_NULLABLE) {},
    };
    PrLayoutCompositor* compositor = prLayoutCompositorCreate(&compositorDesc);
    PrHtmlViewDesc viewDesc{.page = page, .compositor = compositor};
    PrHtmlView* view = prHtmlViewCreate(&viewDesc);
    prHtmlViewSetViewport(view, PrVec2{100, 100});
    prHtmlViewFlush(view);
    auto point = [&](PrAppEventKind kind, float y) {
        PrAppEvent event{.kind = kind, .time = prClockNow(&host.clock)};
        event.pointer.type = PrAppPointerType_Mouse;
        event.pointer.position = PrVec2{10, y};
        event.pointer.clicks = 1;
        prHtmlViewEvent(view, &event);
        prHtmlViewFlush(view);
        prHtmlJsEngineCheckpoint(host.engine);
        prJsHeapCollect(prHtmlJsEngineHeap(host.engine));
    };
    point(PrAppEventKind_PointerMove, 10);
    point(PrAppEventKind_PointerDown, 10);
    point(PrAppEventKind_PointerUp, 20);
    point(PrAppEventKind_PointerMove, 30);
    PrStringView log = prRawStringView(&host.log);
    CAPTURE(String(log));
    CHECK(prStringContains(log, "pointerover kept"));
    CHECK(prStringContains(log, "mouseover kept"));
    prHtmlViewDestroy(view);
    prLayoutCompositorDestroy(compositor);
    prHtmlJsEngineDestroy(host.engine);
    host.engine = nullptr;
    prHtmlPageDestroy(page);
}

TEST_CASE("the window is the realm's global, and presents its document and location") {
    CHECK(run(R"(<title>T</title><script>
        log(window === self && window === globalThis && self.window === window);
        log(document.defaultView === window && window.document === document);
        log(window instanceof Window && window instanceof EventTarget);
        log(location.pathname + location.search + location.hash + ' ' + location.protocol + location.host);
        log(document.title + ' ' + document.readyState);
        log(typeof DOMException + ' ' + new DOMException('m', 'NotFoundError').code);
        </script>)") == "true true true /a/b?q=1#h https:example.test T loading function 8");
}

TEST_CASE("microtasks run in order at a checkpoint, before the next task") {
    CHECK(run(R"(<script>
        setTimeout(() => log('task'), 0);
        Promise.resolve().then(() => log('promise'));
        queueMicrotask(() => log('microtask'));
        log('script');
        </script>)") == "script promise microtask task");
}

TEST_CASE("timers pass their arguments, run in order of their timeouts, and clear") {
    CHECK(run(R"(<script>
        setTimeout((a, b) => log(a + b), 20, 'late', '!');
        setTimeout('log("string")', 10);
        const cleared = setTimeout(() => log('cleared'), 0);
        clearTimeout(cleared);
        let count = 0;
        const interval = setInterval(() => { log('tick' + ++count); if (count === 2) clearInterval(interval); }, 0);
        setTimeout(() => Promise.resolve().then(() => log('after timer')), 5);
        </script>)") == "tick1 tick2 after timer string late!");
}

TEST_CASE("the window's listeners see its load event, and a script's exception does not stop the next script") {
    CHECK(run(R"(<script>
        addEventListener('load', (event) => log(event.type + ' ' + (event.currentTarget === window)));
        throw new Error('first');
        </script><script>log('second')</script>)") == "uncaught:Error: first second load true");
}

TEST_CASE("a promise rejected without a handler fires unhandledrejection, which reports it unless canceled") {
    CHECK(run(R"(<script>
        let count = 0;
        addEventListener('unhandledrejection', (event) => {
            log(event.constructor.name + ' ' + event.reason.message + ' ' + (event.promise instanceof Promise));
            if (++count === 1)
                event.preventDefault();
        });
        Promise.reject(new Error('canceled'));
        const late = Promise.reject(new Error('handled'));
        late.catch(() => {});
        setTimeout(() => Promise.reject(new Error('reported')), 0);
        </script>)") == "PromiseRejectionEvent canceled true PromiseRejectionEvent reported true uncaught:Error: reported");
}

TEST_CASE("an iframe's window is the global of a realm of its own, whose parent and top are the page's window") {
    CHECK(run(R"(<title>T</title><script>window.mark = 'outer';</script>
        <iframe srcdoc="<script>log([window.mark === undefined, parent.mark === 'outer', top === parent,
            parent.document.title === 'T', window !== parent, parent.parent === parent])</script>"></iframe>)") ==
        "true,true,true,true,true,true");
}

TEST_CASE("a report is the exception's stack, which names the script and line where it was made") {
    Engine engine;
    PrHtmlHost scripted = prHtmlJsEngineHost(engine.host.engine, &engine.base, true);
    PrHtmlPage* page = prHtmlPageCreate(&scripted);
    CHECK(prHtmlPageLoad(page, "<script>\nfunction f() {\n    throw new TypeError('thrown');\n}\nf();</script>"
        "<script>\n\nlet = ;</script>", "https://example.test/", nullptr) == PrStatus_Ok);
    CHECK(String(prRawStringView(&engine.host.report)) ==
        "SyntaxError: unexpected token (line 7)\n    at https://example.test/:7");
    CHECK(String(prRawStringView(&engine.host.log)) == "uncaught:TypeError: thrown uncaught:SyntaxError: unexpected token (line 7)");
    prHtmlJsEngineDestroy(engine.host.engine);
    engine.host.engine = nullptr;
    prHtmlPageDestroy(page);
}

TEST_CASE("navigator's languages are the page's, a frozen array that stays the same until they change, as Intl's are") {
    Engine engine;
    PrHtmlHost scripted = prHtmlJsEngineHost(engine.host.engine, &engine.base, true);
    PrHtmlPage* page = prHtmlPageCreate(&scripted);
    CHECK(prHtmlPageLoad(page, R"(<script>
        const say = (...values) => log(values.map(String).join(' '));
        say(navigator.language, navigator.languages.join(), new Intl.NumberFormat().resolvedOptions().locale);
        const before = navigator.languages;
        setTimeout(() => say(navigator.language, navigator.languages.join(), navigator.languages !== before,
            navigator.languages === navigator.languages, Object.isFrozen(navigator.languages),
            new Intl.NumberFormat().resolvedOptions().locale), 1);
        </script>)", "https://example.test/", nullptr) == PrStatus_Ok);
    prHtmlPageSetLanguages(page, "fr-CA,en");
    prHtmlJsEngineSetLanguages(engine.host.engine, "en-GB,en");
    PrDomAgent* agent = prHtmlPageAgent(page);
    for (double delay = prDomAgentNextTaskDelay(agent); delay >= 0; delay = prDomAgentNextTaskDelay(agent)) {
        engine.host.now += delay;
        prDomAgentRunTask(agent);
        prHtmlJsEngineCheckpoint(engine.host.engine);
    }
    CHECK(String(prRawStringView(&engine.host.log)) == "en-US en-US en-US fr-CA fr-CA,en true true true en-GB");
    prHtmlJsEngineDestroy(engine.host.engine);
    engine.host.engine = nullptr;
    prHtmlPageDestroy(page);
}

TEST_CASE("a microtask that throws is reported, and the microtasks after it run") {
    Engine engine;
    PrHtmlHost scripted = prHtmlJsEngineHost(engine.host.engine, &engine.base, true);
    PrHtmlPage* page = prHtmlPageCreate(&scripted);
    CHECK(prHtmlPageLoad(page, "<script>queueMicrotask(() => { throw new Error('job'); });"
        "queueMicrotask(() => log('next'));</script>", "https://example.test/", nullptr) == PrStatus_Ok);
    CHECK(prHtmlJsEngineCheckpoint(engine.host.engine));
    CHECK(String(prRawStringView(&engine.host.log)) == "uncaught:Error: job next");
    prHtmlJsEngineDestroy(engine.host.engine);
    engine.host.engine = nullptr;
    prHtmlPageDestroy(page);
}

TEST_CASE("a script's exception fires an ErrorEvent at its window, which reports it unless a listener cancels it") {
    CHECK(run(R"(<script>
        addEventListener('error', e => {
            log([e instanceof ErrorEvent, e.message, e.error.kept, e.cancelable, e.isTrusted].join());
            if (e.error.kept === 'cancel')
                e.preventDefault();
        });
        const made = new ErrorEvent('custom', { message: 'm', lineno: -1, error: 5 });
        log([made.message, made.lineno, made.error, made.filename === '', made instanceof Event].join());
        </script>
        <script>const e = new Error('one'); e.kept = 'cancel'; throw e;</script>
        <script>const f = new Error('two'); f.kept = 'keep'; throw f;</script>)") ==
        "m,4294967295,5,true,true true,Error: one,cancel,true,true true,Error: two,keep,true,true uncaught:Error: two");
}

TEST_CASE("event handlers run from their IDL attributes and their content attributes") {
    CHECK(run(R"html(<body><button id=b onclick="log('content ' + (this === getElementById('b')) + ' ' + event.type + ' ' + id)">x</button>
        <script>
        const b = document.getElementById('b');
        b.click = () => b.dispatchEvent(new Event('click', { cancelable: true }));
        b.click();
        log(typeof b.onclick);
        b.onclick = e => { log('idl ' + e.type); return false; };
        log(b.dispatchEvent(new Event('click', { cancelable: true })));
        b.onclick = 5;
        log(b.onclick);
        onerror = (message, source, lineno, colno, error) => { log('onerror ' + error.message); return true; };
        </script>
        <script>throw new Error('caught');</script>)html") ==
        "content true click b function idl click false null onerror caught");
}

TEST_CASE("the window and its elements have CSSOM View's members, and a media query list is an event target") {
    CHECK(run(R"(<body><div id=d></div><script>
        const say = (...values) => log(values.map(String).join(' '));
        const list = matchMedia('(min-width: 1px)');
        say(list instanceof MediaQueryList, list instanceof EventTarget, list.media, typeof list.matches);
        const f = () => {};
        list.addListener(f);
        list.removeListener(f);
        list.onchange = f;
        say(list.onchange === f, scroll(0, 0) instanceof Promise, typeof innerWidth, typeof devicePixelRatio);
        innerWidth = 5;
        say(innerWidth, Object.getOwnPropertyDescriptor(window, 'innerWidth').value);
        const d = document.getElementById('d');
        say(d.scrollTop, d.clientWidth, d.scrollIntoView() instanceof Promise, document.elementsFromPoint(0, 0).length >= 0);
        </script>)") ==
        "true true (min-width: 1px) boolean true true number number 5 5 0 0 true true");
}

TEST_CASE("the window names its elements and frames through its named properties object") {
    CHECK(run(R"html(<body><div id=target></div><p id=toString></p><iframe name=f></iframe><script>
        const say = (...values) => log(values.map(String).join(' '));
        const named = Object.getPrototypeOf(Window.prototype);
        say(target === document.getElementById('target'), window.target === target, 'target' in window,
            Object.prototype.toString.call(named), Object.getPrototypeOf(named) === EventTarget.prototype);
        say(toString === Object.prototype.toString, f === frames[0], typeof nothing);
        const d = Object.getOwnPropertyDescriptor(named, 'target');
        say(d.writable, d.enumerable, d.configurable, delete named.target, Reflect.defineProperty(named, 'x', {}));
        say(Reflect.setPrototypeOf(named, null), Object.isExtensible(named), Reflect.preventExtensions(named));
        </script>
        <script>var target = 5; log(target);</script>)html") ==
        "true true true [object WindowProperties] true true true undefined true false true false false false true false 5");
}

TEST_CASE("the UI events take their init dictionaries, and a dispatched event keeps its interface") {
    CHECK(run(R"(<body><script>
        const say = (...values) => log(values.map(String).join(' '));
        const m = new MouseEvent('click', { clientX: 3, button: 0, shiftKey: true, view: window, detail: 2.9 });
        say(m instanceof UIEvent, m.x, m.shiftKey, m.getModifierState('Shift'), m.view === window, m.detail);
        const w = new WheelEvent('wheel', { deltaY: 5, deltaMode: WheelEvent.DOM_DELTA_LINE });
        say(w instanceof MouseEvent, w.deltaY, w.deltaMode);
        const k = new KeyboardEvent('keydown', { key: 'a', code: 'KeyA', repeat: 0, location: 1 });
        say(k.key, k.code, k.repeat, k.location === KeyboardEvent.DOM_KEY_LOCATION_LEFT);
        const i = new InputEvent('input', { data: null, inputType: 'insertText' });
        say(i.data, i.inputType, new CompositionEvent('c', { data: 'x' }).data, new FocusEvent('f').relatedTarget);
        let seen = null;
        document.body.addEventListener('keyup', e => { seen = e; });
        document.body.dispatchEvent(new KeyboardEvent('keyup', { key: 'b' }));
        say(seen instanceof KeyboardEvent, seen.key);
        </script>)") == "true 3 true true true 2 true 5 1 a KeyA false true null insertText x null true b");
}

TEST_CASE("a PointerEvent takes its init dictionary, and a MouseEvent reports its movement and page coordinates") {
    CHECK(run(R"(<body><script>
        const say = (...values) => log(values.map(String).join(' '));
        const inner = new PointerEvent('pointermove', { pointerId: 3 });
        const p = new PointerEvent('pointermove', { pointerId: 7, pointerType: 'pen', pressure: 0.1, tiltX: 30,
            width: 4, isPrimary: true, coalescedEvents: [inner], movementX: 2, clientX: 5 });
        say(p instanceof MouseEvent, p.pointerId, p.pointerType, p.pressure === Math.fround(0.1), p.tiltX, p.width,
            p.height, p.isPrimary, p.movementX, p.getCoalescedEvents()[0] === inner, p.getPredictedEvents().length);
        say(typeof p.altitudeAngle, p.pageX, p.offsetX, p.layerY);
        try { new PointerEvent('x', { width: NaN }); } catch (e) { say(e.name); }
        try { new PointerEvent('x', { coalescedEvents: [new MouseEvent('m')] }); } catch (e) { say(e.name); }
        try { document.body.setPointerCapture(9); } catch (e) { say(e.name); }
        say(document.body.hasPointerCapture(9));
        try { Object.getOwnPropertyDescriptor(MouseEvent.prototype, 'pageX').get.call({}); } catch (e) { say(e.name); }
        </script>)") ==
        "true 7 pen true 30 4 1 true 2 true 0 number 5 5 0 TypeError TypeError NotFoundError false TypeError");
}

TEST_CASE("an observer that observes an element lives without script's reference, and delivers its entries") {
    Fonts fonts;
    CHECK(run(R"(<body><div id=box style="width:40px;height:10px;padding:5px"></div><script>
        const say = (...values) => log(values.map(String).join(' '));
        new ResizeObserver((entries, observer) => {
            const entry = entries[0];
            say('resize', entries.length, entry.target.id, entry.contentRect.width, entry.contentRect.x,
                entry.borderBoxSize[0].inlineSize, entry.contentBoxSize === entry.contentBoxSize,
                Object.isFrozen(entry.borderBoxSize), observer instanceof ResizeObserver);
            observer.disconnect();
        }).observe(box);
        new IntersectionObserver((entries, observer) => {
            say('intersect', entries[0].target.id, entries[0].isIntersecting, entries[0].rootBounds !== null,
                entries[0].boundingClientRect === entries[0].boundingClientRect);
            observer.disconnect();
        }, { threshold: [0, 1] }).observe(box);
        const observer = new IntersectionObserver(() => {}, { rootMargin: '10px' });
        say(observer.rootMargin, observer.thresholds.length, observer.thresholds === observer.thresholds,
            observer.root, observer.takeRecords().length);
        try { new IntersectionObserver(() => {}, { threshold: 2 }); } catch (e) { say(e.name); }
        try { new IntersectionObserver(() => {}, { rootMargin: 'x' }); } catch (e) { say(e.name); }
        try { new ResizeObserver(() => {}).observe(box, { box: 'x' }); } catch (e) { say(e.name); }
        </script>)", "https://example.test/", &fonts) ==
        "10px 10px 10px 10px 1 true null 0 RangeError SyntaxError TypeError "
        "resize 1 box 40 5 50 true true true intersect box true true true");
}

TEST_CASE("what an observer's callback throws is reported, and the deliveries go on") {
    Fonts fonts;
    CHECK(run(R"(<body><div id=box style="width:40px;height:10px"></div><script>
        onerror = message => log('reported ' + message);
        new ResizeObserver(() => { throw new Error('resize'); }).observe(box);
        new IntersectionObserver(() => { throw new Error('intersect'); }).observe(box);
        </script>)", "https://example.test/", &fonts) == "reported Error: resize uncaught:Error: resize reported Error: intersect uncaught:Error: intersect");
}

TEST_CASE("a getter of a promise rejects its promise for a wrong this, however often script reads it") {
    CHECK(run(R"(<script>
        const impostor = Object.create(FontFace.prototype);
        const answers = [];
        for (let i = 0; i < 4; ++i) {
            try {
                const loaded = impostor.loaded;
                answers.push(loaded instanceof Promise);
                loaded.catch(() => {});
            } catch (e) {
                answers.push(e.name);
            }
        }
        log(answers.join());
        </script>)", "https://example.test/") == "true,true,true,true");
}

TEST_CASE("an ImageData whose resizable buffer shrank holds no pixels to put") {
    CHECK(run(R"(<script>
        const context = document.createElement('canvas').getContext('2d');
        const buffer = new ArrayBuffer(16, {maxByteLength: 16});
        const image = new ImageData(new Uint8ClampedArray(buffer), 2, 2);
        buffer.resize(4);
        try { context.putImageData(image, 0, 0); log('put'); } catch (e) { log(e.name); }
        </script>)", "https://example.test/") == "InvalidStateError");
}

TEST_CASE("a legacy factory function shares its interface's prototype, which names the interface's constructor") {
    CHECK(run(R"(<script>
        const say = (...values) => log(values.map(String).join(' '));
        const pairs = [[Image, HTMLImageElement], [Audio, HTMLAudioElement], [Option, HTMLOptionElement]];
        for (const [factory, constructor] of pairs) {
            const prototype = Object.getOwnPropertyDescriptor(factory, 'prototype');
            say(factory.name, factory.prototype === constructor.prototype,
                constructor.prototype.constructor === constructor, prototype.writable, prototype.configurable,
                new factory() instanceof constructor);
        }
        say(Object.getOwnPropertyDescriptor(window, 'Image').writable, delete window.Option, typeof Option);
        </script>)", "https://example.test/") ==
        "Image true true false false true Audio true true false false true Option true true false false true "
        "true true undefined");
}

TEST_CASE("an observer whose callback is a revoked proxy reports the TypeError that calling it throws") {
    Fonts fonts;
    CHECK(run(R"(<body><div id=box style="width:40px;height:10px"></div><script>
        onerror = message => { log('reported ' + message); return true; };
        const { proxy, revoke } = Proxy.revocable(() => {}, {});
        new ResizeObserver(proxy).observe(box);
        revoke();
        </script>)", "https://example.test/", &fonts) == "reported TypeError: the proxy is revoked");
}

TEST_CASE("an SVG anchor's relList takes only an SVG anchor as its this") {
    CHECK(run(R"(<body><table></table><svg><a></a></svg><script>
        const get = Object.getOwnPropertyDescriptor(SVGAElement.prototype, 'relList').get;
        const table = document.querySelector('table');
        try { get.call(table); log('read'); } catch (e) { log(e.name); }
        log(String(table.rows) + ' ' + (get.call(document.querySelector('a')) instanceof DOMTokenList));
        </script>)", "https://example.test/") == "TypeError [object HTMLCollection] true");
}

TEST_CASE("an animation on a frame's timeline is the frame's document's, which runs it to its end") {
    Fonts fonts;
    CHECK(run(R"(<iframe srcdoc="<div id=x></div>"></iframe><script>
        onload = () => {
            const frame = frames[0];
            const effect = new KeyframeEffect(frame.document.getElementById('x'), [{opacity: 0}, {opacity: 1}], 40);
            const animation = new Animation(effect, frame.document.timeline);
            animation.play();
            animation.finished.then(() => log('finished ' + animation.playState));
        };
        </script>)", "https://example.test/", &fonts) == "finished finished");
}

TEST_CASE("a timer's source text runs nowhere that scripting is disabled, though another window set it") {
    CHECK(run(R"html(<iframe sandbox="allow-same-origin" srcdoc="<p>hi</p>"></iframe><script>
        onload = () => {
            const frame = frames[0];
            frame.setTimeout("parent.log('text')", 10);
            frame.setTimeout(() => log('function'), 10);
            setTimeout(() => log('done'), 100);
        };
        </script>)html", "https://example.test/") == "function done");
}

TEST_CASE("Typed OM and hyperlink members take only their own interface's objects as this") {
    CHECK(run(R"(<body><script>
        const names = [];
        const tries = [
            () => Object.getOwnPropertyDescriptor(CSSTranslate.prototype, 'x').set.call(CSS.px(1), CSS.px(3)),
            () => Object.getOwnPropertyDescriptor(CSSRotate.prototype, 'angle').set.call(new CSSSkewX(CSS.deg(1)), CSS.deg(2)),
            () => Object.getOwnPropertyDescriptor(CSSKeywordValue.prototype, 'value').get.call(new CSSVariableReferenceValue('--x')),
            () => Object.getOwnPropertyDescriptor(MathMLAnchorElement.prototype, 'href').get.call(document.body),
            () => Object.getOwnPropertyDescriptor(HTMLAnchorElement.prototype, 'host').set.call(document.body, 'x'),
        ];
        for (const f of tries) {
            try { f(); names.push('none'); } catch (e) { names.push(e.name); }
        }
        log(names.join());
        </script>)", "https://example.test/") == "TypeError,TypeError,TypeError,TypeError,TypeError");
}

TEST_CASE("import() rejects in a window whose scripting is disabled") {
    CHECK(run(R"html(<iframe sandbox="allow-same-origin" srcdoc="<p>x</p>"></iframe><script>
        onload = () => frames[0].eval('import("data:text/javascript,1")').catch(e => log(e.name));
        </script>)html", "https://example.test/") == "TypeError");
}

TEST_CASE("timers clear by any id that converts, frames take functions, and rejections are no error events") {
    CHECK(run(R"(<script>
        const id = setTimeout(() => log('timer ran'), 10);
        clearTimeout(String(id));
        clearTimeout(1e20);
        try { requestAnimationFrame({}); } catch (e) { log(e.name); }
        onerror = () => log('onerror');
        addEventListener('error', () => log('error event'));
        addEventListener('unhandledrejection', e => log('unhandledrejection ' + e.reason));
        Promise.reject('R');
        </script>)", "https://example.test/") == "TypeError unhandledrejection R uncaught:R");
}

TEST_CASE("unforgeable members are each object's own, which no prototype's change overrides") {
    CHECK(run(R"(<script>
        Object.defineProperty(Event.prototype, 'isTrusted', {get: () => true});
        const event = new MouseEvent('x');
        const own = Object.getOwnPropertyDescriptor(event, 'isTrusted');
        const href = Object.getOwnPropertyDescriptor(location, 'href');
        log([event.isTrusted, own.configurable, href.configurable, Object.hasOwn(location, 'reload'),
            Object.hasOwn(document, 'location'), Object.getOwnPropertyNames(new Event('y')).join()].join());
        </script>)", "https://example.test/") == "false,false,false,true,true,isTrusted");
}

TEST_CASE("records read each key's value in turn, forwarding setters check this, and arguments convert in order") {
    CHECK(run(R"(<body><div></div><script>
        const o = {get a() { delete o.b; return '1'; }, b: '2'};
        const params = String(new URLSearchParams(o));
        const style = Object.getOwnPropertyDescriptor(HTMLElement.prototype, 'style').set;
        let forwarded = 'none';
        try { style.call({style: {}}, 'color: red'); } catch (e) { forwarded = e.name; }
        const div = document.querySelector('div');
        Object.defineProperty(div.style, 'cssText', {value: 'x', writable: false});
        let refused = 'none';
        try { div.style = 'color: red'; } catch (e) { refused = e.name; }
        let order = 'none';
        try { new QuotaExceededError({toString() { throw 'message'; }}, 5); } catch (e) { order = String(e); }
        log([params, forwarded, refused, order].join());
        </script>)", "https://example.test/") == "a=1,TypeError,none,message");
}

TEST_CASE("a checkpoint's rejections are notified in a task of their own, once handled ones are left out") {
    // The tasks T1 and T2 are queued together, so T1's notification waits behind T2, and T4 handles B before B's runs.
    // A, notified about and still unhandled, fires rejectionhandled once T4 handles it too.
    CHECK(run(R"(<script>
        addEventListener('unhandledrejection', e => { e.preventDefault(); log('unhandled:' + e.reason); });
        addEventListener('rejectionhandled', e => log('rejectionhandled:' + e.reason));
        let A, B;
        addEventListener('message', () => { log('T4'); B.catch(() => {}); A.catch(() => {}); });
        const channel = new MessageChannel();
        let step = 0;
        channel.port1.onmessage = () => {
            if (step++ === 0) {
                log('T1');
                A = Promise.reject('A');
            } else {
                log('T2');
                B = Promise.reject('B');
                postMessage('x', '*');
            }
        };
        channel.port2.postMessage(1);
        channel.port2.postMessage(2);
        </script>)") == "T1 T2 unhandled:A T4 rejectionhandled:A");
}

TEST_CASE("a filter that runs its own iterator again throws, and leaves the iterator's traversal as it was") {
    CHECK(run(R"(<div id=a><p>1</p><p>2</p></div><script>
        var it = document.createNodeIterator(document.getElementById('a'), NodeFilter.SHOW_ELEMENT, function (n) {
            try { it.nextNode(); } catch (e) { log(e.name); }
            return NodeFilter.FILTER_ACCEPT;
        });
        log(it.nextNode().id);
        log(it.nextNode().textContent);
        </script>)") == "InvalidStateError a InvalidStateError 1");
}

TEST_CASE("script that inserts a script checkpoints once the outermost script ends") {
    CHECK(run(R"(<body><script>
        queueMicrotask(() => log('microtask'));
        const inner = document.createElement('script');
        inner.textContent = 'log("inner")';
        document.body.appendChild(inner);
        log('after');
        </script>)") == "inner after microtask");
}

TEST_CASE("a Location is an exotic object: own valueOf and @@toPrimitive, an immutable prototype, always extensible") {
    CHECK(run(R"(<script>
        const own = name => Object.getOwnPropertyDescriptor(location, name);
        const v = own('valueOf');
        const p = Object.getOwnPropertyDescriptor(location, Symbol.toPrimitive);
        log([v.value === Object.prototype.valueOf, v.writable, v.configurable, p.value === undefined, p.configurable].join(' '));
        let r = [];
        try { Object.setPrototypeOf(location, {}); } catch (e) { r.push(e.name); }
        r.push(Reflect.setPrototypeOf(location, Object.getPrototypeOf(location)));
        try { Object.preventExtensions(location); } catch (e) { r.push(e.name); }
        r.push(Object.isExtensible(location));
        log(r.join());
        </script>)") == "true false false true false TypeError,true,TypeError,true");
}

TEST_CASE("an element's labels is the same list while it is labelable, and null while it is not") {
    CHECK(run(R"(<label for=i>x</label><input id=i><script>
        const input = document.getElementById('i');
        const first = input.labels;
        log([first === input.labels, first.length].join(' '));
        input.type = 'hidden';
        log(input.labels);
        input.type = 'text';
        log(input.labels === first);
        </script>)") == "true 1 null true");
}

TEST_CASE("a dependent signal that script lets go of hears its sources' abort, as long as something listens") {
    // The test's loop collects before each task, so the dependent's wrapper goes unless its sources hold it.
    CHECK(run(R"(<script>
        const controller = new AbortController();
        (() => {
            const dependent = AbortSignal.any([controller.signal]);
            dependent.addEventListener('abort', () => log('listener'));
            dependent.onabort = () => log('handler');
        })();
        setTimeout(() => controller.abort(), 0);
        </script>)") == "listener handler");
}

TEST_CASE("postMessage refuses a target origin that is no URL before it transfers anything") {
    CHECK(run(R"(<script>
        const buffer = new ArrayBuffer(8);
        try { postMessage(1, 'no url', [buffer]); } catch (e) { log(e.name); }
        log(buffer.byteLength);
        </script>)") == "SyntaxError 8");
}

TEST_CASE("sequence arguments take any iterable, and dictionaries convert their members in order, each once") {
    CHECK(run(R"(<script>
        const controller = new AbortController();
        const any = AbortSignal.any(new Set([controller.signal]));
        controller.abort();
        log(any.aborted);
        let reads = 0;
        new PointerEvent('pointerdown', { get pointerId() { ++reads; return 1; } });
        log(reads);
        const order = [];
        const init = name => ({ get() { order.push(name); return name === 'mode' ? 'open' : undefined; } });
        const options = Object.defineProperties({}, { mode: init('mode'), clonable: init('clonable'),
            serializable: init('serializable'), delegatesFocus: init('delegatesFocus'),
            slotAssignment: init('slotAssignment') });
        document.createElement('div').attachShadow(options);
        log(order.join());
        order.length = 0;
        performance.mark('m', { get startTime() { order.push('startTime'); return 1; },
            get detail() { order.push('detail'); return { get x() { order.push('serialize'); } }; } });
        log(order.join());
        </script>)") == "true 1 clonable,delegatesFocus,mode,serializable,slotAssignment detail,startTime,serialize");
}

TEST_CASE("a record converts each key before it reads the key's value") {
    CHECK(run(R"(<script>
        try {
            new Headers({ get ['Ā']() { log('read'); return 'x'; } });
        } catch (e) { log(e.name); }
        const params = new URLSearchParams({ a: '1', get b() { return '2'; } });
        log(params.toString());
        </script>)") == "TypeError a=1&b=2");
}

TEST_CASE("a form's and a select's indexed reads follow changes to their trees") {
    CHECK(run(R"(<form id=f><input name=a><input name=b></form><select id=s><option>1<option>2</select><script>
        const form = document.getElementById('f');
        const select = document.getElementById('s');
        log([form[0].name, form[1].name, form.length, select[1].text, select.length].join(' '));
        const c = document.createElement('input');
        c.name = 'c';
        form.prepend(c);
        select.firstChild.remove();
        log([form[0].name, form[2].name, form.length, select[0].text, String(select[1]), select.length].join(' '));
        </script>)") == "a b 2 2 2 c b 3 2 undefined 1");
}

TEST_CASE("a FormData body is its multipart/form-data encoding, whose type names its boundary") {
    CHECK(run(R"(<script>
        const data = new FormData();
        data.append('a"\nb', 'x\ny');
        const response = new Response(data);
        const type = response.headers.get('content-type');
        const boundary = type.slice(type.indexOf('boundary=') + 9);
        log(type.startsWith('multipart/form-data; boundary='));
        response.text().then(text => log(text === '--' + boundary + '\r\nContent-Disposition: form-data; ' +
            'name="a%22%0D%0Ab"\r\n\r\nx\r\ny\r\n--' + boundary + '--\r\n'));
        </script>)") == "true true");
}

TEST_CASE("fetch's dictionaries convert in order, and fill their headers once the whole of them is converted") {
    CHECK(run(R"(<script>
        const order = [];
        Response.json({ toJSON() { order.push('toJSON'); return 1; } },
            { get status() { order.push('status'); return 200; } });
        try {
            new Request('https://example.test/', { headers: [['bad name', 'x']],
                get method() { order.push('method'); return 'GET'; } });
        } catch (e) { order.push(e.name); }
        try {
            new Headers([['a', 'b', 'c'], { [Symbol.iterator]() { order.push('pair'); return [][Symbol.iterator](); } }]);
        } catch (e) { order.push(e.name); }
        try {
            CSS.registerProperty({ get initialValue() { order.push('initialValue'); }, get name() { order.push('name'); } });
        } catch (e) { order.push(e.name); }
        log(order.join());
        </script>)") == "status,toJSON,method,TypeError,pair,TypeError,TypeError");
}

TEST_CASE("XMLHttpRequest's methods and header names are ByteStrings") {
    CHECK(run(R"(<script>
        const request = new XMLHttpRequest();
        const names = [];
        try { request.open('Ā', 'a'); } catch (e) { names.push(e.name); }
        request.open('GET', 'a', true, null, undefined);
        try { request.setRequestHeader('a', 'Ā'); } catch (e) { names.push(e.name); }
        try { request.getResponseHeader('Ā'); } catch (e) { names.push(e.name); }
        log(names.join());
        </script>)") == "TypeError,TypeError,TypeError");
}

TEST_CASE("a union of a number and a sequence takes an object without an iterator as a number") {
    CHECK(run(R"(<script>
        const observer = new IntersectionObserver(() => {}, { threshold: { valueOf() { return 0.5; } } });
        log(observer.thresholds.join());
        </script>)") == "0.5");
}

TEST_CASE("FontFaceSet.load waits for its faces without script's Promise.all") {
    CHECK(run(R"(<script>
        Promise.all = () => { log('script'); };
        document.fonts.load('10px nothing').then(faces => log(faces.length));
        </script>)") == "0");
}

TEST_CASE("a keyframe's base members convert before its properties are listed") {
    CHECK(run(R"(<body><script>
        const order = [];
        const frame = new Proxy({ opacity: '1' }, {
            ownKeys(target) { order.push('keys'); return Reflect.ownKeys(target); },
            get(target, key) { if (typeof key === 'string') order.push(key); return target[key]; },
        });
        document.body.animate([frame], 10);
        log(order.join());
        </script>)") == "composite,easing,offset,keys,opacity");
}

TEST_CASE("a collection read through a node's own cache follows the node between documents") {
    CHECK(run(R"(<script>
        const other = document.implementation.createHTMLDocument('');
        const form = document.createElement('form');
        for (let i = 0; i < 3; i++) form.appendChild(document.createElement('input'));
        const before = [form.length, form[1].localName].join();
        other.adoptNode(form);
        while (form.firstChild) form.firstChild.remove();
        document.adoptNode(form);
        log([before, form.length, String(form[1])].join(' '));
        </script>)") == "3,input 0 undefined");
}

TEST_CASE("each callback that the user agent runs ends in a microtask checkpoint, and script's own dispatch does not") {
    CHECK(run(R"(<script>
        const channel = new MessageChannel();
        channel.port1.addEventListener('message', () => { log('first'); Promise.resolve().then(() => log('micro')); });
        channel.port1.addEventListener('message', () => log('second'));
        channel.port1.start();
        channel.port2.postMessage(1);
        const target = new EventTarget();
        target.addEventListener('x', () => { log('a'); Promise.resolve().then(() => log('a micro')); });
        target.addEventListener('x', () => log('b'));
        target.dispatchEvent(new Event('x'));
        log('dispatched');
        </script>)") == "a b dispatched a micro first micro second");
}

TEST_CASE("a script's exception is reported before its microtasks run, and its error listeners run together") {
    CHECK(run(R"(<script>
        addEventListener('error', (e) => { log('listener 1'); e.preventDefault();
            Promise.resolve().then(() => log('micro 1')); });
        addEventListener('error', () => log('listener 2'));
        </script><script>
        Promise.resolve().then(() => log('script micro'));
        throw new Error('x');
        </script>)") == "listener 1 listener 2 script micro micro 1");
}

TEST_CASE("an image that loads lazily waits until it nears the viewport, and its document's load waits not") {
    Fonts fonts;
    CHECK(run(R"HTML(<body style="margin:0"><img id=near loading=lazy onload="log('near load')"
        src="data:image/gif;base64,R0lGODlhAQABAIAAAAAAAP///yH5BAEAAAAALAAAAAABAAEAAAIBRAA7"><div style="height:100000px"></div><img id=far
        loading=lazy onload="log('far load')" src="data:image/gif;base64,R0lGODlhAQABAIAAAAAAAP///yH5BAEAAAAALAAAAAABAAEAAAIBRAA7"><script>
        log(['parsed', near.complete, far.complete].join(' '));
        addEventListener('load', () => {
            log(['load', far.complete].join(' '));
            requestAnimationFrame(() => setTimeout(() => { log(['shown', far.complete].join(' ')); far.scrollIntoView(); }));
        });
        </script>)HTML", "https://example.test/", &fonts) ==
        "parsed false false load false near load shown false far load");
}

TEST_CASE("a transferred buffer moves its contents as the serialization leaves them, and one detached meanwhile fails") {
    CHECK(run(R"(<script>
        const buffer = new ArrayBuffer(4);
        const out = structuredClone({ b: buffer, get x() { new Uint8Array(buffer)[0] = 42; return 1; } },
            { transfer: [buffer] });
        const resizable = new ArrayBuffer(4, { maxByteLength: 16 });
        const grown = structuredClone({ b: resizable, get x() { resizable.resize(12); return 1; } },
            { transfer: [resizable] });
        const lost = new ArrayBuffer(8);
        let error = 'none';
        try {
            structuredClone({ get x() { structuredClone(0, { transfer: [lost] }); return 1; } }, { transfer: [lost] });
        } catch (e) { error = e.name; }
        log([new Uint8Array(out.b)[0], buffer.byteLength, grown.b.byteLength, error, out.b === out.b].join(' '));
        </script>)") == "42 0 12 DataCloneError true");
}

TEST_CASE("XMLSerializer declares namespaces where needed, and innerHTML of an XML document must be well-formed") {
    CHECK(run(R"(<script>
        const doc = new DOMParser().parseFromString('<r xmlns="u"><a:b xmlns:a="v" a:c="1"/><d/></r>', 'text/xml');
        const root = doc.documentElement;
        root.setAttributeNS('w', 'x', 'y');
        root.appendChild(doc.createComment('bad--comment'));
        const out = new XMLSerializer().serializeToString(root);
        let thrown = 'none';
        try { root.innerHTML; } catch (e) { thrown = e.name; }
        const html = document.createElement('p');
        html.setAttribute('title', 'a\tb');
        log([out, thrown, new XMLSerializer().serializeToString(html)].join(' | '));
        </script>)") ==
        "<r xmlns=\"u\" xmlns:ns1=\"w\" ns1:x=\"y\"><a:b xmlns:a=\"v\" a:c=\"1\"/><d/><!--bad--comment--></r> | "
        "InvalidStateError | <p xmlns=\"http://www.w3.org/1999/xhtml\" title=\"a&#x9;b\"></p>");
}

TEST_CASE("markup set in an XML document parses as XML, in the namespaces in scope, and a template keeps its contents") {
    CHECK(run(R"(<script>
        const doc = new DOMParser().parseFromString('<r xmlns="u" xmlns:p="v"><c/></r>', 'application/xml');
        const c = doc.documentElement.firstChild;
        c.innerHTML = '<d/><p:e/>';
        let thrown = 'none';
        try { c.innerHTML = '<unclosed>'; } catch (e) { thrown = e.name; }
        const t = new DOMParser().parseFromString(
            '<html xmlns="http://www.w3.org/1999/xhtml"><template><i/></template></html>', 'application/xml');
        const template = t.querySelector('template');
        log([c.firstChild.namespaceURI, c.lastChild.namespaceURI, c.childNodes.length, thrown,
            template.childNodes.length, template.content.childNodes.length].join(' '));
        </script>)") == "u v 2 SyntaxError 0 1");
}

TEST_CASE("an event handler's body cannot reach past its function, and its scope holds its form owner") {
    CHECK(run(R"html(<form id=f data-x=1><input id=i onclick="log(typeof elements + ' ' + typeof value)"></form>
        <div id=d onclick="}, log('escaped'), function() {"></div>
        <script>
        document.getElementById('i').click();
        let reported = 'none';
        addEventListener('error', (e) => { reported = e.error.name; e.preventDefault(); });
        const d = document.getElementById('d');
        log(String(d.onclick) + ' ' + reported);
        </script>)html") == "object string null SyntaxError");
}

TEST_CASE("the parser inserts as the DOM does: an observer has its records, and a custom element its connectedCallback") {
    CHECK(run(R"(<script>
        customElements.define('x-c', class extends HTMLElement { connectedCallback() { log('connected'); } });
        const records = [];
        new MutationObserver((list) => {
            for (const record of list)
                for (const node of record.addedNodes)
                    records.push(node.nodeName);
        }).observe(document.body || document.documentElement, {childList: true, subtree: true});
        </script><body><x-c></x-c><p>t</p><script>
        queueMicrotask(() => log(records.filter((name) => name !== '#text').join(',')));
        </script>)") == "connected BODY,X-C,P,SCRIPT");
}

TEST_CASE("the shadow tree that a parsed custom element's constructor attaches takes its insertion steps with the host") {
    // The inner element comes from a parsed template's contents, which no registry upgrades, and is upgraded once the
    // parser connects its host, after the script in the shadow tree has run as the insertion's post-connection step
    // (html/#insert-an-element-at-the-adjusted-insertion-location). The tree's style element makes its sheet.
    CHECK(run(R"html(<template id=t><x-inner></x-inner></template><script>
        customElements.define('x-inner', class extends HTMLElement {
            constructor() { super(); log('inner ' + this.isConnected); }
            connectedCallback() { log('inner connected'); }
        });
        customElements.define('x-outer', class extends HTMLElement {
            constructor() {
                super();
                const script = document.createElement('script');
                script.textContent = "log('script')";
                const style = document.createElement('style');
                style.textContent = 'x-inner { color: rgb(1, 2, 3) }';
                const shadow = this.attachShadow({mode: 'open'});
                shadow.append(style, document.getElementById('t').content.cloneNode(true), script);
            }
            connectedCallback() { log('outer connected'); }
        });
        </script><x-outer></x-outer><script>
        log(document.querySelector('x-outer').shadowRoot.querySelector('style').sheet.cssRules.length);
        </script>)html") == "script outer connected inner true inner connected 1");
}

TEST_CASE("a srcdoc document resolves URLs against its container's base, and a window's getter is its own realm's") {
    CHECK(run(R"(<base href="https://example.test/base/"><iframe srcdoc="<a href=x>x</a>"></iframe><script>
        const frame = document.querySelector('iframe');
        frame.onload = () => {
            const inner = frame.contentWindow;
            const getter = Object.getOwnPropertyDescriptor(window, 'customElements').get;
            log([inner.document.querySelector('a').href, getter.call(inner) === inner.customElements,
                getter.call(inner) !== customElements].join(' '));
        };
        </script>)") == "https://example.test/base/x true true");
}

TEST_CASE("an exception, a measure's options and an animation's duration convert as their unions say") {
    CHECK(run(R"(<div id=d></div><script>
        const e = new DOMException('m', 'QuotaExceededError');
        const quota = new QuotaExceededError('q');
        performance.mark('a');
        const measure = performance.measure('m', null);
        const animation = document.getElementById('d').animate([{opacity: 0}, {opacity: 1}], '250');
        log([e.constructor.name, e.name, quota.constructor.name, measure.startTime === 0,
            animation.effect.getTiming().duration].join(' '));
        </script>)") == "DOMException QuotaExceededError QuotaExceededError true 250");
}

TEST_CASE("a shared buffer is no BufferSource of a union, which throws rather than converting it to a string") {
    CHECK(run(R"(<script>
        const shared = new Uint8Array(new SharedArrayBuffer(4));
        const names = [];
        for (const make of [() => new Response(shared), () => new Blob([shared]), () => new FontFace('f', shared)]) {
            try { make(); names.push('none'); } catch (e) { names.push(e.name); }
        }
        log(names.join(' '));
        </script>)") == "TypeError TypeError TypeError");
}

TEST_CASE("trees of any depth serialize and adopt, and made-up prefixes keep their names however many there are") {
    // The tree is parsed, as script that builds it a level at a time makes a wrapper of each level, whose release walks
    // the detached tree to its root.
    CHECK(run(R"(<script>
        const doc = new DOMParser().parseFromString('<a>'.repeat(100000) + '</a>'.repeat(100000), 'application/xml');
        const tree = doc.documentElement;
        const xml = new XMLSerializer().serializeToString(tree);
        const adopted = document.adoptNode(tree);
        const holder = document.createElement('div');
        holder.appendChild(adopted);
        const html = holder.innerHTML;
        const c = doc.createElement('c');
        for (let i = 0; i < 40; i++) c.setAttributeNS('urn:' + i, 'b' + i, 'w');
        const prefixed = new XMLSerializer().serializeToString(c);
        log([xml.length, adopted.ownerDocument === document, html.length, prefixed.includes(' ns40:b39="w"')].join(' '));
        </script>)") == "699997 true 700000 true");
}

TEST_CASE("markup nested thousands deep parses, serializes, and is walked by script to its depth") {
    CHECK(run(R"(<script>
        const n = 2000;
        const xml = new DOMParser().parseFromString('<a>'.repeat(n) + '</a>'.repeat(n), 'application/xml');
        const html = new DOMParser().parseFromString('<div><p><span><b><i>'.repeat(n / 5), 'text/html');
        const text = new XMLSerializer().serializeToString(xml);
        // Script walks down a document's tree in time in proportion to the depth that it reaches, since a reference
        // to a node that a document counts costs the same at any depth.
        let depth = 0;
        for (let node = xml.documentElement; node.firstElementChild; node = node.firstElementChild)
            ++depth;
        log([text.length, html.body.innerHTML.split('<div>').length - 1, depth].join(' '));
        </script>)") == "13997 400 1999");
}

TEST_CASE("Response.redirect, and a response's status checked before its headers") {
    CHECK(run(R"(<script>
        const r = Response.redirect('/next', 301);
        const results = [r.status, r.headers.get('location')];
        try { Response.redirect('/x', 200); } catch (e) { results.push(e.name); }
        try { new Response(null, { status: 99, headers: [['bad name', 'v']] }); } catch (e) { results.push(e.name); }
        const params = new URLSearchParams('b=1&a=2&b=0&a=1');
        params.sort();
        const headers = new Headers([['b', '1'], ['a', '2'], ['B', '3'], ['set-cookie', 'x'], ['set-cookie', 'y']]);
        results.push(params.toString(), [...headers].join(';'));
        log(results.join(' '));
        </script>)", "https://example.test/a/b") ==
        "301 https://example.test/next RangeError RangeError a=2&a=1&b=1&b=0 a,2;b,1, 3;set-cookie,x;set-cookie,y");
}

TEST_CASE("a face settles its promise, and the document's set keeps its faces and its state") {
    CHECK(run(R"(<script>
        const say = (...values) => log(values.map(String).join(' '));
        const face = new FontFace('Test', new Uint8Array([1, 2, 3]), { weight: 'bold', style: 'italic' });
        say(face.family, face.weight, face.style, face.status, face.loaded === face.loaded);
        face.loaded.catch(e => say('rejected', e.name));
        try { face.weight = 'nonsense'; } catch (e) { say(e.name, face.weight); }
        const other = new FontFace('Other', 'url(missing.woff)');
        document.fonts.add(other);
        document.fonts.expando = 1;
        say(document.fonts === document.fonts, document.fonts.size, document.fonts.has(other), other.status,
            [...document.fonts].length, document.fonts instanceof EventTarget);
        try { document.fonts.add(1); } catch (e) { say(e.name); }
        try { document.fonts.check('nonsense'); } catch (e) { say(e.name); }
        const event = new FontFaceSetLoadEvent('loadingdone', { fontfaces: [other] });
        say(event.fontfaces[0] === other, event.fontfaces === event.fontfaces, Object.isFrozen(event.fontfaces));
        setTimeout(() => {
            const again = [...document.fonts][0];
            say(again.family, document.fonts.expando);
            document.fonts.ready.then(set => say('ready', set === document.fonts));
        }, 0);
        </script>)") ==
        "Test bold italic error true SyntaxError bold true 1 true unloaded 1 true TypeError SyntaxError "
        "true true true rejected SyntaxError Other 1 ready true");
}

TEST_CASE("reading the fonts' ready promise lays out the text that needs a face, which the promise then waits for") {
    // The face loads only as the text that uses it is laid out, which the read of the promise does before it returns.
    Fonts fonts;
    CHECK(run(R"(<body><script>
        onload = () => setTimeout(() => {
            const before = document.fonts.ready;
            const status = document.fonts.status;
            document.body.insertAdjacentHTML('beforeend', `<style>
                @font-face { font-family: Test; src: url(data:font/woff2;base64,AAAA) }</style>
                <div style="font-family: Test">x</div>`);
            const after = document.fonts.ready;
            log([status, before === after, document.fonts.status].join());
            after.then(set => log([...set].map(face => face.status).join()));
        }, 0);
        </script>)", "https://example.test/", &fonts) == "loaded,false,loading error");
}

TEST_CASE("an element's animation runs on the document's timeline, and settles its promises as it finishes") {
    Fonts fonts;
    CHECK(run(R"(<body><div id=box></div><script>
        const say = (...values) => log(values.map(String).join(' '));
        const a = box.animate([{ opacity: 0, offset: 0 }, { opacity: 1 }], { duration: 100, id: 'fade' });
        const frames = a.effect.getKeyframes();
        say(a instanceof Animation, a.id, frames.length, frames[0].opacity, frames[1].computedOffset,
            a.effect.getTiming().duration, a.timeline === document.timeline, document.getAnimations().length);
        const b = new KeyframeEffect(box, { marginLeft: ['0px', '10px', '20px'], easing: 'ease-in' }, 50);
        say(b.getKeyframes().length, b.getKeyframes()[1].marginLeft, b.getKeyframes()[1].computedOffset,
            b.getKeyframes()[0].easing);
        try { box.animate({ opacity: [0, 1] }, { duration: NaN }); } catch (e) { say(e.name); }
        try { box.animate([{ opacity: 0, offset: 2 }]); } catch (e) { say(e.name); }
        const t = new TransitionEvent('transitionend', { propertyName: 'opacity', elapsedTime: 1.5 });
        say(t instanceof Event, t.propertyName, t.elapsedTime, t.pseudoElement === '');
        a.expando = 'kept';
        a.onfinish = e => say('onfinish', e instanceof AnimationPlaybackEvent, e.currentTime);
        a.finished.then(animation => say('finished', animation === a, animation.playState));
        let running = new Animation(new KeyframeEffect(box, { opacity: [0, 1] }, 1000));
        running.play();
        running.expando = 'running';
        running = null;
        setTimeout(() => {
            say(document.getAnimations().find(x => x.effect.getTiming().duration === 1000).expando);
            a.finish();
        }, 20);
        </script>)", "https://example.test/", &fonts) ==
        "true fade 2 0 1 100 true 1 3 10px 0.5 ease-in TypeError TypeError true opacity 1.5 true "
        "running finished true finished onfinish true 100");
}

TEST_CASE("an event handler that is an object but not a function does nothing, and throws nothing") {
    Fonts fonts;
    CHECK(run(R"(<body><div id=d></div><script>
        window.onerror = () => log('error');
        d.onclick = { handleEvent() { log('called'); } };
        d.click();
        log('done');
        </script>)", "https://example.test/", &fonts) == "done");
}

TEST_CASE("an animation whose play is pending while it is finished becomes ready in the next frame") {
    Fonts fonts;
    CHECK(run(R"(<body><div id=box></div><script>
        const a = box.animate({ opacity: [0, 1] }, 1000);
        a.currentTime = 1500;
        log(a.pending + ' ' + a.playState);
        a.ready.then(() => log('ready ' + a.pending + ' ' + a.playState));
        </script>)", "https://example.test/", &fonts) == "true finished ready false finished");
}

TEST_CASE("an animation whose effect a script removed while its play was pending still becomes ready") {
    // It is finished at once, and stays pending until a frame renders it.
    Fonts fonts;
    CHECK(run(R"(<div id=d></div><script>
        const say = (...values) => log(values.map(String).join(' '));
        const animation = d.animate({marginLeft: ['0px', '100px']}, 100000);
        animation.effect = null;
        say(animation.playState, animation.pending);
        animation.ready.then(() => say(animation.playState, animation.pending));
        </script>)", "https://example.test/", &fonts) == "finished true finished false");
}

TEST_CASE("keyframes at timeline offsets merge by selector, report after the implicit keyframes, and resolve on a view") {
    // The subject is 50px tall at 200px in a scroller 100px tall, so its cover range is [100, 250]: cover 0% and entry
    // 0% are at 0, entry 100% at 1/3 and exit 0% at 2/3. The second entry 0% merges into the first, whose value it
    // overrides, in the place of the second, after cover 0%. The second 50% overrides the first's margin-left.
    Fonts fonts;
    CHECK(run(R"(<style>
        #s { overflow: hidden; width: 100px; height: 100px; }
        #s > div { height: 200px; }
        #s > #t { height: 50px; view-timeline: --v; animation: a linear both; animation-timeline: --v; }
        @keyframes a {
            entry 0% { opacity: 0 }
            entry 100% { opacity: 0.5 }
            exit 0% { opacity: 0.5 }
            cover 0% { opacity: 0.1 }
            entry 0% { opacity: 0.25 }
            50% { margin-left: 10px }
            50% { margin-left: 20px }
        }
        </style><div id=s><div></div><div id=t></div><div></div></div><script>
        const say = (...values) => log(values.map(String).join(' '));
        const rounded = x => x === null ? 'null' : Math.round(x * 1000) / 1000;
        const show = f => (typeof f.offset === 'object' && f.offset ? f.offset.rangeName + '-' + f.offset.offset : f.offset) +
            '@' + rounded(f.computedOffset) + ':' + Object.keys(f).filter(k => !['offset', 'computedOffset', 'easing',
            'composite'].includes(k)).map(k => k + '=' + f[k]).join(',') + ':' + f.composite;
        requestAnimationFrame(() => requestAnimationFrame(() => {
            say(t.getAnimations()[0].effect.getKeyframes().map(show).join(' '));
            s.scrollTop = 125;
            requestAnimationFrame(() => say(getComputedStyle(t).opacity, getComputedStyle(t).marginLeft));
        }));
        </script>)", "https://example.test/", &fonts) ==
        "0@0:marginLeft=0px:replace 0.5@0.5:marginLeft=20px:auto 1@1:opacity=1,marginLeft=0px:replace "
        "cover-0%@0:opacity=0.1:auto entry-0%@0:opacity=0.25:auto entry-100%@0.333:opacity=0.5:auto "
        "exit-0%@0.667:opacity=0.5:auto 0.375 6.666667px");
}

TEST_CASE("a script's timeline offsets are text or TimelineRangeOffsets, resolved as the timeline and range change") {
    // Without a progress-based timeline the timeline offsets have no computed offset. On the view of a subject 50px
    // tall at 200px in a scroller 100px tall, cover is [100, 250], contain [150, 200] and exit [200, 250].
    Fonts fonts;
    CHECK(run(R"(<style>
        #s { overflow: hidden; width: 100px; height: 100px; }
        #s > div { height: 200px; }
        #s > #t { height: 50px; }
        </style><div id=s><div></div><div id=t></div><div></div></div><script>
        const say = (...values) => log(values.map(String).join(' '));
        const offsets = a => a.effect.getKeyframes().map(f =>
            f.computedOffset === null ? 'null' : Math.round(f.computedOffset * 1000) / 1000).join(',');
        const a = t.animate([
            { offset: 'cover 0%', opacity: 0 },
            { offset: { rangeName: 'contain', offset: CSS.percent(100) }, opacity: 0.5 },
            { offset: CSS.percent(50), opacity: 0.2 },
            { offset: { rangeName: 'exit' }, opacity: 1 },
        ], { duration: 1000, fill: 'both' });
        const k = a.effect.getKeyframes();
        say(k[0].offset.rangeName, k[0].offset.offset, k[1].offset.offset.unit, k[2].offset, k[3].offset.offset,
            offsets(a));
        for (const bad of ['cover', { offset: CSS.percent(10) }, 'nowhere 10%', 'cover 10px']) {
            try { t.animate([{ offset: bad, opacity: 0 }]); say('accepted'); } catch (e) { say(e.name); }
        }
        a.timeline = new ViewTimeline({ subject: t });
        requestAnimationFrame(() => requestAnimationFrame(() => {
            say(offsets(a));
            a.rangeStart = 'contain 0%';
            say(offsets(a));
            s.scrollTop = 150;
            requestAnimationFrame(() => say(getComputedStyle(t).opacity));
        }));
        </script>)", "https://example.test/", &fonts) ==
        "cover 0% percent 0.5 0% null,null,0.5,null TypeError TypeError TypeError TypeError 0,0.667,0.5,0.667 "
        "-0.5,0.5,0.5,0.5 0.25");
}

TEST_CASE("an animation finds its named timeline again as an element stops and starts declaring the name") {
    Fonts fonts;
    CHECK(run(R"(<style>
        @keyframes a { from { opacity: 0 } to { opacity: 1 } }
        #s { overflow: hidden; width: 100px; height: 100px; timeline-scope: --n; }
        #s > div { height: 100px; }
        .named { view-timeline: --n; }
        #t { animation: a linear; animation-timeline: --n; }
        </style><div id=s><div id=first class=named></div><div id=second></div><div id=t></div></div><script>
        const say = (...values) => log(values.map(String).join(' '));
        const subject = () => { const timeline = t.getAnimations()[0].timeline; return timeline ? timeline.subject.id : 'null'; };
        requestAnimationFrame(() => {
            say(subject());
            first.className = '';
            requestAnimationFrame(() => {
                say(subject());
                second.className = 'named';
                requestAnimationFrame(() => say(subject()));
            });
        });
        </script>)", "https://example.test/", &fonts) == "first null second");
}

TEST_CASE("a script reads a pause of animation-play-state that its style has yet to apply") {
    Fonts fonts;
    CHECK(run(R"(<style>
        @keyframes a { from { opacity: 0 } to { opacity: 1 } }
        #t { animation: a 10s linear; }
        </style><div id=t></div><script>
        const say = (...values) => log(values.map(String).join(' '));
        const animation = t.getAnimations()[0];
        animation.ready.then(() => {
            say(animation.playState, animation.pending);
            t.style.animationPlayState = 'paused';
            say(animation.playState, animation.pending);
        });
        </script>)", "https://example.test/", &fonts) == "running false paused true");
}

TEST_CASE("an animation is ready once a frame renders it, so a frame that a script asks for then shows a scroll") {
    // The animations, one that a script plays before the first frame and one on a view timeline that the frame's style
    // makes, become ready after the frame renders them. The scroll that the ready promise's reaction makes shows in the
    // next frame, which the reaction asks for.
    Fonts fonts;
    CHECK(run(R"(<style>
        @keyframes a { from { z-index: 0 } to { z-index: 100 } }
        #s { overflow: auto; width: 100px; height: 100px; }
        .space { height: 150px; }
        #t { height: 50px; z-index: -1; position: relative; animation: a 1s linear; animation-timeline: view(); }
        </style><div id=s><div class=space></div><div id=t></div><div class=space></div></div><script>
        const say = (...values) => log(values.map(String).join(' '));
        const scripted = document.body.animate({opacity: [0, 1]}, 1000);
        const animation = t.getAnimations()[0];
        let frames = 0;
        const count = () => { if (++frames < 3) requestAnimationFrame(count); };
        requestAnimationFrame(count);
        scripted.ready.then(() => say(frames));
        animation.ready.then(() => {
            say(frames, getComputedStyle(t).zIndex);
            s.scrollTop = 125;
            requestAnimationFrame(() => say(getComputedStyle(t).zIndex));
        });
        </script>)", "https://example.test/", &fonts) == "1 1 -1 50");
}

TEST_CASE("a timeline that a script made during a frame takes the frame's scroll, though a read sampled it first") {
    // The timeline is made, and read, in a frame's callback, before the scroll: the frame's layout gives it its time,
    // which the animation that plays on it is ready at.
    Fonts fonts;
    CHECK(run(R"(<style>
        #s { overflow: auto; width: 100px; height: 100px; }
        #s > div { height: 1100px; }
        </style><div id=s><div></div></div><div id=t></div><script>
        const say = (...values) => log(values.map(String).join(' '));
        requestAnimationFrame(() => {
            const timeline = new ScrollTimeline({source: s});
            const animation = new Animation(new KeyframeEffect(t, {opacity: [0, 1]}, 1000), timeline);
            say(timeline.currentTime);
            s.scrollTop = 200;
            animation.play();
            animation.ready.then(() => say(timeline.currentTime, animation.currentTime));
        });
        </script>)", "https://example.test/", &fonts) == "0% 20% 20%");
}

TEST_CASE("an animation that a frame's callback plays on a sampled scroll timeline is ready at its attachment range") {
    // The frame that the play comes in has sampled the timeline, and nothing samples it again: the frame's render makes
    // the animation ready, with its start time at the start of its attachment range.
    Fonts fonts;
    CHECK(run(R"(<style>
        #s { overflow: auto; width: 100px; height: 100px; }
        #s > div { height: 1100px; }
        </style><div id=s><div></div></div><div id=t></div><script>
        const say = (...values) => log(values.map(String).join(' '));
        const timeline = new ScrollTimeline({source: s});
        const animation = new Animation(new KeyframeEffect(t, {opacity: [0, 1]}, 1000), timeline);
        s.scrollTop = 200;
        requestAnimationFrame(() => requestAnimationFrame(() => {
            animation.play();
            animation.ready.then(() => say(animation.playState, animation.startTime, animation.currentTime));
        }));
        </script>)", "https://example.test/", &fonts) == "running 0% 20%");
}

TEST_CASE("a CSS animation that a script canceled stays idle as its animation-play-state changes") {
    Fonts fonts;
    CHECK(run(R"(<style>
        @keyframes a { from { opacity: 0 } to { opacity: 1 } }
        #t { animation: a 10s linear; }
        </style><div id=t></div><script>
        const say = (...values) => log(values.map(String).join(' '));
        const animation = t.getAnimations()[0];
        animation.cancel();
        t.style.animationPlayState = 'paused';
        say(animation.playState);
        t.style.animationPlayState = 'running';
        say(animation.playState);
        </script>)", "https://example.test/", &fonts) == "idle idle");
}

TEST_CASE("getKeyframes reads the keyframes that a pending change to a @keyframes rule gives") {
    Fonts fonts;
    CHECK(run(R"(<style>
        @keyframes a { from { left: 0px } to { left: 100px } }
        #t { animation: a 10s; }
        </style><div id=t></div><script>
        const say = (...values) => log(values.map(String).join(' '));
        const rule = document.styleSheets[0].cssRules[0];
        const animation = t.getAnimations()[0];
        animation.effect.getKeyframes();
        rule.deleteRule(1);
        rule.appendRule('to { left: 300px }');
        const frames = animation.effect.getKeyframes();
        say(frames.length, frames[frames.length - 1].left);
        </script>)", "https://example.test/", &fonts) == "2 300px");
}

TEST_CASE("getKeyframes gives the longhands of a shorthand that a keyframe substitutes in the implicit keyframes") {
    Fonts fonts;
    CHECK(run(R"(<style>
        @keyframes a { to { margin: var(--m); } }
        #t { animation: a 10s; margin-top: 2px; --m: 8px; }
        </style><div id=t></div><script>
        const say = (...values) => log(values.map(String).join(' '));
        const frames = t.getAnimations()[0].effect.getKeyframes();
        say(frames.length, frames[0].marginTop, frames[0].marginLeft, frames[0].margin);
        </script>)", "https://example.test/", &fonts) == "2 2px 0px undefined");
}

TEST_CASE("a paused animation on a view timeline shows the attachment range that a resize of its subject moved") {
    Fonts fonts;
    CHECK(run(R"(<style>
        #s { width: 100px; height: 100px; overflow: auto; }
        #s > div { height: 200px; }
        #s > #t { height: 50px; }
        </style><div id=s><div></div><div id=t></div><div></div></div><script>
        const say = (...values) => log(values.map(String).join(' '));
        const timeline = new ViewTimeline({subject: t});
        const animation = t.animate({opacity: [0, 1]},
            {timeline, rangeStart: 'contain 0%', rangeEnd: 'contain 100%', fill: 'both'});
        animation.pause();
        animation.currentTime = CSS.percent(20);
        let frames = 0;
        const step = () => {
            if (++frames == 2) {
                say(Number(getComputedStyle(t).opacity).toFixed(2));
                t.style.height = '20px';
            }
            if (frames == 4)
                say(Number(getComputedStyle(t).opacity).toFixed(2));
            else
                requestAnimationFrame(step);
        };
        requestAnimationFrame(step);
        </script>)", "https://example.test/", &fonts) == "0.60 0.30");
}

TEST_CASE("a paused animation on a view timeline shows the attachment range that a layout outside a frame moved") {
    Fonts fonts;
    CHECK(run(R"(<style>
        #s { width: 100px; height: 100px; overflow: auto; }
        #s > div { height: 200px; }
        #s > #t { height: 50px; }
        </style><div id=s><div></div><div id=t></div><div></div></div><script>
        const say = (...values) => log(values.map(String).join(' '));
        const timeline = new ViewTimeline({subject: t});
        const animation = t.animate({opacity: [0, 1]},
            {timeline, rangeStart: 'contain 0%', rangeEnd: 'contain 100%', fill: 'both'});
        animation.pause();
        animation.currentTime = CSS.percent(20);
        requestAnimationFrame(() => requestAnimationFrame(() => {
            say(Number(getComputedStyle(t).opacity).toFixed(2));
            setTimeout(() => {
                t.style.height = '20px';
                t.offsetHeight;
                requestAnimationFrame(() => requestAnimationFrame(() =>
                    say(Number(getComputedStyle(t).opacity).toFixed(2))));
            });
        }));
        </script>)", "https://example.test/", &fonts) == "0.60 0.30");
}

TEST_CASE("a CSS animation keeps the timeline that a script set as names resolve again") {
    Fonts fonts;
    CHECK(run(R"(<style>
        @keyframes a { from { opacity: 0 } to { opacity: 1 } }
        #s { width: 100px; height: 100px; overflow: auto; scroll-timeline-name: --foo; }
        #s > div { height: 200px; }
        #t { animation: a 10s linear; animation-timeline: --foo; }
        </style><div id=s><div id=t></div></div><div id=u></div><script>
        const say = (...values) => log(values.map(String).join(' '));
        const animation = t.getAnimations()[0];
        say(animation.timeline instanceof ScrollTimeline);
        animation.timeline = document.timeline;
        u.style.scrollTimelineName = '--bar';
        getComputedStyle(t).opacity;
        requestAnimationFrame(() => say(animation.timeline === document.timeline));
        </script>)", "https://example.test/", &fonts) == "true true");
}

TEST_CASE("an animation that moves its pending play to another document's timeline is ready at that document's frame") {
    Fonts fonts;
    CHECK(run(R"(<div id=t></div><script>
        const say = (...values) => log(values.map(String).join(' '));
        let frames = 0;
        const step = () => {
            if (++frames < 6)
                return requestAnimationFrame(step);
            const frame = document.createElement('iframe');
            frame.srcdoc = 'x';
            frame.onload = () => frame.contentWindow.requestAnimationFrame(() => {
                const animation = t.animate({opacity: [0, 1]}, 100000);
                animation.timeline = frame.contentDocument.timeline;
                frame.contentWindow.requestAnimationFrame(() =>
                    frame.contentWindow.requestAnimationFrame(() => say(animation.pending)));
            });
            document.body.append(frame);
        };
        requestAnimationFrame(step);
        </script>)", "https://example.test/", &fonts) == "false");
}

TEST_CASE("a timeline-scope finds the last of nested timelines that declare its name") {
    Fonts fonts;
    CHECK(run(R"(<style>
        @keyframes a { from { opacity: 0 } to { opacity: 1 } }
        #scope { timeline-scope: --foo; }
        #outer, #inner { overflow: auto; scroll-timeline-name: --foo; }
        #outer { height: 100px; }
        #inner { height: 50px; }
        .tall { height: 500px; }
        #t { animation: a 1s linear; animation-timeline: --foo; }
        </style><div id=scope><div id=outer><div id=inner><div class=tall></div></div><div class=tall></div></div>
        <div id=t></div></div><script>
        const say = (...values) => log(values.map(String).join(' '));
        getComputedStyle(t).opacity;
        say(t.getAnimations()[0].timeline.source.id);
        </script>)", "https://example.test/", &fonts) == "inner");
}

TEST_CASE("a paused CSS animation starts once a frame makes it ready") {
    Fonts fonts;
    CHECK(run(R"(<style>
        @keyframes a { from { opacity: 0 } to { opacity: 1 } }
        #t { animation: a 10s paused; }
        </style><div id=t></div><script>
        const say = (...values) => log(values.map(String).join(' '));
        t.addEventListener('animationstart', event => say(event.type, event.elapsedTime));
        </script>)", "https://example.test/", &fonts) == "animationstart 0");
}

TEST_CASE("a CSS animation keeps the effect that a script gave it as its style changes") {
    Fonts fonts;
    CHECK(run(R"(<style>
        @keyframes a { from { opacity: 0 } to { opacity: 1 } }
        @keyframes b { from { opacity: 1 } to { opacity: 0 } }
        #t { animation: a 10s linear; }
        </style><div id=t></div><script>
        const say = (...values) => log(values.map(String).join(' '));
        const animation = t.getAnimations()[0];
        animation.effect = new KeyframeEffect(t, {left: ['0px', '100px']}, 2000);
        t.style.animationDuration = '20s';
        t.style.animationTimingFunction = 'ease-in';
        getComputedStyle(t).opacity;
        const frames = animation.effect.getKeyframes();
        say(animation.effect.getTiming().duration, frames.length, frames[0].left, frames[0].easing);
        </script>)", "https://example.test/", &fonts) == "2000 2 0px linear");
}

TEST_CASE("a play that waits on an inactive scroll timeline is ready once a frame finds the timeline active") {
    Fonts fonts;
    CHECK(run(R"(<style>
        #s { width: 100px; height: 100px; }
        #s > div { height: 1100px; }
        </style><div id=s><div></div></div><div id=t></div><script>
        const say = (...values) => log(values.map(String).join(' '));
        const timeline = new ScrollTimeline({source: s});
        const animation = new Animation(new KeyframeEffect(t, {opacity: [0, 1]}, 1000), timeline);
        animation.play();
        animation.ready.then(() => say('ready', animation.currentTime));
        requestAnimationFrame(() => requestAnimationFrame(() => {
            say(animation.pending, timeline.currentTime);
            s.style.overflow = 'auto';
        }));
        </script>)", "https://example.test/", &fonts) == "true null ready 0%");
}

TEST_CASE("an event handler that is an object but not a function does nothing") {
    CHECK(run(R"(<body><script>
        const say = (...values) => log(values.map(String).join(' '));
        window.onerror = message => say('error', message);
        document.body.onclick = Promise.resolve();
        say(typeof document.body.onclick);
        document.body.click();
        document.body.onclick = () => say('called');
        document.body.click();
        </script>)") == "object called");
}

TEST_CASE("a pseudo-element that its presentation holds across its element's removal counts toward the element") {
    // The presentation holds a pseudo-element whose box waits on queued operations as its element leaves, and lets it
    // go after: the hold counts toward the element, which the removal disconnects in between.
    Fonts fonts;
    CHECK(run(R"(<style>.on::before { content: 'x' } .on::after { content: 'y' }</style>
        <body><div id=box><span>a</span></div><script>
        const box = document.getElementById('box');
        requestAnimationFrame(() => {
            box.className = 'on';
            getComputedStyle(box).color;
            box.remove();
            setTimeout(() => {
                document.body.append(box);
                requestAnimationFrame(() => { box.remove(); log('done'); });
            }, 10);
        });
        </script>)", "https://example.test/", &fonts) == "done");
}

TEST_CASE("a move between an inert document's tree and its templates' contents connects and disconnects") {
    // An inert document holds its templates' contents itself, so such a move stays in one document and one tree.
    CHECK(run(R"(<script>
        const say = (...values) => log(values.map(String).join(' '));
        const inert = document.createElement('template').content.ownerDocument;
        inert.appendChild(inert.createElement('div'));
        const host = inert.createElement('div');
        inert.documentElement.appendChild(host);
        const shadow = host.attachShadow({mode: 'open'});
        const p = inert.createElement('p');
        p.id = 'a';
        shadow.appendChild(p);
        p.appendChild(inert.createElement('b'));
        const template = inert.createElement('template');
        inert.documentElement.appendChild(template);
        template.content.appendChild(shadow);
        say(shadow.getElementById('a'), p.isConnected);
        inert.documentElement.appendChild(template.content);
        say(inert.getElementById('a') === p, p.isConnected);
        p.remove();
        say(inert.getElementById('a'));
        setTimeout(() => say(p.firstChild.localName), 10);
        </script>)") == "null false true true null b");
}

TEST_CASE("a frame discarded as its DOMContentLoaded listener runs fires no load") {
    CHECK(run(R"(<iframe srcdoc="<script>
            addEventListener('DOMContentLoaded', () => { parent.log('loaded'); parent.document.querySelector('iframe').remove(); });
            addEventListener('load', () => parent.log('load'));
        </script>"></iframe><script>
        setTimeout(() => log('done'), 50);
        </script>)") == "loaded done");
}

TEST_CASE("markup in an XML document keeps its namespaces, prefixes and undeclarations") {
    CHECK(run(R"(<script>
        const say = (...values) => log(values.map(String).join(' '));
        const doc = new DOMParser().parseFromString(
            '<html xmlns="http://www.w3.org/1999/xhtml" xmlns:x="urn:x"><body/></html>', 'application/xhtml+xml');
        doc.documentElement.insertAdjacentHTML('beforeend', '<x:y/>');
        say(doc.documentElement.lastChild.namespaceURI, doc.documentElement.lastChild.parentNode === doc.documentElement);
        const body = doc.querySelector('body');
        body.setAttributeNS('http://www.w3.org/2000/xmlns/', 'xmlns:x', '');
        body.innerHTML = 'text';
        say(body.textContent);
        const div = document.createElement('div');
        const foo = document.createElementNS('urn:a', 'p:foo');
        foo.setAttributeNS('urn:a', 'p:q', '1');
        div.appendChild(foo);
        say(div.innerHTML);
        </script>)") == "urn:x true text <p:foo p:q=\"1\"></p:foo>");
}

TEST_CASE("the registry holds the highlights that it names, and a highlight keeps its ranges") {
    CHECK(run(R"(<body><p id=p>text</p><script>
        const say = (...values) => log(values.map(String).join(' '));
        const range = new Range();
        range.selectNodeContents(p);
        range.expando = 'range';
        const fixed = new StaticRange({ startContainer: p, startOffset: 0, endContainer: p, endOffset: 1 });
        const highlight = new Highlight(range, fixed);
        highlight.priority = 2.7;
        highlight.type = 'nonsense';
        say(highlight.size, highlight.has(range), highlight.priority, highlight.type, [...highlight][1] === fixed);
        try { new Highlight(p); } catch (e) { say(e.name); }
        CSS.highlights.set('mark', highlight).set('other', new Highlight());
        highlight.expando = 'highlight';
        say(CSS.highlights.size, [...CSS.highlights.keys()].join(), CSS.highlights.get('mark') === highlight);
        CSS.highlights.delete('other');
        CSS.registerProperty({ name: '--size', syntax: '<length>', inherits: false, initialValue: '1px' });
        try { CSS.registerProperty({ name: '--size', syntax: '<length>', inherits: false, initialValue: '1px' }); }
        catch (e) { say(e.name); }
        try { CSS.registerProperty({ name: '--x' }); } catch (e) { say(e.name); }
        setTimeout(() => {
            const kept = CSS.highlights.get('mark');
            say(CSS.highlights.size, kept.expando, [...kept][0].expando);
        }, 0);
        </script>)") ==
        "2 true 2 highlight true TypeError 2 mark,other true InvalidModificationError TypeError 1 highlight range");
}

TEST_CASE("the console formats its messages, and groups, counts and asserts") {
    CHECK(run(R"(<script>
        console.log('%s is %d%% %f', 'x', '42.5px', '1.5', 'extra', Symbol('s'));
        console.group('outer');
        console.warn('inner');
        console.groupEnd();
        console.count(); console.count(); console.countReset('none');
        console.assert(1 === 2, 'nope', 3);
        console.assert(true, 'quiet');
        console.error({ toString() { throw new Error(); } });
        log(Object.prototype.toString.call(console) + ' ' + typeof console.log);
        </script>)") ==
        "log:x is 42%% 1.5 extra Symbol(s) log:outer warn>:inner info:default: 1 info:default: 2 "
        "warn:none: no count to reset error:Assertion failed: nope 3 error:[object] [object console] function");
}

TEST_CASE("structuredClone copies a value, btoa and atob convert base64, and reportError reports") {
    CHECK(run(R"(<script>
        const say = (...values) => log(values.map(String).join(' '));
        const original = { list: [1, 2], when: new Date(3) };
        original.list.push(original);
        const copy = structuredClone(original);
        say(copy !== original, copy.list[2] === copy, copy.when.getTime());
        try { structuredClone(() => {}); } catch (e) { say(e.name, e instanceof DOMException); }
        const buffer = new ArrayBuffer(4);
        const moved = structuredClone(buffer, { transfer: [buffer] });
        say(moved.byteLength, buffer.byteLength);
        say(btoa('hi\xff'), atob(' aGk= '), atob('/w==').charCodeAt(0));
        try { btoa('Ā'); } catch (e) { say(e.name); }
        try { atob('a'); } catch (e) { say(e.name); }
        window.onerror = message => { say('onerror', message); return true; };
        reportError(new TypeError('reported'));
        </script>)") ==
        "true true 3 DataCloneError true 4 0 aGn/ hi 255 InvalidCharacterError InvalidCharacterError "
        "onerror TypeError: reported");
}

TEST_CASE("messages pass between ports and windows, with the ports that they transfer, which live by their pairs") {
    CHECK(run(R"(<script>
        const say = (...values) => log(values.map(String).join(' '));
        // A port that script does not reach keeps its listener while script can send to it from its peer, across the
        // collections before each task.
        {
            const channel = new MessageChannel();
            channel.port1.onmessage = e => {
                say('port1', e.data.text, e.ports.length, e.data.port === e.ports[0], e.ports === e.ports);
                e.ports[0].postMessage('back');
            };
            window.sender = channel.port2;
        }
        setTimeout(() => {
            const inner = new MessageChannel();
            inner.port1.onmessage = e => say('inner', e.data);
            sender.postMessage({text: 'hi', port: inner.port2}, [inner.port2]);
            try { sender.postMessage(1, [sender]); } catch (e) { say(e.name); }
        }, 0);
        window.onmessage = e => say('window', e.data, e.source === window, e.ports.length);
        postMessage('self', '*');
        try { postMessage(1, 'not a url'); } catch (e) { say(e.name); }
        // structuredClone moves a port, which cannot move again.
        const channel = new MessageChannel();
        const moved = structuredClone(channel.port1, {transfer: [channel.port1]});
        say(moved !== channel.port1, moved instanceof MessagePort);
        try { structuredClone(channel.port1, {transfer: [channel.port1]}); } catch (e) { say(e.name); }
        const event = new MessageEvent('message', {data: 5, origin: 'o', ports: [moved], source: window});
        say(event.data, event.origin, event.ports.length, Object.isFrozen(event.ports), event.source === window);
        </script>)") ==
        "SyntaxError true true DataCloneError 5 o 1 true true window self true 0 DataCloneError "
        "port1 hi 1 true true inner back");
}

TEST_CASE("requests and readers that script lets go of deliver their events, and blobs are what they hold") {
    CHECK(run(R"(<script>
        const say = (...values) => log(values.map(String).join(' '));
        // Neither the request nor the reader is reachable after this script, through the collections before each task.
        {
            const request = new XMLHttpRequest();
            request.onload = () => say('request', request.status, request.responseText, request.readyState);
            request.open('GET', 'data:text/plain,hello');
            request.send();
            const reader = new FileReader();
            reader.onload = () => say('reader', reader.result);
            reader.readAsText(new Blob(['a', new Uint8Array([98]), new Blob(['c'])], {type: 'Text/Plain'}));
        }
        const blob = new Blob(['xyz'], {type: 'Text/Plain'});
        const file = new File(['12'], 'n.txt', {lastModified: 5});
        say(blob.size, blob.type, blob.slice(1, -0.5).size, file.name, file.lastModified, file instanceof Blob);
        const copy = structuredClone(file);
        say(copy !== file, copy.name, copy.size, copy instanceof File);
        try { new XMLHttpRequest().open('GET', 'http://[bad'); } catch (e) { say(e.name); }
        </script>)") ==
        "3 text/plain 0 n.txt 5 true true n.txt 2 true SyntaxError request 200 hello 4 reader abc");
}

TEST_CASE("an event's timeStamp counts from the time origin of its relevant global") {
    // The frame's window comes a while after the page's, so its time origin is later.
    CHECK(run(R"(<body><script>
        const say = (...values) => log(values.map(String).join(' '));
        setTimeout(() => {
            say(new Event('x').timeStamp === performance.now(), performance.now() > 0);
            const frame = document.createElement('iframe');
            document.body.append(frame);
            const w = frame.contentWindow;
            say(new w.Event('x').timeStamp === w.performance.now(), w.performance.now() < performance.now());
        }, 100);
        </script>)") == "true true true true");
}

TEST_CASE("performance marks and measures, with details that it clones, and the obsolete views") {
    CHECK(run(R"(<script>
        const say = (...values) => log(values.map(String).join(' '));
        say(performance instanceof Performance, performance instanceof EventTarget, typeof performance.now());
        say(performance.timeOrigin > 0, performance.toJSON().timeOrigin === performance.timeOrigin);
        const detail = { n: 1 };
        const mark = performance.mark('a', { startTime: 5, detail });
        say(mark instanceof PerformanceMark, mark.entryType, mark.startTime, mark.detail.n, mark.detail !== detail,
            mark.detail === mark.detail);
        performance.mark('b', { startTime: 15 });
        const measure = performance.measure('m', 'a', 'b');
        say(measure instanceof PerformanceMeasure, measure.startTime, measure.duration, measure.detail);
        say(performance.measure('d', { start: 2, duration: 3 }).duration);
        say(performance.getEntriesByType('mark').map(e => e.name).join(), performance.getEntriesByName('m').length,
            performance.getEntriesByType('bogus').length);
        try { performance.measure('x', 'missing'); } catch (e) { say(e.name); }
        try { performance.mark('x', { detail: () => {} }); } catch (e) { say(e.name); }
        performance.clearMarks('a');
        say(performance.getEntriesByType('mark').length, JSON.stringify(mark.toJSON()));
        say(new PerformanceMark('c', { startTime: 1 }).startTime, performance.getEntriesByName('c').length);
        say(performance.timing === performance.timing, performance.timing.navigationStart > 0,
            performance.navigation.type, PerformanceNavigation.TYPE_RELOAD);
        say(PerformanceObserver.supportedEntryTypes.join(), Object.isFrozen(PerformanceObserver.supportedEntryTypes),
            PerformanceObserver.supportedEntryTypes === PerformanceObserver.supportedEntryTypes);
        performance = 1;
        say(performance);
        </script>)") ==
        "true true number true true true mark 5 1 true true true 5 10 null 3 a,b 1 0 SyntaxError DataCloneError "
        "1 {\"name\":\"a\",\"entryType\":\"mark\",\"startTime\":5,\"duration\":0} 1 0 true true 0 1 "
        "mark,measure,navigation,resource true true 1");
}

TEST_CASE("a performance observer sees the entries of its types after it observes, while script drops it") {
    CHECK(run(R"(<script>
        const say = (...values) => log(values.map(String).join(' '));
        new PerformanceObserver((list, observer) => {
            say('seen', list.getEntries().map(e => e.name).join(), observer instanceof PerformanceObserver,
                list instanceof PerformanceObserverEntryList, list.getEntriesByType('mark').length);
            observer.disconnect();
        }).observe({ type: 'mark' });
        const observer = new PerformanceObserver(() => {});
        try { observer.observe({}); } catch (e) { say(e.name); }
        observer.observe({ entryTypes: ['measure'] });
        try { observer.observe({ type: 'mark' }); } catch (e) { say(e.name); }
        performance.measure('m');
        say(observer.takeRecords().length, observer.takeRecords().length);
        performance.mark('a');
        performance.mark('b');
        </script>)") ==
        "TypeError InvalidModificationError 1 0 seen a,b true true 2");
}

TEST_CASE("location, history, navigator, screen and crypto are views of the window, the same object each time") {
    CHECK(run(R"(<script>
        const say = (...values) => log(values.map(String).join(' '));
        say(location === window.location, location === document.location, location instanceof Location);
        say(location.href, location.origin, location.protocol, location.host, location.pathname, location.search,
            location.hash, String(location));
        // A document that is still loading replaces its entry for a navigation without activation.
        location.hash = 'next';
        say(location.hash, location.href);
        say(history === window.history, history.length, history.state);
        history.pushState({ n: 1 }, '', '?pushed');
        say(history.state.n, history.state === history.state, location.search, history.length);
        try { history.pushState(() => {}, ''); } catch (e) { say(e.name); }
        say(navigator === window.navigator, navigator.appName, navigator.language, navigator.languages[0],
            Object.isFrozen(navigator.languages), navigator.languages === navigator.languages,
            navigator.userActivation === navigator.userActivation, navigator.userActivation.hasBeenActive);
        say(screen === window.screen, screen.orientation instanceof ScreenOrientation,
            screen.orientation === screen.orientation, typeof screen.width);
        const bytes = crypto.getRandomValues(new Uint32Array(4));
        say(bytes.length, /^[0-9a-f-]{36}$/.test(crypto.randomUUID()), crypto.randomUUID()[14]);
        try { crypto.getRandomValues(new Float32Array(1)); } catch (e) { say(e.name); }
        try { crypto.getRandomValues(new Uint8Array(65537)); } catch (e) { say(e.name, e instanceof DOMException); }
        say(new PopStateEvent('popstate', { state: 5 }).state, new PopStateEvent('popstate').state,
            new HashChangeEvent('hashchange', { oldURL: 'a', newURL: 'b' }).newURL);
        innerWidth = 7;
        say(innerWidth, typeof devicePixelRatio, window.name === '', closed, length, origin);
        </script>)") ==
        "true true true https://example.test/a/b?q=1#h https://example.test https: example.test /a/b ?q=1 #h "
        "https://example.test/a/b?q=1#h #next https://example.test/a/b?q=1#next true 1 null 1 true ?pushed 2 "
        "DataCloneError true Netscape en-US en-US true true true false true true true number 4 true 4 "
        "TypeMismatchError QuotaExceededError true 5 null b 7 number true false 0 https://example.test");
}

TEST_CASE("PageTransitionEvent has a constructor, and BeforeUnloadEvent only createEvent, with a returnValue") {
    CHECK(run(R"(<script>
        const shown = new PageTransitionEvent('pageshow', { persisted: true, bubbles: true });
        const event = document.createEvent('BeforeUnloadEvent');
        event.returnValue = 'leave';
        let constructs = 'yes';
        try { new BeforeUnloadEvent('beforeunload'); } catch (e) { constructs = e.name; }
        console.log(shown.persisted, shown.bubbles, new PageTransitionEvent('pagehide').persisted,
            event instanceof BeforeUnloadEvent, event.returnValue, constructs);
        </script>)") == "log:true true false true leave TypeError");
}

TEST_CASE("a document shows once it has loaded, and pageshow fires at its window with the document as its target") {
    CHECK(run(R"(<script>
        addEventListener('load', () => console.log('load'));
        addEventListener('pageshow', e => console.log(e.type, e.constructor.name, e.persisted, e.target === document,
            e.bubbles, e.cancelable, e.isTrusted));
        </script>)") == "log:load log:pageshow PageTransitionEvent false true true true true");
}

TEST_CASE("a frame that navigates asks its document whether to unload, then hides it and unloads it, and its document "
        "ignores document.open while it unloads") {
    CHECK(run(R"html(<iframe srcdoc="<p>child</p>"></iframe><script>
        onload = () => {
            const frame = document.querySelector('iframe'), child = frame.contentWindow, doc = frame.contentDocument;
            child.onbeforeunload = () => ({ toString() { return 'stay'; } });
            child.addEventListener('beforeunload', e => console.log(e.type, e.returnValue, e.defaultPrevented));
            for (const type of ['pagehide', 'unload']) {
                child.addEventListener(type, e => console.log(type, e.constructor.name, doc.visibilityState,
                    doc.open() === doc, doc.body.textContent));
            }
            doc.addEventListener('visibilitychange', () => console.log('visibilitychange', doc.visibilityState));
            frame.srcdoc = 'next';
            console.log('set');
        };
        </script>)html") ==
        "log:beforeunload stay true log:pagehide PageTransitionEvent visible true child "
        "log:visibilitychange hidden log:unload Event hidden true child log:set");
}

TEST_CASE("the navigator reports its PDF viewer, as the plugins and MIME types that HTML fixes for one") {
    CHECK(run(R"(<script>
        const say = (...values) => log(values.map(String).join(' '));
        say(navigator.pdfViewerEnabled, navigator.javaEnabled(), navigator.plugins === navigator.plugins,
            navigator.mimeTypes === navigator.mimeTypes, navigator.plugins instanceof PluginArray);
        const plugins = navigator.plugins;
        say(plugins.length, Array.from(plugins, (plugin) => plugin.name).join());
        const pdf = plugins[0];
        say(pdf === plugins.item(0), pdf === plugins['PDF Viewer'], pdf === plugins.namedItem('PDF Viewer'),
            plugins.item(5), plugins.namedItem('Flash'), plugins[5]);
        say(pdf instanceof Plugin, pdf.description, pdf.filename, pdf.length, pdf[1].type, pdf['text/pdf'] === pdf[1]);
        // The named properties are not enumerable.
        say(Object.keys(plugins).join(), Object.getOwnPropertyNames(plugins).length, 'WebKit built-in PDF' in plugins);
        const types = navigator.mimeTypes;
        say(types.length, types[0].type, types[1].type, types[0] instanceof MimeType, types[0] === pdf[0],
            types['application/pdf'] === types[0], types.namedItem('image/png'));
        say(types[0].description, types[0].suffixes, types[1].enabledPlugin === pdf);
        say(plugins.refresh(), Object.keys(types).join());
        try { plugins.item(); } catch (e) { say(e.name); }
        </script>)") ==
        "true false true true true 5 PDF Viewer,Chrome PDF Viewer,Chromium PDF Viewer,Microsoft Edge PDF Viewer,"
        "WebKit built-in PDF true true true null null undefined true Portable Document Format "
        "internal-pdf-viewer 2 text/pdf true 0,1,2,3,4 10 true 2 application/pdf text/pdf true true true null "
        "Portable Document Format pdf true undefined 0,1 TypeError");
}

TEST_CASE("a storage's items are its named properties, which script reads, writes, deletes and lists") {
    CHECK(run(R"(<script>
        const say = (...values) => log(values.map(String).join(' '));
        localStorage.clear();
        localStorage.setItem('a', 1);
        localStorage.b = 'two';
        localStorage['0'] = 'zero';
        say(localStorage.length, localStorage.a, localStorage.getItem('b'), localStorage[0], localStorage.missing);
        say(Object.keys(localStorage).sort().join(), 'a' in localStorage, JSON.stringify(localStorage.getItem('x')));
        delete localStorage.a;
        say(localStorage.length, localStorage.a, localStorage.getItem('a'));
        localStorage.key = 'shadowed';
        say(typeof localStorage.key, localStorage.getItem('key'));
        Object.defineProperty(localStorage, 'c', { value: 'defined' });
        say(localStorage.c, Object.getOwnPropertyDescriptor(localStorage, 'c').writable);
        say(sessionStorage !== localStorage, sessionStorage.length, localStorage === window.localStorage);
        const quota = new QuotaExceededError('full', { quota: 1, requested: 2 });
        say(quota.name, quota.quota, quota.requested, quota instanceof DOMException,
            new QuotaExceededError().quota);
        const copy = structuredClone(quota);
        say(copy.name, copy.message, copy.requested, copy instanceof QuotaExceededError,
            structuredClone(new DOMException('m', 'SyntaxError')).code);
        </script>)") ==
        "3 1 two zero undefined 0,a,b true null 2 undefined null function shadowed defined true true 0 true "
        "QuotaExceededError 1 2 true null QuotaExceededError full 2 true 12");
}

TEST_CASE("an idle request runs with a deadline, unless it is canceled") {
    CHECK(run(R"(<script>
        const cancelled = requestIdleCallback(() => log('cancelled'));
        cancelIdleCallback(cancelled);
        requestIdleCallback(deadline => log([deadline instanceof IdleDeadline, typeof deadline.timeRemaining(),
            deadline.didTimeout].join(' ')), { timeout: 1000 });
        </script>)") == "true number false");
}

TEST_CASE("a document's collections, focus, colors and stream, and an element's dataset and attributes") {
    CHECK(run(R"(<body text="red"><form name="f"></form><img id="i"><a name="n" href="#">x</a><p id="p" data-foo-bar="1">
        <input id="t"><script>
        const say = (...values) => log(values.map(String).join(' '));
        say(document.forms === document.forms, document.forms.length, document.forms.f.getAttribute('name'),
            document.images.i.id,
            document.plugins === document.embeds, document.links.length, document.anchors[0].getAttribute('name'),
            document.scripts.length, document.currentScript.tagName);
        say(document.fgColor, document.visibilityState, document.hidden, document.cookie === '', typeof document.hasFocus());
        document.bgColor = null;
        const p = document.getElementById('p');
        say(p.dataset === p.dataset, p.dataset.fooBar, Object.keys(p.dataset).join(), 'fooBar' in p.dataset);
        p.dataset.baz = 2;
        delete p.dataset.fooBar;
        say(p.getAttribute('data-baz'), p.hasAttribute('data-foo-bar'));
        try { p.dataset['a-b'] = 1; } catch (e) { say(e.name); }
        p.title = 'T';
        p.hidden = 'until-found';
        p.contentEditable = 'true';
        say(p.getAttribute('title'), p.hidden, p.isContentEditable, p.dir === '', p.tabIndex, p.draggable);
        try { p.contentEditable = 'maybe'; } catch (e) { say(e.name); }
        // An element that is not rendered is no focusable area.
        const t = document.getElementById('t');
        t.focus();
        say(document.activeElement === document.body, t.tabIndex);
        p.innerText = 'a\nb';
        say(p.innerHTML);
        </script>)") ==
        "true 1 f i true 1 n 1 SCRIPT red visible false true boolean true 1 fooBar true 2 false SyntaxError T "
        "until-found true true -1 false SyntaxError true 0 a<br>b");
}

TEST_CASE("document.write parses what it writes before it returns, and each write follows the one before it") {
    CHECK(run(R"(<body><script>
        document.write('<p>one</p>');
        log(document.querySelectorAll('p').length);
        document.write('<p>two</p>');
        log([...document.querySelectorAll('p')].map(p => p.textContent).join());
        </script><p>three</p><script>log([...document.querySelectorAll('p')].map(p => p.textContent).join())</script>)") ==
        "1 one,two one,two,three");
    // A tag waits for the write that completes it, and the text of an element shows as it comes.
    CHECK(run(R"(<body><script>
        document.write('<i ti');
        log(document.querySelector('i'));
        document.write('tle=x>');
        log(document.querySelector('i').title);
        document.write('</i><textarea>a</b></text');
        log(document.querySelector('textarea').value);
        document.write('area><plaintext>b</plaintext>');
        log(document.querySelector('textarea').value + ',' + document.querySelector('plaintext').textContent);
        </script>)") == "null x a</b> a</b>,b</plaintext>");
    // A script that a write completes runs within it, and what it writes comes before what the outer script writes
    // next.
    CHECK(run(R"(<body><script>
        const script = 'script';
        document.write(`<u>1</u><${script}>document.write('<u>2</u>'); log(document.querySelectorAll('u').length)</${script}><u>3</u>`);
        document.write('<u>4</u>');
        log([...document.querySelectorAll('u')].map(u => u.textContent).join(''));
        </script><u>5</u><script>log([...document.querySelectorAll('u')].map(u => u.textContent).join(''))</script>)") ==
        "2 1234 12345");
}

TEST_CASE("a write from a custom element's reaction within a write waits for the parse to go on") {
    CHECK(run(R"(<body><script>
        customElements.define('a-b', class extends HTMLElement {
            connectedCallback() { document.write('<u>in</u>'); log(document.querySelectorAll('u').length); }
        });
        document.write('<a-b></a-b><s></s>');
        log([...document.body.querySelectorAll('u, s, a-b')].map(e => e.localName).join());
        </script>)") == "0 a-b,s,u");
}

TEST_CASE("a script that writes itself without end stops with an error") {
    String log = run(R"(<body><script>
        let depth = 0;
        const script = 'script';
        const again = () => { ++depth; document.write(`<${script}>again()</${script}>`); };
        try { again(); } catch (e) { log(e.name); }
        </script><script>log(depth > 1)</script>)");
    CAPTURE(log);
    CHECK(prStringContains(log, "true"));
}

TEST_CASE("an element's wrapper is of its interface, which reflects its attributes and builds its tables") {
    CHECK(run(R"(<title>T</title><body text="red"><ol start="3"><li>a</li></ol><a-b></a-b><foo></foo>
        <table id="t"><tr><td colspan="2">c</td></tr></table><q cite="x"></q><script>
        const say = (...values) => log(values.map(String).join(' '));
        const ol = document.querySelector('ol');
        say(document.body instanceof HTMLBodyElement, document.body.text, ol instanceof HTMLOListElement, ol.start,
            ol.reversed, document.querySelector('title').text);
        say(document.querySelector('a-b').constructor.name, document.querySelector('foo') instanceof HTMLUnknownElement,
            document.querySelector('q').cite, Object.prototype.toString.call(ol));
        ol.start = 7;
        document.querySelector('title').text = 'U';
        say(ol.getAttribute('start'), document.title);
        const table = document.getElementById('t');
        const cell = table.rows[0].cells[0];
        say(table.rows === table.rows, table.tBodies.length, cell.colSpan, cell.cellIndex, cell.scope);
        const caption = table.createCaption();
        const row = table.insertRow(-1);
        row.insertCell(0).textContent = 'd';
        say(table.caption === caption, caption instanceof HTMLTableCaptionElement, table.rows.length, row.rowIndex,
            row.cells[0].textContent);
        table.deleteRow(0);
        try { table.deleteRow(9); } catch (e) { say(e.name); }
        try { table.caption = document.body; } catch (e) { say(e.name); }
        try { ol.span = 1; cell.colSpan = 0; } catch (e) { say(e.name); }
        say(table.rows.length, cell.colSpan);
        </script>)") ==
        "true red true 3 false T HTMLElement true https://example.test/a/x [object HTMLOListElement] 7 U "
        "true 1 2 0  true true 2 1 d IndexSizeError TypeError 1 1");
}

TEST_CASE("hyperlinks, dialogs, images, links, scripts, styles, slots and templates have their interfaces") {
    CHECK(run(R"(<a href="/x?y#z" rel="noopener">l</a><dialog></dialog><style>p{}</style>
        <template><b>t</b></template><script>
        const say = (...values) => log(values.map(String).join(' '));
        const a = document.querySelector('a');
        say(a instanceof HTMLAnchorElement, a.href, a.pathname, a.search, a.hash, String(a), a.text,
            a.relList.contains('noopener'), a.relList === a.relList);
        a.protocol = 'http';
        a.search = 'q';
        say(a.href);
        const dialog = document.querySelector('dialog');
        dialog.show();
        say(dialog.open, dialog.hasAttribute('open'));
        dialog.close('done');
        say(dialog.open, dialog.returnValue);
        const image = new Image(3, 4);
        // An image that is not rendered is as wide and as high as its natural size.
        say(image instanceof HTMLImageElement, image.getAttribute('width'), image.height, image.crossOrigin, image.loading,
            image.complete, Image.prototype === HTMLImageElement.prototype);
        image.crossOrigin = 'USE-CREDENTIALS';
        const decoding = image.decode();
        decoding.catch(() => {});
        say(image.crossOrigin, typeof decoding.then);
        const style = document.querySelector('style');
        say(style.sheet instanceof CSSStyleSheet, document.body.sheet, style.blocking.length);
        const script = document.currentScript;
        say(script instanceof HTMLScriptElement, script.async, HTMLScriptElement.supports('module'),
            HTMLScriptElement.supports('nonsense'));
        const template = document.querySelector('template');
        template.setAttribute('shadowrootmode', 'CLOSED');
        say(template.content instanceof DocumentFragment, template.content.firstChild.tagName,
            template.shadowRootMode, template.shadowRootSlotAssignment);
        </script>)") ==
        "true https://example.test/x?y#z /x ?y #z https://example.test/x?y#z l true true http://example.test/x?q#z "
        "true true false done true 3 0 null eager true true use-credentials function true undefined 0 "
        "true false true false true B closed named");
}

TEST_CASE("forms, their controls, their collections, FormData and the events of forms have their interfaces") {
    CHECK(run(R"(<form id="f" action="/go"><input name="a" value="1"><input type="radio" name="r" value="x">
        <input type="radio" name="r" value="y" checked><textarea name="t">hi</textarea>
        <select name="s"><option>one<option value="2" selected>two</select><button>b</button>
        <label for="n">L</label><input id="n" type="number" value="5"></form><script>
        const say = (...values) => log(values.map(String).join(' '));
        const form = document.forms.f;
        say(form instanceof HTMLFormElement, form.length, form[0] === form.elements[0], form.a.value, form.action,
            form.method, form.elements === form.elements, form.elements instanceof HTMLFormControlsCollection);
        const radios = form.elements.namedItem('r');
        say(radios instanceof RadioNodeList, radios.length, radios.value, form.r === radios);
        radios.value = 'x';
        say(radios.value, Object.keys(form).includes('a'), document.getElementsByName('r').length);
        const area = form.t;
        area.setSelectionRange(0, 1, 'backward');
        say(area.selectionStart, area.selectionEnd, area.selectionDirection, area.textLength, area.type);
        area.setRangeText('yo', 0, 2, 'end');
        say(area.value, area.selectionStart);
        const select = form.s;
        say(select instanceof HTMLSelectElement, select.length, select.value, select.selectedIndex, select[1].text,
            select.options instanceof HTMLOptionsCollection, select.options === select.options);
        select.options.add(new Option('three', '3', false, true));
        say(select.length, select.value, select.options[2].index, select.selectedOptions.length);
        select[0] = null;
        say(select.length, select[0].value);
        const number = document.getElementById('n');
        number.stepUp(2);
        say(number.value, number.valueAsNumber, number.labels.length, number.labels[0].control === number);
        const data = new FormData(form);
        say(data.get('a'), data.getAll('r').join(), data.has('t'), [...data.keys()].length);
        data.append('z', 'q');
        say(data.get('z'), new FormDataEvent('formdata', {formData: data}).formData === data);
        const submit = new SubmitEvent('submit', {submitter: form.querySelector('button')});
        say(submit.submitter.tagName, new ToggleEvent('toggle', {newState: 'open'}).newState,
            new CommandEvent('command', {command: 'show-modal'}).command);
        </script>)") ==
        "true 7 true 1 https://example.test/go get true true true 2 y false x false 2 0 1 backward 2 textarea yo 2 "
        "true 2 2 1 two true true 3 3 2 1 2 2 7 7 1 true 1 x true 4 q true BUTTON open show-modal");
}

TEST_CASE("the selection keeps the range that it made, and is the same object while script stores on it") {
    CHECK(run(R"(<body><p>a</p><script>
        getSelection().collapse(document.body, 1);
        getSelection().tag = 'kept';
        log(document.getSelection() === getSelection() && getSelection() instanceof Selection);
        log(new Document().getSelection());
        setTimeout(() => {
            const selection = getSelection();
            const range = selection.getRangeAt(0);
            log(selection.tag + ' ' + selection.type + ' ' + selection.rangeCount);
            log(range.startContainer === document.body && range.startOffset === 1 && range === selection.getRangeAt(0));
            const text = document.body.firstChild.firstChild;
            selection.setBaseAndExtent(text, 0, text, 1);
            log(selection.toString() + ' ' + selection.direction + ' ' + selection.containsNode(text));
            selection.removeAllRanges();
            log(selection.rangeCount + ' ' + selection.anchorNode);
        }, 0);
        </script>)") == "true null kept Caret 1 true a forward true 0 null");
}

TEST_CASE("markup parses into and serializes elements, shadow roots and DOMParser's documents") {
    CHECK(run(R"(<body><div id=d></div><script>
        const d = document.getElementById('d');
        d.innerHTML = '<b>x</b>y';
        log(d.innerHTML + ' ' + d.firstChild.localName);
        d.insertAdjacentHTML('BeforeEnd', '<i>z</i>');
        log(d.outerHTML);
        try { d.insertAdjacentHTML('nowhere', ''); } catch (e) { log(e.name); }
        try { document.documentElement.outerHTML = ''; } catch (e) { log(e.name); }
        d.innerHTML = null;
        log(d.childNodes.length);
        const shadow = d.attachShadow({ mode: 'open' });
        shadow.innerHTML = '<p>s</p>';
        log(shadow.innerHTML + ' ' + (shadow.firstChild instanceof Element));
        const parser = new DOMParser();
        const html = parser.parseFromString('<p>h</p>', 'text/html');
        log(html.body.firstChild.textContent + ' ' + (html !== document));
        const xml = parser.parseFromString('<r a="1"/>', 'application/xml');
        log(xml.documentElement.localName + ' ' + xml.documentElement.getAttribute('a'));
        try { parser.parseFromString('', 'text/plain'); } catch (e) { log(e instanceof TypeError); }
        </script>)") == "<b>x</b>y b <div id=\"d\"><b>x</b>y<i>z</i></div> SyntaxError NoModificationAllowedError 0 "
        "<p>s</p> true h true r 1 true");
}

TEST_CASE("an HTML element is an HTMLElement, with its geometry and its computed style") {
    // The page has no presentation, so the element has no boxes and its computed style no declarations.
    CHECK(run(R"(<body><div id=d></div><script>
        const say = (...values) => log(values.map(String).join(' '));
        const d = document.getElementById('d');
        const svg = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
        say(d instanceof HTMLElement, Object.getPrototypeOf(HTMLElement.prototype) === Element.prototype,
            svg instanceof HTMLElement, svg instanceof Element);
        say(d.offsetWidth, d.offsetHeight, d.offsetParent);
        const rect = d.getBoundingClientRect();
        say(rect instanceof DOMRect, rect instanceof DOMRectReadOnly, rect.width, rect.top);
        const rects = d.getClientRects();
        say(rects instanceof DOMRectList, rects.length, rects.item(0), rects === d.getClientRects());
        const r = new DOMRect(1, 2, 3, 4);
        r.width = 10;
        say(r.right, r.bottom, JSON.stringify(r), DOMRectReadOnly.fromRect({ y: 5 }).top);
        try { new DOMRectReadOnly().x = 1; say('set'); } catch (e) { log(e.name); }
        const style = getComputedStyle(d);
        say(style instanceof CSSStyleDeclaration, style !== getComputedStyle(d), typeof style.getPropertyValue('color'));
        try { getComputedStyle(document); } catch (e) { say(e.name); }
        </script>)") == "true true false true 0 0 null true true 0 0 true 0 null false 11 6 "
        "{\"x\":1,\"y\":2,\"width\":10,\"height\":4,\"top\":2,\"right\":11,\"bottom\":6,\"left\":1} 5 set "
        "true true string TypeError");
}

TEST_CASE("the engine's own realm runs scripts outside any window, with what the host gives every realm") {
    Engine engine;
    PrJsRealm* realm = prHtmlJsEngineRealm(engine.host.engine);
    CHECK(prHtmlJsEngineRun(engine.host.engine, realm, "log(typeof window + ' ' + typeof DOMException)", "own"));
    CHECK_FALSE(prHtmlJsEngineRun(engine.host.engine, realm, "throw new TypeError('own')", "own"));
    CHECK(String(prRawStringView(&engine.host.log)) == "undefined function uncaught:TypeError: own");
}
