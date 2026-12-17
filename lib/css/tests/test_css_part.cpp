// Shadow parts: the part and exportparts attributes, and the names under which each shadow root's part element map
// holds an element.

#include "pr/dom.h"
#include "pr/string.h"

#include "css/src/css_part.h"
#include "dom/src/dom_node.h"
#include "dom/src/dom_node_leaves.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// Returns the mappings of an exportparts value, each as "inner:outer", joined by spaces.
String mappings(PrStringView value) {
    String out;
    cssEachPartMapping(value, [&](const CssPartMapping& mapping) {
        if (!out.isEmpty())
            out.append(' ');
        out.append(mapping.inner);
        out.append(':');
        out.append(mapping.outer);
    });
    return out;
}

// A document with a chain of shadow hosts, each in the shadow tree of the one before it.
struct PartDocument {
    PrDomDocument* document = prDomDocumentCreate();
    PrDomNode* body = nullptr;

    PartDocument() { body = prDomElementAsNode(add(prDomDocumentAsNode(document), "html")); }

    ~PartDocument() { prDomDocumentRelease(document); }

    // Appends an HTML element named `name` to `parent`, with the attribute `attribute` set to `value` if it is given.
    PrDomElement* add(PrDomNode* parent, const char* name, const char* attribute = nullptr, const char* value = "") {
        PrDomElement* element = nullptr;
        REQUIRE(prDomElementCreateNs(document, "http://www.w3.org/1999/xhtml", name, nullptr, &element) == PrStatus_Ok);
        REQUIRE(prDomNodeAppendChild(parent, prDomElementAsNode(element)) == PrStatus_Ok);
        if (attribute != nullptr)
            prDomElementSetAttribute(element, attribute, value);
        return element;
    }

    // Attaches an open shadow root to `host`.
    PrDomNode* shadow(PrDomElement* host) {
        PrDomShadowRootInit init = prDomShadowRootInitDefault(PrDomShadowRootMode_Open);
        PrDomShadowRoot* root = nullptr;
        REQUIRE(prDomElementAttachShadow(host, &init, &root) == PrStatus_Ok);
        return prDomShadowRootAsNode(root);
    }
};

// Returns the scopes of `element` (cssEachPartScope), each as the host's id followed by its names in brackets, joined
// by spaces.
String scopes(const PrDomElement* element) {
    RawArray<PrStringView> names;
    String out;
    cssEachPartScope(element, &names, [&](const PrDomElement* host, uint32_t first, uint32_t count) {
        if (!out.isEmpty())
            out.append(' ');
        out.append(domElementId(host));
        out.append('[');
        for (uint32_t i = 0; i < count; ++i) {
            if (i != 0)
                out.append(' ');
            out.append(names.data[first + i]);
        }
        out.append(']');
    });
    names.reset();
    return out;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("an exportparts value is a comma-separated list of part mappings, skipping those that are not valid") {
    CHECK(mappings("a") == "a:a");
    CHECK(mappings(" a , b:c,d : e ") == "a:a b:c d:e");
    // A mapping is one name or two separated by a colon, and nothing else.
    CHECK(mappings("a b, c:d:e, :f, g:, ,h") == "h:h");
    CHECK(mappings("a:b c") == "");
    // A pseudo-element's name begins with colons, which the rules for parsing a part mapping do not take.
    CHECK(mappings("::before: x") == "");
    CHECK(mappings("") == "");
}

TEST_CASE("a part is held under its part names in its tree's map, and under the names its hosts export it as") {
    PartDocument d;
    PrDomElement* outer = d.add(d.body, "div", "id", "outer");
    PrDomNode* outerTree = d.shadow(outer);
    PrDomElement* middle = d.add(outerTree, "div", "id", "middle");
    prDomElementSetAttribute(middle, "exportparts", "a: x, b, a : y, c: z");
    PrDomNode* middleTree = d.shadow(middle);
    PrDomElement* inner = d.add(middleTree, "div", "id", "inner");
    prDomElementSetAttribute(inner, "exportparts", "p:a, q:b");
    PrDomNode* innerTree = d.shadow(inner);
    PrDomElement* part = d.add(innerTree, "span", "part", " p  q p ");

    CHECK(scopes(part) == "inner[p q] middle[a b] outer[x b y]");
    // A name that no host forwards ends the walk.
    prDomElementSetAttribute(part, "part", "q");
    CHECK(scopes(part) == "inner[q] middle[b] outer[b]");
    prDomElementSetAttribute(inner, "exportparts", "p:a");
    CHECK(scopes(part) == "inner[q]");
    prDomElementRemoveAttribute(part, "part");
    CHECK(scopes(part) == "");
    // An element of the document's tree is no part.
    PrDomElement* light = d.add(d.body, "span", "part", "p");
    CHECK(scopes(light) == "");
    // A host's own part names are those of its own tree, not of the parts it exports.
    prDomElementSetAttribute(inner, "part", "r");
    CHECK(scopes(inner) == "middle[r]");
}
