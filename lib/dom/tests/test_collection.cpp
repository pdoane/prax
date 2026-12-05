#include "dom/src/dom_node.h"

#include "tools/harness/test.h"

using namespace pr_impl;

TEST_CASE("a tag collection follows the tree as it changes, and leaves out what is detached or in a template") {
    PrDomDocument* document = domDocumentCreate(DomDocumentKind_Html);
    PrDomElement* root = domElementCreate(document, PrDomNamespace_Html, PrDomTag_Div, "");
    PrDomElement* nested = domElementCreate(document, PrDomNamespace_Html, PrDomTag_Div, "");
    PrDomElement* sibling = domElementCreate(document, PrDomNamespace_Html, PrDomTag_Div, "");
    PrDomElement* detached = domElementCreate(document, PrDomNamespace_Html, PrDomTag_Div, "");
    PrDomElement* templ = domElementCreate(document, PrDomNamespace_Html, PrDomTag_Template, "");
    domAttach(document, root, nullptr);
    domAttach(root, nested, nullptr);
    domAttach(document, sibling, nullptr);
    domAttach(document, templ, nullptr);
    domAttach(domElementContents(templ), detached, nullptr);
    PrDomDocument* handle = document;
    PrDomHtmlCollection* collection = prDomHtmlCollectionCreateByTagName(prDomDocumentAsNode(handle), "DIV");
    CHECK(prDomHtmlCollectionLength(collection) == 3);
    CHECK(prDomHtmlCollectionElementAt(collection, 0) == root);
    CHECK(prDomHtmlCollectionElementAt(collection, 1) == nested);
    CHECK(prDomHtmlCollectionElementAt(collection, 2) == sibling);
    CHECK(prDomHtmlCollectionElementAt(collection, 3) == nullptr);
    domDetach(nested);
    CHECK(prDomHtmlCollectionLength(collection) == 2);
    CHECK(prDomHtmlCollectionElementAt(collection, 1) == sibling);
    domAttach(document, nested, root);
    CHECK(prDomHtmlCollectionElementAt(collection, 0) == nested);
    PrDomDocument* destination = domDocumentCreate(DomDocumentKind_Html);
    domDetach(root);
    domAdopt(destination, root);
    CHECK(prDomHtmlCollectionLength(collection) == 2);
    prDomHtmlCollectionDestroy(collection);
    prDomHtmlCollectionDestroy(nullptr);
    domNodeRelease(document);
    domNodeRelease(destination);
}

TEST_CASE("a foreign element matches its tag name as written, and a named item is the first in tree order") {
    PrDomDocument* document = domDocumentCreate(DomDocumentKind_Html);
    PrDomDocument* handle = document;
    PrDomElement* html = domElementCreate(document, PrDomNamespace_Html, PrDomTag_Div, "");
    PrDomElement* foreign = domElementCreate(document, PrDomNamespace_Svg, PrDomTag_Unknown, "DIV");
    domAttach(document, html, nullptr);
    domAttach(document, foreign, nullptr);
    domSetAttribute(html, PrDomNamespace_None, "name", "match");
    domSetAttribute(foreign, PrDomNamespace_None, "id", "match");
    domSetAttribute(foreign, PrDomNamespace_None, "name", "foreign-name");
    char requested[] = "DIV";
    PrDomHtmlCollection* upper = prDomHtmlCollectionCreateByTagName(prDomDocumentAsNode(handle), PrStringView{requested, 3});
    requested[0] = 'x';
    PrDomHtmlCollection* lower = prDomHtmlCollectionCreateByTagName(prDomDocumentAsNode(handle), "div");
    PrDomHtmlCollection* all = prDomHtmlCollectionCreateByTagName(prDomDocumentAsNode(handle), "*");
    PrDomHtmlCollection* empty = prDomHtmlCollectionCreateByTagName(prDomDocumentAsNode(handle), "");
    CHECK(prDomHtmlCollectionLength(upper) == 2);
    CHECK(prDomHtmlCollectionLength(lower) == 1);
    CHECK(prDomHtmlCollectionLength(all) == 2);
    CHECK(prDomHtmlCollectionLength(empty) == 0);
    CHECK(prDomHtmlCollectionNamedItem(all, "match") == html);
    CHECK(prDomHtmlCollectionNamedItem(all, "foreign-name") == nullptr);
    CHECK(prDomHtmlCollectionNamedItem(all, "") == nullptr);
    domSetAttribute(html, PrDomNamespace_None, "name", "changed");
    CHECK(prDomHtmlCollectionNamedItem(all, "match") == foreign);
    CHECK(prDomHtmlCollectionNamedItem(lower, "match") == nullptr);
    prDomHtmlCollectionDestroy(upper);
    prDomHtmlCollectionDestroy(lower);
    prDomHtmlCollectionDestroy(all);
    prDomHtmlCollectionDestroy(empty);
    domNodeRelease(document);
}

TEST_CASE("a namespaced tag collection matches the namespace and the local name, either of which * matches any of") {
    PrDomDocument* document = domDocumentCreate(DomDocumentKind_Html);
    PrDomNode* root = prDomDocumentAsNode(document);
    PrDomElement* html = domElementCreate(document, PrDomNamespace_Html, PrDomTag_Div, "");
    PrDomElement* svg = domElementCreate(document, PrDomNamespace_Svg, PrDomTag_Unknown, "DIV");
    PrDomElement* none = domElementCreate(document, PrDomNamespace_None, PrDomTag_Unknown, "div");
    domAttach(document, html, nullptr);
    domAttach(document, svg, nullptr);
    domAttach(document, none, nullptr);
    struct Case {
        PrStringView space;
        PrStringView localName;
        uint32_t length;
        PrDomElement* first;
    };
    const Case cases[] = {
        {"http://www.w3.org/1999/xhtml", "div", 1, html},
        {"http://www.w3.org/1999/xhtml", "DIV", 0, nullptr},     // the local name matches as written
        {"http://www.w3.org/2000/svg", "DIV", 1, svg},
        {"*", "div", 2, html},
        {"http://www.w3.org/2000/svg", "*", 1, svg},
        {"*", "*", 3, html},
        {{}, "div", 1, none},                                    // the null view names no namespace
        {"", "div", 1, none},                                    // and so does the empty string
    };
    for (const Case& c : cases) {
        PrDomHtmlCollection* collection = prDomHtmlCollectionCreateByTagNameNs(root, c.space, c.localName);
        CHECK(prDomHtmlCollectionLength(collection) == c.length);
        CHECK(prDomHtmlCollectionElementAt(collection, 0) == c.first);
        prDomHtmlCollectionDestroy(collection);
    }
    domNodeRelease(document);
}

TEST_CASE("a token list reads a value short enough to be held inline, and toggles by it") {
    PrDomDocument* document = domDocumentCreate(DomDocumentKind_Html);
    PrDomElement* element = domElementCreate(document, PrDomNamespace_Html, PrDomTag_Div, "");
    domSetAttribute(element, PrDomNamespace_None, "class", "a b");
    PrDomTokenList* list = prDomTokenListCreate(element, "class", nullptr);
    bool on = false;
    const bool yes = true;
    const bool no = false;
    CHECK(prDomTokenListToggle(list, "a", &yes, &on) == PrStatus_Ok);
    CHECK(on);
    CHECK(domAttributeValue(element, "class") == "a b");
    CHECK(prDomTokenListToggle(list, "c", nullptr, &on) == PrStatus_Ok);
    CHECK(on);
    CHECK(domAttributeValue(element, "class") == "a b c");
    CHECK(prDomTokenListToggle(list, "a", &no, &on) == PrStatus_Ok);
    CHECK(!on);
    CHECK(domAttributeValue(element, "class") == "b c");
    prDomTokenListDestroy(list);
    domNodeRelease(document);
}
