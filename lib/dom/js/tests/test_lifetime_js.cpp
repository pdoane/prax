// The lifetimes of the DOM's script objects in lib/js: what script stores on them lasts while script can observe it,
// and what script lets go of is freed by a collection, through the edges that the binding keeps as script's: an
// observer of a node that lives, an event's target, a range's containers.

#include "pr/count_of.h"
#include "pr/dom_js.h"
#include "pr/html.h"
#include "pr/html_page.h"
#include "pr/memory.h"
#include "pr/string.h"
#include "pr/webidl_js.h"

#include "tools/harness/harness_clock.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

// A window whose document a realm of lib/js scripts, whose jobs the heap orders apart from the agent's microtasks.
struct Page {
    PrJsHeap* heap;
    PrJsRealm* realm;
    PrHtmlPage* page;
    PrDomJs* binding;

    explicit Page(PrStringView markup) : heap(prJsHeapCreate(manualClock())), realm(prJsRealmCreate(heap, nullptr)),
            page(nullptr), binding(nullptr) {
        PrHtmlHost host = prHtmlHostDefault(manualClock());
        page = prHtmlPageCreate(&host);
        REQUIRE(prHtmlPageLoad(page, markup, "about:blank", nullptr) == PrStatus_Ok);
        prWebIdlJsBind(realm);
        PrHtmlWindow* window = prHtmlPageWindow(page);
        auto timeFromClock = [](void* context, PrClockTime time) {
            return prHtmlPerformanceTimeFromClock(prHtmlWindowPerformance(static_cast<PrHtmlWindow*>(context)), time);
        };
        binding = prDomJsCreate(realm, prHtmlWindowDocument(window), timeFromClock, window);
    }

    ~Page() {
        prJsHeapDestroy(heap);
        prDomJsDestroy(binding);
        prHtmlPageDestroy(page);
    }

    Page(const Page&) = delete;
    Page& operator=(const Page&) = delete;

    // Reports the pending exception, and returns false.
    bool report() {
        PrJsValue exception = prJsExceptionTake(heap);
        PrStringView text = "an exception";
        if (!prJsValueToString(realm, exception, &text))
            prJsExceptionTake(heap);
        MESSAGE(String(text));
        return false;
    }

    // Runs `source`, and returns true if it ran without throwing.
    bool run(PrStringView source) {
        uint32_t scope = prJsScopeBegin(heap);
        bool ok = prJsEvaluate(realm, source, "test", 1, nullptr) || report();
        prJsScopeEnd(heap, scope);
        return ok;
    }

    // Runs the queued jobs and tasks, and those that they queue.
    void settle() {
        PrDomAgent* agent = prHtmlPageAgent(page);
        do {
            // The agent's microtasks and the heap's jobs each queue the other's.
            prDomAgentPerformMicrotaskCheckpoint(agent);
            while (prJsHeapJobsQueued(heap)) {
                while (prJsHeapRunJob(heap, nullptr)) {
                    if (prJsExceptionPending(heap))
                        report();
                }
                prDomAgentPerformMicrotaskCheckpoint(agent);
            }
        } while (prDomAgentRunTask(agent));
    }

    // Returns the live allocations after `source` has run, the jobs and tasks that it queued have run, and a collection
    // has freed what they left.
    size_t liveAfter(PrStringView source) {
        CHECK(run(source));
        settle();
        prJsHeapCollect(heap);
        return prMemoryLiveCount();
    }
};

// Runs each churn three times in a page of its own. The first run grows reused storage, and the others must leave
// nothing.
void checkChurns(const char* const* churns, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        String text = format("{{ {} }}", churns[i]);
        CAPTURE(text);
        Page page("<body></body>");
        page.liveAfter(text);
        size_t before = page.liveAfter(text);
        CHECK(page.liveAfter(text) == before);
    }
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("nodes a script makes and lets go of are freed, however it mutated them") {
    const char* kChurns[] = {
        "for (let i = 0; i < 200; ++i) { const d = document.createElement('div');"
            " d.appendChild(document.createElement('span')).textContent = 'x'; d.setAttribute('id', 'a' + i); }",
        "for (let i = 0; i < 200; ++i) { const d = document.body.appendChild(document.createElement('div'));"
            " d.appendChild(document.createTextNode('x')); d.remove(); }",
        "for (let i = 0; i < 200; ++i) { const a = document.createAttribute('x'); document.body.setAttributeNode(a);"
            " document.body.removeAttributeNode(a); }",
        "for (let i = 0; i < 200; ++i) document.body.cloneNode(true);",
        "for (let i = 0; i < 200; ++i) { const r = document.createRange(); r.selectNodeContents(document.body);"
            " r.cloneContents(); }",
        // Trees in which some objects hold state.
        "for (let i = 0; i < 200; ++i) { const d = document.createElement('div');"
            " d.appendChild(document.createElement('p')).appendChild(document.createElement('b')).marker = i; }",
        "const m = new WeakMap(); for (let i = 0; i < 200; ++i) { const d = document.createElement('div');"
            " m.set(d.appendChild(document.createElement('p')), i); }",
        "for (let i = 0; i < 200; ++i) { const d = document.createElement('div');"
            " new WeakRef(d.appendChild(document.createElement('p'))); }",
        "for (let i = 0; i < 200; ++i) { const d = document.body.appendChild(document.createElement('div'));"
            " Object.preventExtensions(d.appendChild(document.createElement('p'))); d.remove(); }",
        "for (let i = 0; i < 200; ++i) { const d = document.createElement('div');"
            " d.appendChild(document.createElement('p')).addEventListener('x', () => {}); }",
        "for (let i = 0; i < 200; ++i) { const d = document.createElement('div'); d.childNodes; d.children;"
            " d.classList.add('c'); }",
        // A stateful node that leaves a tree keeps nothing of that tree alive.
        "globalThis.kept = globalThis.kept || Object.assign(document.createElement('b'), {marker: 1});"
            " for (let i = 0; i < 200; ++i) { const d = document.createElement('div');"
            " d.appendChild(document.createElement('p')).appendChild(kept); kept.remove(); }",
        // A cycle through a DOM object's reference to a node is script's, and so garbage.
        "for (let i = 0; i < 200; ++i) { const d = document.createElement('div'); const r = document.createRange();"
            " r.selectNodeContents(d); d.range = r; }",
        "for (let i = 0; i < 200; ++i) { const d = document.createElement('div'); const e = new Event('x');"
            " d.addEventListener('x', () => { d.event = e; }); d.dispatchEvent(e); }",
    };
    checkChurns(kChurns, countOf(kChurns));
}

// An aborted signal holds its reason, so a reason that reaches its signal makes a cycle that only the collector frees.
TEST_CASE("an aborted signal and its reason are freed once script lets go of them, whatever the reason reaches") {
    const char* kChurns[] = {
        "for (let i = 0; i < 200; ++i) new AbortController().abort(new Error('x'));",
        "for (let i = 0; i < 200; ++i) { const c = new AbortController(); c.abort(c.signal); }",
        "for (let i = 0; i < 200; ++i) { const c = new AbortController(); c.abort({ controller: c }); }",
        "for (let i = 0; i < 200; ++i) { const c = new AbortController(); c.abort({ any: AbortSignal.any([c.signal]) }); }",
    };
    checkChurns(kChurns, countOf(kChurns));
}

// A dependent signal lives by its sources, not by itself, so a listener that reaches its source makes a cycle that only
// the collector frees.
TEST_CASE("a dependent signal whose listener reaches its source is freed with the source") {
    const char* kChurns[] = {
        "for (let i = 0; i < 200; ++i) { const c = new AbortController();"
            " AbortSignal.any([c.signal]).addEventListener('abort', () => c.abort()); }",
        "for (let i = 0; i < 200; ++i) { const c = new AbortController(); const s = AbortSignal.any([c.signal]);"
            " s.onabort = () => c; }",
    };
    checkChurns(kChurns, countOf(kChurns));
}

TEST_CASE("what a script puts on a node lasts while it can reach any node of its tree") {
    Page page("<body></body>");
    CHECK(page.run("globalThis.outer = document.createElement('div');"
        "(() => { const inner = outer.appendChild(document.createElement('span'));"
        " inner.marker = 1; inner.addEventListener('x', () => { globalThis.heard = true; }); })();"));
    prJsHeapCollect(page.heap);
    CHECK(page.run("if (outer.firstChild.marker !== 1) throw new Error('expando');"
        "outer.firstChild.dispatchEvent(new Event('x')); if (!globalThis.heard) throw new Error('listener');"));
    // A node's object moves with it between trees.
    CHECK(page.run("globalThis.moved = outer.firstChild; document.body.appendChild(moved);"
        "globalThis.outer = null; globalThis.moved = null;"));
    prJsHeapCollect(page.heap);
    CHECK(page.run("if (document.body.firstChild.marker !== 1) throw new Error('moved');"));
}

TEST_CASE("what a script puts on a node of the window's document lasts, though script holds no node of it") {
    Page page("<body><div></div></body>");
    CHECK(page.run("(() => { const d = document.body.firstChild; d.marker = 1;"
        " d.addEventListener('x', () => { globalThis.heard = true; }); })();"));
    prJsHeapCollect(page.heap);
    CHECK(page.run("const d = document.body.firstChild; if (d.marker !== 1) throw new Error('expando');"
        "d.dispatchEvent(new Event('x')); if (!globalThis.heard) throw new Error('listener');"));
}

TEST_CASE("an observer with a delivery pending lasts until it runs, however unreachable script leaves it") {
    Page page("<body></body>");
    CHECK(page.run("(() => { const node = document.createTextNode('');"
        " new MutationObserver(() => { globalThis.delivered = true; }).observe(node, {characterData: true});"
        " node.data = 'x'; })();"));
    prJsHeapCollect(page.heap);
    page.settle();
    CHECK(page.run("if (!globalThis.delivered) throw new Error('delivered');"));
}

TEST_CASE("an observer lasts while a node that it observes lives, though script holds neither") {
    Page page("<body></body>");
    CHECK(page.run("new MutationObserver(records => { globalThis.added = records[0].type; })"
        ".observe(document.body, {childList: true});"));
    prJsHeapCollect(page.heap);
    CHECK(page.run("document.body.appendChild(document.createElement('p'));"));
    page.settle();
    CHECK(page.run("if (globalThis.added !== 'childList') throw new Error('delivered');"));
}

// The objects of a tree that hold nothing that a new object would lack are recreated when a script next requests them.
// So anything that reaches any node of the tree reaches what the script stored on the others.
TEST_CASE("what a script puts on an object lasts while it can reach any node of the tree, whichever it holds") {
    Page page("<body></body>");
    CHECK(page.run("(() => { const a = document.createElement('div'); a.marker = 1;"
        " globalThis.leaf = a.appendChild(document.createElement('p')).appendChild(document.createElement('span'));"
        " globalThis.root = document.createElement('div');"
        " root.appendChild(document.createElement('p')).appendChild(document.createElement('span')).marker = 2; })();"));
    prJsHeapCollect(page.heap);
    CHECK(page.run("if (leaf.parentNode.parentNode.marker !== 1) throw new Error('ancestor');"
        "if (root.firstChild.firstChild.marker !== 2) throw new Error('descendant');"));
    // A stateful node moved to another tree takes its state with it, and lets its old tree's objects be freed.
    CHECK(page.run("const moved = root.firstChild.firstChild; leaf.appendChild(moved); globalThis.root = null;"));
    prJsHeapCollect(page.heap);
    CHECK(page.run("if (leaf.firstChild.marker !== 2) throw new Error('moved');"
        "if (leaf.parentNode.parentNode.marker !== 1) throw new Error('moved ancestor');"));
}

TEST_CASE("a [SameObject] attribute answers one object while script can tell, and what script puts on it lasts") {
    Page page("<body></body>");
    CHECK(page.run("globalThis.element = document.createElement('div'); globalThis.list = element.classList;"
        "element.childNodes.probe = 1;"));
    prJsHeapCollect(page.heap);
    CHECK(page.run("if (element.classList !== list || element.children !== element.children) throw new Error('identity');"
        "if (element.childNodes.probe !== 1) throw new Error('childNodes');"));
    // If the attribute's object is the only reference, its owner stays alive.
    CHECK(page.run("list.probe = 2; element.marker = 3; globalThis.element = null;"));
    prJsHeapCollect(page.heap);
    CHECK(page.run("list.add('kept'); if (list.probe !== 2 || list.value !== 'kept') throw new Error('held');"));
}

TEST_CASE("a node's object stays itself while it is a weak reference's target and script reaches its tree") {
    Page page("<body></body>");
    CHECK(page.run("globalThis.map = new WeakMap(); globalThis.set = new WeakSet(); globalThis.freed = false;"
        "globalThis.registry = new FinalizationRegistry(() => { globalThis.freed = true; });"
        "(() => { globalThis.root = document.createElement('div');"
        " const kids = [0, 1, 2, 3].map(() => root.appendChild(document.createElement('span')));"
        " map.set(kids[0], 'v'); set.add(kids[1]); globalThis.ref = new WeakRef(kids[2]); registry.register(kids[3], 0); })();"));
    prJsHeapCollect(page.heap);
    page.settle();
    CHECK(page.run("if (map.get(root.children[0]) !== 'v') throw new Error('WeakMap');"));
    CHECK(page.run("if (!set.has(root.children[1])) throw new Error('WeakSet');"));
    CHECK(page.run("if (ref.deref() !== root.children[2]) throw new Error('WeakRef');"));
    CHECK(page.run("if (freed) throw new Error('FinalizationRegistry');"));
}

TEST_CASE("a node's object keeps a prototype, extensibility and private names script gave it") {
    Page page("<body></body>");
    CHECK(page.run("globalThis.proto = Object.create(Element.prototype); class Base { constructor(o) { return o; } }"
        "globalThis.Field = class extends Base { #mark = 1; static has(o) { return #mark in o; } };"
        "globalThis.Method = class extends Base { #m() {} static has(o) { return #m in o; } };"
        "(() => { globalThis.root = document.createElement('div');"
        " const kids = [0, 1, 2, 3].map(() => root.appendChild(document.createElement('span')));"
        " Object.setPrototypeOf(kids[0], proto); Object.preventExtensions(kids[1]);"
        " new Field(kids[2]); new Method(kids[3]); })();"));
    prJsHeapCollect(page.heap);
    CHECK(page.run("if (Object.getPrototypeOf(root.children[0]) !== proto) throw new Error('prototype');"));
    CHECK(page.run("if (Object.isExtensible(root.children[1])) throw new Error('extensible');"));
    CHECK(page.run("if (!Field.has(root.children[2])) throw new Error('private field');"));
    CHECK(page.run("if (!Method.has(root.children[3])) throw new Error('private brand');"));
}

TEST_CASE("a DOM object keeps the nodes that script reads from it: an event's target, a range's container") {
    Page page("<body></body>");
    CHECK(page.run("globalThis.event = new Event('x'); globalThis.range = document.createRange();"
        "(() => { const d = document.createElement('div'); d.marker = 'target'; d.addEventListener('x', () => {});"
        " d.dispatchEvent(event); const r = document.createElement('div'); r.marker = 'container';"
        " range.selectNodeContents(r); })();"));
    prJsHeapCollect(page.heap);
    CHECK(page.run("if (event.target.marker !== 'target') throw new Error('target');"
        "if (range.startContainer.marker !== 'container') throw new Error('container');"));
}

TEST_CASE("the interfaces answer as their objects are") {
    Page page("<body></body>");
    CHECK(page.run("const d = document.createElement('div'); d.appendChild(document.createTextNode('t'));"
        "if (!(d instanceof Element) || !(d instanceof Node) || !(d instanceof EventTarget)) throw new Error('chain');"
        "if (!(d.firstChild instanceof Text) || d.firstChild.data !== 't' || d.textContent !== 't') throw new Error('text');"
        "if (d.childNodes.length !== 1 || d.childNodes[0] !== d.firstChild || d.childNodes[1] !== undefined)"
        " throw new Error('childNodes');"
        "if (d.tagName !== 'DIV' || document.body.parentNode !== document.documentElement) throw new Error('tree');"
        "let threw = false; try { new Node(); } catch (e) { threw = e instanceof TypeError; }"
        "if (!threw) throw new Error('Illegal constructor');"
        "threw = false; try { Node.prototype.appendChild.call({}, d); } catch (e) { threw = e instanceof TypeError; }"
        "if (!threw) throw new Error('Illegal invocation');let error = null; try { d.appendChild(d); } catch (e) { error = e; }"
        "if (!(error instanceof DOMException) || !(error instanceof Error) || error.name !== 'HierarchyRequestError'"
        " || error.code !== 3 || DOMException.HIERARCHY_REQUEST_ERR !== 3) throw new Error('DOMException');"
        "const made = new DOMException('m', 'NotFoundError'); if (made.code !== 8 || made.message !== 'm')"
        " throw new Error('constructed');"));
}

TEST_CASE("an interface object and its prototype are laid out as Web IDL lays them out") {
    Page page("<body></body>");
    CHECK(page.run("const check = (ok, what) => { if (!ok) throw new Error(what); };"
        "check(Object.getPrototypeOf(Node) === EventTarget && Object.getPrototypeOf(EventTarget) === Function.prototype,"
        " 'interface objects inherit');const proto = Object.getOwnPropertyDescriptor(Node, 'prototype');"
        "check(!proto.writable && !proto.enumerable && !proto.configurable, 'prototype property');"
        "check(Object.prototype.toString.call(Node.prototype) === '[object Node]', 'toStringTag');"
        "const type = Object.getOwnPropertyDescriptor(Node.prototype, 'nodeType');"
        "check(type.get.name === 'get nodeType' && type.get.length === 0 && type.set === undefined && type.enumerable"
        " && type.configurable, 'attribute');"
        "const append = Object.getOwnPropertyDescriptor(Node.prototype, 'appendChild');"
        "check(append.writable && append.enumerable && append.configurable && append.value.length === 1, 'operation');"
        "const constant = Object.getOwnPropertyDescriptor(Node, 'ELEMENT_NODE');"
        "check(constant.value === 1 && !constant.writable && constant.enumerable && !constant.configurable &&"
        " Node.prototype.TEXT_NODE === 3, 'constant');"
        "check(Element.prototype[Symbol.unscopables].remove === true, 'unscopables');"
        "check(!Object.hasOwn(Event.prototype, Symbol.unscopables), 'no unscopables');"
        "check(NodeList.prototype[Symbol.iterator] === Array.prototype.values &&"
        " [...document.body.childNodes].length === document.body.childNodes.length, 'iterable');"));
}

TEST_CASE("DOMImplementation makes documents and doctypes, through members generated from the C API") {
    Page page("<body></body>");
    CHECK(page.run("const check = (ok, what) => { if (!ok) throw new Error(what); };"
        "const implementation = document.implementation;"
        "check(implementation === document.implementation && implementation instanceof DOMImplementation, 'same');"
        "check(implementation.hasFeature() === true, 'hasFeature');"
        "const doctype = implementation.createDocumentType('html', 'pub', 'sys');"
        "check(doctype instanceof DocumentType && doctype.nodeType === 10 && doctype.name === 'html' &&"
        " doctype.publicId === 'pub' && doctype.systemId === 'sys', 'doctype');"
        "let error = null; try { implementation.createDocumentType('a b', '', ''); } catch (e) { error = e; }"
        "check(error instanceof DOMException && error.name === 'InvalidCharacterError', 'invalid doctype');"
        "error = null; try { implementation.createDocumentType.call({}, 'html', '', ''); } catch (e) { error = e; }"
        "check(error instanceof TypeError, 'illegal invocation');"
        "const html = implementation.createHTMLDocument('Title');"
        "check(html instanceof Document && html.title === 'Title' && html.documentElement.tagName === 'HTML' &&"
        " html !== document, 'html document');check(implementation.createHTMLDocument().title === '', 'untitled');"
        "const xml = implementation.createDocument(null, 'root', null);"
        "check(xml.documentElement.tagName === 'root', 'xml document');"
        "check(implementation.createDocument('', null).documentElement === null, 'null name');"
        "error = null; try { implementation.createDocument(null, 'root', {}); } catch (e) { error = e; }"
        "check(error instanceof TypeError, 'doctype argument');"));
}

TEST_CASE("a range answers and changes through members generated from the C API") {
    Page page("<body><p id=a>one</p><p id=b>two</p></body>");
    CHECK(page.run("const check = (ok, what) => { if (!ok) throw new Error(what); };"
        "const a = document.getElementById('a'); const b = document.getElementById('b');const range = new Range();"
        "check(range instanceof Range && range instanceof AbstractRange && range.collapsed &&"
        " range.startContainer === document && range.startOffset === 0, 'new Range');"
        "range.setStart(a.firstChild, 1); range.setEnd(b.firstChild, 2);"
        "check(!range.collapsed && range.toString() === 'netw' && range.commonAncestorContainer === document.body, 'set');"
        "check(range.isPointInRange(a.firstChild, 2) && range.comparePoint(a.firstChild, 0) === -1 &&"
        " range.intersectsNode(b), 'points');const other = range.cloneRange(); other.collapse(true);"
        "check(other !== range && other.collapsed && other.startOffset === 1, 'clone');"
        "check(range.compareBoundaryPoints(Range.START_TO_START, other) === 0 &&"
        " range.compareBoundaryPoints(Range.END_TO_END, other) === 1, 'compare');"
        "let error = null; try { range.compareBoundaryPoints(7, other); } catch (e) { error = e; }"
        "check(error instanceof DOMException && error.name === 'NotSupportedError', 'how');"
        "error = null; try { range.setStart(a.firstChild, 9); } catch (e) { error = e; }"
        "check(error instanceof DOMException && error.name === 'IndexSizeError', 'offset');"
        "range.selectNodeContents(a); const fragment = range.extractContents();"
        "check(fragment instanceof DocumentFragment && fragment.textContent === 'one' && a.textContent === '',"
        " 'extract');range.detach(); range.setStartBefore(b); range.setEndAfter(b);"
        "check(range.startContainer === document.body && range.endOffset - range.startOffset === 1, 'beside');"));
}

TEST_CASE("the core interfaces' members and mixins work through their generated functions") {
    Page page("<body><div id=d class='a b'>x</div></body>");
    CHECK(page.run("const check = (ok, what) => { if (!ok) throw new Error(what); };"
        "const d = document.getElementById('d');"
        "d.append('y', document.createElement('span'), 'z'); d.prepend(new Comment('c'));"
        "check(d.childNodes.length === 5 && d.textContent === 'xyz' && d.firstChild instanceof Comment &&"
        " d.firstElementChild.localName === 'span' && d.childElementCount === 1, 'append and prepend');"
        "const span = d.firstElementChild; span.before('b'); span.after(new Text('a'));"
        "span.replaceWith('r'); check(d.textContent === 'xybraz' && span.parentNode === null, 'child node');"
        "d.replaceChildren(); check(!d.hasChildNodes(), 'replaceChildren');"
        "d.setAttribute('data-x', '1'); d.setAttributeNS('urn:n', 'p:y', '2');"
        "check(d.getAttributeNames().join() === 'id,class,data-x,p:y' && d.hasAttributeNS('urn:n', 'y') &&"
        " d.getAttributeNS('urn:n', 'y') === '2', 'attributes');"
        "const map = d.attributes; check(map === d.attributes && map.length === 4 && map[0].name === 'id' &&"
        " map.getNamedItem('class').value === 'a b' && map.item(9) === null, 'NamedNodeMap');"
        "check(d.toggleAttribute('hidden') && d.hasAttribute('hidden') && !d.toggleAttribute('hidden') &&"
        " d.toggleAttribute('hidden', true) && d.toggleAttribute('hidden', true), 'toggle');"
        "const attr = d.getAttributeNode('data-x'); check(attr.ownerElement === d && attr.specified &&"
        " d.removeAttributeNode(attr) === attr && attr.ownerElement === null, 'attr nodes');"
        "d.insertAdjacentText('afterbegin', 'in'); d.insertAdjacentElement('BeforeEnd', document.createElement('i'));"
        "check(d.firstChild.data === 'in' && d.lastChild.localName === 'i', 'insertAdjacent');"
        "let error = null; try { d.insertAdjacentText('nowhere', 't'); } catch (e) { error = e; }"
        "check(error instanceof DOMException && error.name === 'SyntaxError', 'position');"
        "d.id = 'e'; d.className = 'c'; check(d.id === 'e' && d.classList.contains('c'), 'reflection');"
        "const text = new Text('hello'); check(text.substringData(1, 3) === 'ell' && text.length === 5, 'substring');"
        "d.appendChild(text); const tail = text.splitText(2);"
        "check(text.data === 'he' && tail.data === 'llo' && text.nextSibling === tail && tail.wholeText === 'hello' &&"
        " text.nextElementSibling === null, 'splitText');"
        "check(new DocumentFragment().ownerDocument === document && document.compatMode === 'BackCompat' &&"
        " document.characterSet === document.charset && document.doctype === null &&"
        " document.getElementsByClassName('c')[0] === d, 'document');"
        "const pi = document.implementation.createDocument(null, 'r', null).createProcessingInstruction('t', 'v');"
        "check(pi instanceof ProcessingInstruction && pi.target === 't' && pi.data === 'v', 'processing instruction');"));
}

TEST_CASE("events answer through generated members, and a custom event keeps its detail") {
    Page page("<body><div id=d><span></span></div></body>");
    CHECK(page.run("const check = (ok, what) => { if (!ok) throw new Error(what); };"
        "const d = document.getElementById('d'); const span = d.firstChild; let seen = [];"
        "d.addEventListener('ping', (e) => { seen.push([e.eventPhase, e.currentTarget === d, e.target === span,"
        " e.composedPath().length]); e.preventDefault(); });const event = new Event('ping', { bubbles: true, cancelable: true });"
        "check(event.eventPhase === Event.NONE && !event.isTrusted && event.timeStamp >= 0, 'fresh');"
        "check(span.dispatchEvent(event) === false && event.defaultPrevented && !event.returnValue, 'canceled');"
        "check(seen.length === 1 && seen[0][0] === Event.BUBBLING_PHASE && seen[0][1] && seen[0][2] && seen[0][3] >= 3,"
        " 'bubbled');check(event.eventPhase === 0 && event.currentTarget === null && event.srcElement === span, 'after');"
        "const custom = new CustomEvent('c', { detail: { n: 1 } });"
        "check(custom instanceof CustomEvent && custom instanceof Event && custom.detail.n === 1, 'custom');"
        "check(new CustomEvent('c').detail === null, 'no detail');"
        "custom.initCustomEvent('d', true, false, 7); check(custom.type === 'd' && custom.bubbles && custom.detail === 7,"
        " 'initCustomEvent');"
        "const target = new EventTarget(); let heard = false; target.addEventListener('x', () => { heard = true; });"
        "target.dispatchEvent(new Event('x')); check(heard, 'EventTarget');"
        "let error = null; try { new Event(); } catch (e) { error = e; }"
        "check(error instanceof TypeError, 'required argument');"));
}

TEST_CASE("traversals walk with a script's filter, which their objects keep, and rethrow what it throws") {
    Page page("<body><div id=d><p>a</p><!--c--><p>b</p></div></body>");
    CHECK(page.run("const check = (ok, what) => { if (!ok) throw new Error(what); };"
        "const d = document.getElementById('d');"
        "const iterator = document.createNodeIterator(d, NodeFilter.SHOW_ELEMENT,"
        " (node) => node.localName === 'p' ? NodeFilter.FILTER_ACCEPT : NodeFilter.FILTER_SKIP);"
        "check(iterator.nextNode().textContent === 'a' && iterator.nextNode().textContent === 'b' &&"
        " iterator.nextNode() === null && iterator.root === d && typeof iterator.filter === 'function', 'iterator');"
        "globalThis.walker = document.createTreeWalker(d, NodeFilter.SHOW_ALL,"
        " { acceptNode(node) { return node.nodeType === Node.COMMENT_NODE ? NodeFilter.FILTER_REJECT :"
        " NodeFilter.FILTER_ACCEPT; } });"
        "check(walker.firstChild().localName === 'p' && walker.nextSibling().localName === 'p' &&"
        " walker.currentNode.textContent === 'b' && walker.parentNode() === d, 'walker');"
        "const thrower = document.createNodeIterator(d, NodeFilter.SHOW_ALL, () => { throw new RangeError('f'); });"
        "let error = null; try { thrower.nextNode(); } catch (e) { error = e; }"
        "check(error instanceof RangeError && error.message === 'f', 'rethrown');"
        "check(typeof NodeFilter === 'function' && NodeFilter.SHOW_TEXT === 4 && !('prototype' in NodeFilter), 'NodeFilter');"
        "error = null; try { NodeFilter(); } catch (e) { error = e; }"
        "check(error instanceof TypeError, 'callback interface');"));
    prJsHeapCollect(page.heap);
    CHECK(page.run("walker.currentNode = walker.root; if (walker.nextNode().localName !== 'p') throw new Error('kept');"));
}

TEST_CASE("records, shadow roots, token lists and signals answer through their interfaces") {
    Page page("<body><div id=d class='a'></div></body>");
    CHECK(page.run("const check = (ok, what) => { if (!ok) throw new Error(what); };"
        "const d = document.getElementById('d');"
        "const observer = new MutationObserver(() => {}); observer.observe(d, { childList: true, attributes: true,"
        " attributeOldValue: true });"
        "const child = document.createElement('i'); d.appendChild(child); d.setAttribute('class', 'b');"
        "const records = observer.takeRecords();"
        "check(records.length === 2 && records[0] instanceof MutationRecord && records[0].type === 'childList' &&"
        " records[0].addedNodes[0] === child && records[0].addedNodes === records[0].addedNodes &&"
        " records[0].removedNodes.length === 0 && records[0].target === d, 'childList record');"
        "check(records[1].type === 'attributes' && records[1].attributeName === 'class' && records[1].oldValue === 'a'"
        " && records[1].attributeNamespace === null, 'attributes record');const shadow = d.attachShadow({ mode: 'open' });"
        "check(shadow instanceof ShadowRoot && shadow instanceof DocumentFragment && shadow.host === d &&"
        " shadow.mode === 'open' && d.shadowRoot === shadow && shadow.slotAssignment === 'named', 'shadow root');"
        "const onslotchange = () => {}; shadow.onslotchange = onslotchange;"
        "check(shadow.onslotchange === onslotchange, 'onslotchange');"
        "let error = null; try { document.createElement('span').attachShadow({}); } catch (e) { error = e; }"
        "check(error instanceof TypeError, 'mode required');"
        "const list = d.classList; check(list.toggle('c') && list.contains('c') && !list.toggle('c') &&"
        " list.replace('b', 'e') && list.value === 'e' && String(list) === 'e', 'token list');"
        "list.value = 'x y'; check(list.length === 2 && [...list].join() === 'x,y', 'value');"
        "error = null; try { list.supports('x'); } catch (e) { error = e; } check(error instanceof TypeError, 'supports');"
        "d.part = 'label icon'; check(d.part === d.part && d.part.length === 2 && d.part.contains('icon') &&"
        " d.getAttribute('part') === 'label icon' && d.part !== d.classList, 'part');"
        "const aborted = AbortSignal.abort('why'); check(aborted.aborted && aborted.reason === 'why', 'abort');"
        "error = null; try { aborted.throwIfAborted(); } catch (e) { error = e; } check(error === 'why', 'throwIfAborted');"
        "check(AbortSignal.abort().reason.name === 'AbortError', 'abort error');"
        "const fresh = new Document(); check(fresh instanceof Document && fresh !== document &&"
        " fresh.documentElement === null, 'new Document');"
        "const created = document.createEvent('CustomEvent'); check(created instanceof CustomEvent && created.type === '',"
        " 'createEvent');error = null; try { document.createEvent('Nonsense'); } catch (e) { error = e; }"
        "check(error instanceof DOMException && error.name === 'NotSupportedError', 'unknown event');"));
}

TEST_CASE("a node's navigation reads the same objects whether or not their wrappers exist yet") {
    Page page("<body><div id=d><p>a</p><p>b</p></div></body>");
    // The loop reads each attribute at one place, so the later passes take the fast form, and the first wraps.
    CHECK(page.run("const check = (ok, what) => { if (!ok) throw new Error(what); };"
        "const d = document.getElementById('d');"
        "const walk = (n) => { const seen = []; for (let c = n.firstChild; c !== null; c = c.nextSibling) seen.push(c);"
        " return seen; };const first = walk(d); const again = walk(d);"
        "check(first.length === 2 && first[0] === again[0] && first[1] === again[1], 'same objects');"
        "check(first[0].parentNode === d && first[1].previousSibling === first[0] && d.lastChild === first[1], 'links');"
        "check(first[1].nextSibling === null && d.parentNode.parentNode.parentNode === document && document.parentNode === null, 'null');"
        "first[0].tag = 'kept';"
        "let error = null; try { Node.prototype.firstChild; } catch (e) { error = e; } check(error instanceof TypeError, 'this');"));
    prJsHeapCollect(page.heap);
    CHECK(page.run("for (let i = 0; i < 3; ++i) if (document.getElementById('d').firstChild.tag !== 'kept')"
        " throw new Error('state');"));
}

TEST_CASE("a target whose wrapper was freed with state is dropped, which the DOM must not give script again") {
    Page page("<body></body>");
    // C holds each node, as pending work could, but holds no tree for script.
    CHECK(page.run("globalThis.plain = document.createElement('div'); globalThis.marked = document.createElement('div');"
        "marked.marker = 1; globalThis.inDocument = document.body.appendChild(document.createElement('p'));"
        "inDocument.marker = 2;"));
    PrDomNode* nodes[3] = {};
    const char* names[3] = {"plain", "marked", "inDocument"};
    uint32_t scope = prJsScopeBegin(page.heap);
    for (uint32_t i = 0; i < 3; ++i) {
        PrJsValue value = prJsUndefined();
        REQUIRE(prJsValueProperty(page.realm, prJsObjectValue(prJsRealmGlobal(page.realm)), names[i], &value));
        nodes[i] = prDomJsNodeFromValue(value);
        REQUIRE(nodes[i] != nullptr);
        prDomNodeRetain(nodes[i]);
    }
    prJsScopeEnd(page.heap, scope);
    CHECK(page.run("globalThis.plain = null; globalThis.marked = null; globalThis.inDocument = null;"));
    prJsHeapCollect(page.heap);
    // A wrapper without state may be made again, and a node of a tree that something holds keeps its wrapper.
    CHECK(!prDomJsTargetDropped(prDomNodeAsEventTarget(nodes[0])));
    CHECK(prDomJsTargetDropped(prDomNodeAsEventTarget(nodes[1])));
    CHECK(!prDomJsTargetDropped(prDomNodeAsEventTarget(nodes[2])));
    CHECK(page.run("if (document.body.firstChild.marker !== 2) throw new Error('held');"));
    for (PrDomNode* node : nodes)
        prDomNodeRelease(node);
}
