// The lifetimes of the CSSOM's script objects in lib/js, which cross from lib/css into lib/dom: a sheet that a node
// owns lives by the node's tree, and a declaration block by its rule or element.

#include "pr/count_of.h"
#include "pr/css.h"
#include "pr/css_js.h"
#include "pr/dom_js.h"
#include "pr/dom_js_binding.h"
#include "pr/html.h"
#include "pr/html_page.h"
#include "pr/js_class.h"
#include "pr/memory.h"
#include "pr/string.h"
#include "pr/webidl_js.h"

#include "tools/harness/harness_clock.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

// LinkStyle's sheet (cssom-1/#dom-linkstyle-sheet), which the elements that own sheets have, as HTML's binding gives
// them: here every element has it, with the page's CSSOM binding as its context.
bool elementSheet(void* PR_NULLABLE context, PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kDomJsElementClass);
    if (handle == nullptr)
        return false;
    PrDomElement* element = prDomElementQuery(static_cast<PrDomEventTarget*>(handle));
    return prJsCallReturn(call, prCssJsStyleSheet(static_cast<PrCssJs*>(context), prCssElementSheet(element)));
}

// A window whose document a realm of lib/js scripts, with the DOM and the CSSOM bound.
struct Page {
    PrJsHeap* heap;
    PrJsRealm* realm;
    PrHtmlPage* page;
    PrDomJs* dom;
    PrCssJs* css;

    explicit Page(PrStringView markup) : heap(prJsHeapCreate(manualClock())), realm(prJsRealmCreate(heap, nullptr)),
            page(nullptr), dom(nullptr), css(nullptr) {
        PrHtmlHost host = prHtmlHostDefault(manualClock());
        page = prHtmlPageCreate(&host);
        REQUIRE(prHtmlPageLoad(page, markup, "about:blank", nullptr) == PrStatus_Ok);
        prWebIdlJsBind(realm);
        PrHtmlWindow* window = prHtmlPageWindow(page);
        auto timeFromClock = [](void* context, PrClockTime time) {
            return prHtmlPerformanceTimeFromClock(prHtmlWindowPerformance(static_cast<PrHtmlWindow*>(context)), time);
        };
        dom = prDomJsCreate(realm, prHtmlWindowDocument(window), timeFromClock, window);
        css = prCssJsCreate(dom);
        // No binding defines HTMLElement here, so Element takes the style that HTMLElement would.
        prCssJsDefineInlineStyle(css, "Element");
        const PrJsMember sheet = {
            .kind = PrJsMemberKind_Accessor,
            .attributes = PrJsAttribute_Accessor,
            .name = "sheet",
            .function = elementSheet,
        };
        prJsRealmExtendClass(realm, "Element", &sheet, 1, css);
    }

    ~Page() {
        prJsHeapDestroy(heap);
        prCssJsDestroy(css);
        prDomJsDestroy(dom);
        prHtmlPageDestroy(page);
    }

    Page(const Page&) = delete;
    Page& operator=(const Page&) = delete;

    bool run(PrStringView source) {
        uint32_t scope = prJsScopeBegin(heap);
        bool ok = prJsEvaluate(realm, source, "test", 1, nullptr);
        if (!ok) {
            PrStringView text = {};
            if (!prJsValueToString(realm, prJsExceptionTake(heap), &text))
                prJsExceptionTake(heap);
            MESSAGE(String(text));
        }
        prJsScopeEnd(heap, scope);
        return ok;
    }

    void settle() {
        PrDomAgent* agent = prHtmlPageAgent(page);
        do {
            // The agent's microtasks and the heap's jobs each queue the other's.
            prDomAgentPerformMicrotaskCheckpoint(agent);
            while (prJsHeapJobsQueued(heap)) {
                while (prJsHeapRunJob(heap, nullptr)) {
                    if (prJsExceptionPending(heap))
                        prJsExceptionTake(heap);
                }
                prDomAgentPerformMicrotaskCheckpoint(agent);
            }
        } while (prDomAgentRunTask(agent));
    }

    size_t liveAfter(PrStringView source) {
        CHECK(run(source));
        settle();
        prJsHeapCollect(heap);
        return prMemoryLiveCount();
    }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("sheets, rules and styles that a script makes and lets go of are freed") {
    const char* kChurns[] = {
        "const sheet = new CSSStyleSheet(); for (let i = 0; i < 200; ++i) sheet.replaceSync('a { color: red } b {}');",
        "const sheet = new CSSStyleSheet(); for (let i = 0; i < 200; ++i) { sheet.replaceSync('a { color: red }');"
            " sheet.cssRules[0].style.color; }",
        "const sheet = new CSSStyleSheet(); sheet.replaceSync('a {}');"
            " for (let i = 0; i < 200; ++i) { sheet.insertRule('@media print { b { top: 0 } }', 0);"
            " sheet.cssRules[0].cssRules[0].selectorText; sheet.deleteRule(0); }",
        "const style = document.head.appendChild(document.createElement('style'));"
            " for (let i = 0; i < 200; ++i) { style.textContent = 'a { top: ' + (i % 2) + 'px }';"
            " document.styleSheets[0].cssRules[0].style.top; } style.remove();",
        "for (let i = 0; i < 200; ++i) { const s = document.head.appendChild(document.createElement('style'));"
            " s.textContent = 'a {}'; s.remove(); }",
        // Script state on the CSSOM's objects, and cycles through them, are garbage once script lets go.
        "for (let i = 0; i < 200; ++i) { const s = new CSSStyleSheet(); s.replaceSync('a {}');"
            " s.cssRules[0].style.back = s; s.cssRules.marker = i; }",
        "for (let i = 0; i < 200; ++i) { const d = document.createElement('div'); d.style.color = 'red'; d.style.owner = d; }",
    };
    for (const char* source : kChurns) {
        String text = format("{{ {} }}", source);
        CAPTURE(text);
        Page page("<head></head><body></body>");
        page.liveAfter(text);
        size_t before = page.liveAfter(text);
        CHECK(page.liveAfter(text) == before);
    }
}

TEST_CASE("a [SameObject] attribute of the CSSOM answers one object while script can tell, and what script puts on it lasts") {
    Page page("<body></body>");
    CHECK(page.run("globalThis.element = document.createElement('div'); element.style.probe = 1;"
        "globalThis.sheet = new CSSStyleSheet(); sheet.replaceSync('a { color: red }');"
        "globalThis.rules = sheet.cssRules; globalThis.rule = rules[0]; rule.style.probe = 2;"));
    prJsHeapCollect(page.heap);
    CHECK(page.run("if (element.style !== element.style) throw new Error('identity');"
        "if (element.style.probe !== 1) throw new Error('style'); if (sheet.cssRules !== rules) throw new Error('rules');"
        "if (rule.style.probe !== 2) throw new Error('rule style'); if (rules[0] !== rule) throw new Error('rule');"
        "if (rule.style.color !== 'red') throw new Error('color');"));
    // If the attribute's object is the only reference, its owner stays alive.
    CHECK(page.run("globalThis.declarations = element.style; element.marker = 3; globalThis.element = null;"
        "globalThis.ruleStyle = rule.style; globalThis.sheet = null; globalThis.rules = null; globalThis.rule = null;"));
    prJsHeapCollect(page.heap);
    CHECK(page.run("if (declarations.probe !== 1) throw new Error('held'); if (ruleStyle.probe !== 2)"
        " throw new Error('rule held'); declarations.color = 'blue'; if (declarations.color !== 'blue')"
        " throw new Error('usable');"));
}

TEST_CASE("an element matches selectors, and finds its closest ancestor that does") {
    Page page("<body><div class=a><p id=p></p></div></body>");
    CHECK(page.run("const p = document.getElementById('p');"
        "if (!p.matches('div > p') || p.matches('.a') || !p.webkitMatchesSelector('#p')) throw new Error('matches');"
        "if (p.closest('.a') !== p.parentNode || p.closest('p') !== p || p.closest('span') !== null)"
        " throw new Error('closest');let error = null; try { p.matches('[') } catch (e) { error = e; }"
        "if (!(error instanceof DOMException) || error.name !== 'SyntaxError') throw new Error('syntax');"));
}

TEST_CASE("a style element's sheet and rules live by the element's tree, though script holds none of them") {
    Page page("<head><style>a { top: 1px }</style></head><body></body>");
    CHECK(page.run("(() => { const sheet = document.head.firstChild.sheet; sheet.marker = 's';"
        " sheet.cssRules[0].marker = 'r'; sheet.cssRules[0].style.probe = 'd'; })();"));
    prJsHeapCollect(page.heap);
    CHECK(page.run("const sheet = document.head.firstChild.sheet; if (sheet.marker !== 's') throw new Error('sheet');"
        "if (sheet.cssRules[0].marker !== 'r') throw new Error('rule');"
        "if (sheet.cssRules[0].style.probe !== 'd') throw new Error('style');"
        "if (sheet.ownerNode !== document.head.firstChild) throw new Error('owner');"));
    // A detached style element's sheet keeps its element, and the element's tree keeps the sheet's state.
    CHECK(page.run("globalThis.kept = document.createElement('style'); document.head.appendChild(kept);"
        "kept.textContent = 'b {}'; kept.sheet.cssRules[0].tag = 'kept'; globalThis.held = kept.sheet; kept.remove();"
        "globalThis.kept = null;"));
    prJsHeapCollect(page.heap);
    CHECK(page.run("if (held.cssRules[0].tag !== 'kept') throw new Error('detached');"));
}

TEST_CASE("the Typed OM's values compute, serialize, reify a style, and keep the objects that script gave them") {
    Page page("<body><div id=d style='width: calc(10px + 5%); margin-left: var(--x, 2px)'></div></body>");
    CHECK(page.run(R"JS(
        const check = (ok, what) => { if (!ok) throw new Error(what); };
        const a = CSS.px(10);
        check(a instanceof CSSUnitValue && a instanceof CSSNumericValue && a instanceof CSSStyleValue, 'classes');
        check(a.add(CSS.px(5)).toString() === '15px', 'sum of one unit');
        const sum = a.add(CSS.percent(5));
        check(sum instanceof CSSMathSum && sum.values.length === 2 && sum.toString() === 'calc(10px + 5%)', 'sum');
        check(sum.values[0] === a, 'the operand that script gave');
        check(CSS.in(1).to('px').value === 96, 'to');
        check(CSS.px(1).mul(2).equals(CSS.px(2)), 'equals');
        check(new CSSMathProduct(CSS.px(2), 3).toSum('px').toString() === 'calc(6px)', 'toSum');
        check(JSON.stringify(CSS.px(1).div(CSS.s(1)).type()) === '{"length":1,"time":-1}', 'type');
        const t = new CSSTransformValue([new CSSTranslate(CSS.px(1), CSS.px(2)), new CSSRotate(CSS.deg(45))]);
        check(t.toString() === 'translate(1px, 2px) rotate(45deg)' && t.is2D && t.length === 2 &&
            t[1].angle.value === 45, 'transform');
        let threw = false;
        try { new CSSTranslate(CSS.deg(1), CSS.px(1)); } catch (e) { threw = e instanceof TypeError; }
        check(threw, 'a translation takes lengths');
        const map = document.getElementById('d').attributeStyleMap;
        check(map === document.getElementById('d').attributeStyleMap, 'SameObject');
        check(map.get('width') instanceof CSSMathSum && map.get('width').toString() === 'calc(10px + 5%)', 'reified');
        const margin = map.get('margin-left');
        check(margin instanceof CSSUnparsedValue && margin[0] instanceof CSSVariableReferenceValue &&
            margin[0].variable === '--x', 'unparsed');
        map.set('height', CSS.px(20));
        check(document.getElementById('d').style.height === '20px' && map.size === 3, 'set');
        check([...map.keys()].join() === 'width,margin-left,height', 'keys');
        check(CSSStyleValue.parse('transform', 'scale(2)') instanceof CSSTransformValue, 'parse');
        check(CSSNumericValue.parse('1em').unit === 'em', 'parse a numeric value');
    )JS"));
}

TEST_CASE("the Typed OM's matrices are DOMMatrices, whose strings are CSS's transforms") {
    Page page("<style>p { transform: translate(1px, 2px) }</style><body><div id=d></div></body>");
    CHECK(page.run(R"JS(
        const check = (ok, what) => { if (!ok) throw new Error(what); };
        const sheet = document.styleSheets[0];
        check(sheet.rules === sheet.cssRules, 'rules is cssRules');
        const rule = sheet.rules[0];
        check(rule.styleMap.get('transform').toMatrix().e === 1, 'a rule\'s transform as a matrix');
        const d = document.getElementById('d');
        d.style = 'width: 10px';
        check(d.attributeStyleMap.get('width').value === 10, 'style forwards to its cssText');
        const m = new DOMMatrix('translate(10px, 20px) scale(2)');
        check(m.e === 10 && m.f === 20 && m.a === 2 && m.is2D, 'a matrix from a string');
        check(m.toString() === 'matrix(2, 0, 0, 2, 10, 20)', 'a matrix to a string');
        const component = new CSSMatrixComponent(new DOMMatrixReadOnly([1, 0, 0, 1, 5, 6]));
        check(component.matrix instanceof DOMMatrix && component.toString() === 'matrix(1, 0, 0, 1, 5, 6)', 'component');
        const t = new CSSTransformValue([new CSSTranslate(CSS.px(3), CSS.px(4)), component]);
        const product = t.toMatrix();
        check(product.e === 8 && product.f === 10, 'a transform\'s matrix is its components\' product');
        check(CSSStyleValue.parse('transform', 'matrix(1, 2, 3, 4, 5, 6)')[0] instanceof CSSMatrixComponent, 'reify');
        const quad = DOMQuad.fromRect({x: 1, y: 2, width: 3, height: 4});
        check(quad.p3.x === 4 && quad.p3.y === 6 && quad.getBounds().width === 3, 'a quad');
        check(new DOMPoint(1, 2).matrixTransform(m).x === 12, 'a point transformed');
        let threw = false;
        try { new DOMMatrix([1, 2, 3]); } catch (e) { threw = e instanceof TypeError; }
        check(threw, 'a matrix takes 6 or 16 values');
    )JS"));
}

TEST_CASE("color values hold channels that their types accept, and a CSSColor's are an observable array") {
    Page page("<body></body>");
    CHECK(page.run(R"JS(
        const check = (ok, what) => { if (!ok) throw new Error(what); };
        const rgb = new CSSRGB(0.5, CSS.percent(20), 1);
        check(rgb instanceof CSSColorValue && rgb.r.value === 50 && rgb.r.unit === 'percent', 'a number is a fraction');
        check(rgb.toString() === 'rgb(50% 20% 100%)', 'serialized without an opaque alpha');
        let threw = '';
        try { new CSSHSL(CSS.px(1), 0, 0); } catch (e) { threw = e.name; }
        check(threw === 'SyntaxError', 'a hue is an angle');
        const color = new CSSColor('display-p3', [0.1, CSS.percent(20), 'none'], 0.5);
        check(Array.isArray(color.channels) && color.channels.length === 3 && color.channels[2].value === 'none',
            'channels');
        color.channels[0] = 0.3;
        check(color.channels[0].value === 30 && color.toString() === 'color(display-p3 30% 20% none / 50%)', 'set');
        threw = '';
        try { color.channels[1] = CSS.px(1); } catch (e) { threw = e.name; }
        check(threw === 'SyntaxError' && color.channels[1].value === 20, 'a channel that does not convert changes nothing');
        color.channels = [1, 1, 1];
        check(color.channels.length === 3 && color.channels[0].value === 100, 'the channels replaced');
        const parsed = CSSColorValue.parse('lab(50 10 -20)');
        check(parsed instanceof CSSLab && parsed.l.value === 50 && parsed.a.value === 10, 'parse');
        check(CSSColorValue.parse('red') instanceof CSSRGB, 'a named color is in sRGB');
        check(CSSColorValue.parse('currentcolor') instanceof CSSKeywordValue, 'a color without channels');
    )JS"));
}

TEST_CASE("a transform value and an unparsed value set their items, and append one past the last") {
    Page page("<body></body>");
    CHECK(page.run(R"JS(
        const check = (ok, what) => { if (!ok) throw new Error(what); };
        const t = new CSSTransformValue([new CSSRotate(CSS.deg(90))]);
        t[0] = new CSSRotate(CSS.deg(45));
        t[1] = new CSSScale(2, 3);
        check(t.length === 2 && t[0].angle.value === 45 && t.toString() === 'rotate(45deg) scale(2, 3)', 'transform');
        let threw = '';
        try { t[3] = new CSSScale(1, 1); } catch (e) { threw = e.name; }
        check(threw === 'RangeError', 'an index past the end');
        try { t[0] = 'scale(2)'; } catch (e) { threw = e.name; }
        check(threw === 'TypeError', 'a transform takes components');
        const u = new CSSUnparsedValue(['a']);
        u[1] = 'b';
        check(u.length === 2 && u[1] === 'b' && Object.getOwnPropertyDescriptor(u, 0).writable, 'unparsed');
        const values = new CSSMathSum(CSS.px(1), CSS.px(2)).values;
        values[0] = CSS.px(5);
        check(values[0].value === 1 && !Object.getOwnPropertyDescriptor(values, 0).writable, 'a numeric array is read-only');
    )JS"));
}

TEST_CASE("a document adopts constructed sheets through an observable array, and CSS escapes and checks support") {
    Page page("<body><p id=p>x</p></body>");
    CHECK(page.run(R"JS(
        const check = (ok, what) => { if (!ok) throw new Error(what); };
        const sheet = new CSSStyleSheet();
        sheet.replaceSync('p { color: green }');
        check(document.adoptedStyleSheets === document.adoptedStyleSheets && document.adoptedStyleSheets.length === 0,
            'SameObject');
        document.adoptedStyleSheets.push(sheet);
        check(document.adoptedStyleSheets.length === 1 && document.adoptedStyleSheets[0] === sheet, 'push');
        let threw = '';
        try { document.adoptedStyleSheets.push({}); } catch (e) { threw = e.name; }
        check(threw === 'TypeError' && document.adoptedStyleSheets.length === 1, 'only sheets');
        document.adoptedStyleSheets = [];
        check(document.adoptedStyleSheets.length === 0, 'replaced');
        check(CSS.escape('a b') === 'a\\ b' && CSS.supports('color', 'red') && !CSS.supports('color', '1px') &&
            CSS.supports('(display: grid)'), 'CSS namespace');
    )JS"));
}
