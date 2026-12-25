// The top layer of a document (css-position-4/#top-layer), through the public functions that a language changes it
// with, and the reports of its changes to the document's subscribers.

#include "pr/dom.h"
#include "pr/string.h"

#include "dom/src/dom_element_state.h"
#include "dom/src/dom_hooks.h"
#include "dom/src/dom_node.h"
#include "dom/src/dom_top_layer.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// A document whose root holds three elements, `a`, `b` and `c`, and a fourth, `loose`, that is not in it. The fixture
// counts the reports of changes to the top layer, by element.
struct Layered {
    PrDomDocument* document;
    PrDomElement* root;
    PrDomElement* a;
    PrDomElement* b;
    PrDomElement* c;
    PrDomElement* loose;
    uint32_t reports[4];
};

constexpr DomDocumentHooks kHooks = {
    .topLayerChanged = [](void* PR_NULLABLE context, PrDomElement* element) {
        Layered* l = static_cast<Layered*>(context);
        PrDomElement* elements[] = {l->a, l->b, l->c, l->loose};
        for (uint32_t i = 0; i < 4; ++i)
            l->reports[i] += elements[i] == element ? 1 : 0;
    },
};

void makeLayered(Layered* l) {
    l->document = domDocumentCreate(DomDocumentKind_Html);
    l->root = domElementCreate(l->document, PrDomNamespace_Html, PrDomTag_Html, "");
    domAttach(l->document, l->root, nullptr);
    PrDomElement** made[] = {&l->a, &l->b, &l->c};
    for (PrDomElement** element : made)
        REQUIRE(prDomNodeAppendElement(l->root, "div", nullptr, element) == PrStatus_Ok);
    l->loose = domElementCreate(l->document, PrDomNamespace_Html, PrDomTag_Div, "");
    domNodeRetain(l->loose);
    REQUIRE(domDocumentSubscribe(l->document, &kHooks, l));
}

void freeLayered(Layered* l) {
    domNodeRelease(l->loose);
    domNodeRelease(l->document);
}

// Returns the document's top layer as a string of the names of `a`, `b` and `c`, bottom first.
String layerOf(const Layered* l) {
    uint32_t count = 0;
    PrDomElement* const* layer = prDomDocumentTopLayer(l->document, &count);
    String out;
    for (uint32_t i = 0; i < count; ++i) {
        if (layer[i] == l->a)
            out.append('a');
        else if (layer[i] == l->b)
            out.append('b');
        else
            out.append(layer[i] == l->c ? 'c' : '?');
    }
    return out;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("top layer: added elements render in the order of their adding, the last on top") {
    Layered layered{};
    Layered* l = &layered;
    makeLayered(l);
    CHECK(layerOf(l) == "");
    CHECK(prDomElementAddToTopLayer(l->b) == PrStatus_Ok);
    CHECK(prDomElementAddToTopLayer(l->a) == PrStatus_Ok);
    CHECK(layerOf(l) == "ba");
    CHECK(prDomElementInTopLayer(l->a));
    CHECK(prDomElementInTopLayer(l->b));
    CHECK(!prDomElementInTopLayer(l->c));
    CHECK(l->reports[0] == 1);
    CHECK(l->reports[1] == 1);
    freeLayered(l);
}

TEST_CASE("top layer: an element that is not connected, or that is in the top layer, is not added") {
    Layered layered{};
    Layered* l = &layered;
    makeLayered(l);
    CHECK(prDomElementAddToTopLayer(l->loose) == PrStatus_InvalidState);
    CHECK(prDomElementAddToTopLayer(l->a) == PrStatus_Ok);
    CHECK(prDomElementAddToTopLayer(l->b) == PrStatus_Ok);
    CHECK(prDomElementAddToTopLayer(l->a) == PrStatus_InvalidState);
    CHECK(layerOf(l) == "ab");
    CHECK(l->reports[0] == 1);
    CHECK(l->reports[3] == 0);
    freeLayered(l);
}

TEST_CASE("top layer: an element pending removal stays in the list, and adding it again moves it to the top") {
    Layered layered{};
    Layered* l = &layered;
    makeLayered(l);
    CHECK(prDomElementAddToTopLayer(l->a) == PrStatus_Ok);
    CHECK(prDomElementAddToTopLayer(l->b) == PrStatus_Ok);
    CHECK(prDomElementRequestTopLayerRemoval(l->a) == PrStatus_Ok);
    CHECK(layerOf(l) == "ab");
    CHECK(!prDomElementInTopLayer(l->a));
    CHECK(l->reports[0] == 2);
    // A second request, or a request for an element that is not there, changes nothing.
    CHECK(prDomElementRequestTopLayerRemoval(l->a) == PrStatus_InvalidState);
    CHECK(prDomElementRequestTopLayerRemoval(l->c) == PrStatus_InvalidState);
    CHECK(l->reports[0] == 2);
    CHECK(prDomElementAddToTopLayer(l->a) == PrStatus_Ok);
    CHECK(layerOf(l) == "ba");
    CHECK(prDomElementInTopLayer(l->a));
    CHECK(l->reports[0] == 3);
    freeLayered(l);
}

TEST_CASE("top layer: removing at once takes an element out whether its removal is pending or not") {
    Layered layered{};
    Layered* l = &layered;
    makeLayered(l);
    CHECK(prDomElementAddToTopLayer(l->a) == PrStatus_Ok);
    CHECK(prDomElementAddToTopLayer(l->b) == PrStatus_Ok);
    CHECK(prDomElementAddToTopLayer(l->c) == PrStatus_Ok);
    CHECK(prDomElementRequestTopLayerRemoval(l->b) == PrStatus_Ok);
    CHECK(prDomElementRemoveFromTopLayer(l->b) == PrStatus_Ok);
    CHECK(prDomElementRemoveFromTopLayer(l->c) == PrStatus_Ok);
    CHECK(layerOf(l) == "a");
    CHECK(prDomElementRemoveFromTopLayer(l->c) == PrStatus_InvalidState);
    CHECK(l->reports[1] == 3);
    CHECK(l->reports[2] == 2);
    // The element that was pending removal is added as any other.
    CHECK(prDomElementAddToTopLayer(l->b) == PrStatus_Ok);
    CHECK(layerOf(l) == "ab");
    freeLayered(l);
}

TEST_CASE("top layer: an element that leaves its document leaves the top layer at once") {
    Layered layered{};
    Layered* l = &layered;
    makeLayered(l);
    CHECK(prDomElementAddToTopLayer(l->a) == PrStatus_Ok);
    CHECK(prDomElementAddToTopLayer(l->b) == PrStatus_Ok);
    CHECK(prDomElementRequestTopLayerRemoval(l->b) == PrStatus_Ok);
    domNodeRetain(l->a);
    domNodeRetain(l->b);
    domRemove(l->a);
    domRemove(l->b);
    CHECK(layerOf(l) == "");
    CHECK(!prDomElementInTopLayer(l->a));
    CHECK(prDomElementAddToTopLayer(l->a) == PrStatus_InvalidState);
    domNodeRelease(l->a);
    domNodeRelease(l->b);
    freeLayered(l);
}

TEST_CASE("top layer: the topmost modal dialog blocks every node of its document outside its flat subtree") {
    Layered layered{};
    Layered* l = &layered;
    makeLayered(l);
    PrDomElement* first = nullptr;
    PrDomElement* second = nullptr;
    PrDomElement* inner = nullptr;
    REQUIRE(prDomNodeAppendElement(l->root, "dialog", nullptr, &first) == PrStatus_Ok);
    REQUIRE(prDomNodeAppendElement(l->root, "dialog", nullptr, &second) == PrStatus_Ok);
    REQUIRE(prDomNodeAppendElement(second, "span", nullptr, &inner) == PrStatus_Ok);
    // A dialog that is not modal blocks nothing, nor does an element of another kind.
    CHECK(prDomElementAddToTopLayer(first) == PrStatus_Ok);
    CHECK(prDomElementAddToTopLayer(l->a) == PrStatus_Ok);
    CHECK(domModalBlocker(l->document) == nullptr);
    CHECK(!domBlockedBy(domModalBlocker(l->document), l->b));
    domElementState(first)->modal = true;
    CHECK(domModalBlocker(l->document) == first);
    CHECK(domBlockedBy(first, l->root));
    CHECK(domBlockedBy(first, l->a));
    CHECK(!domBlockedBy(first, first));
    // The topmost modal dialog blocks the one beneath it.
    domElementState(second)->modal = true;
    CHECK(prDomElementAddToTopLayer(second) == PrStatus_Ok);
    CHECK(domModalBlocker(l->document) == second);
    CHECK(domBlockedBy(second, first));
    CHECK(!domBlockedBy(second, inner));
    CHECK(prDomElementRemoveFromTopLayer(second) == PrStatus_Ok);
    CHECK(domModalBlocker(l->document) == first);
    freeLayered(l);
}
