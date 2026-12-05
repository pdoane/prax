#include "pr/css.h"
#include "pr/dom_xml.h"
#include "pr/string.h"
#include "pr/svg.h"
#include "pr/svg_dom.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

using namespace pr;

namespace {

// A standalone SVG document of `body`, whose elements a test finds by ID.
struct Document {
    PrDomDocument* document;

    explicit Document(const char* body) {
        String source = format("<svg xmlns='http://www.w3.org/2000/svg' width='200' height='100'>{}</svg>", body);
        document = prDomParseXml(source, "image/svg+xml", nullptr);
        REQUIRE(document != nullptr);
        prCssEnable(document);
        prSvgEnable(document);
    }

    ~Document() { prDomDocumentRelease(document); }

    PrSvgElement* byId(const char* id) {
        PrDomElement* element = prDomNodeGetElementById(prDomDocumentAsNode(document), id);
        REQUIRE(element != nullptr);
        return prSvgElementQuery(prDomElementAsEventTarget(element));
    }

    String attribute(const char* id, const char* name) {
        PrStringView value = prDomElementGetAttribute(prSvgElementAsElement(byId(id)), name);
        return value.data != nullptr ? String(value) : String("(null)");
    }
};

String takeString(PrRawString text) {
    String value(prRawStringView(&text));
    prRawStringReset(&text);
    return value;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("svg dom: a length reflects its attribute, converts between units, and its animated value is read only") {
    Document d("<rect id='r' width='2in'/>");
    PrSvgDomValue* width = prSvgDomValueCreateReflecting(d.byId("r"), PrSvgAttribute_Width, PrSvgDomKind_Length, false);
    CHECK(prSvgDomValueUnitType(width) == 8);
    CHECK(prSvgDomValueResolved(width) == doctest::Approx(192));
    CHECK(prSvgDomValueConvertToSpecifiedUnits(width, 5) == PrStatus_Ok);
    CHECK(d.attribute("r", "width") == "192px");
    CHECK(prSvgDomValueSetInSpecifiedUnits(width, 10) == PrStatus_Ok);
    CHECK(takeString(prSvgDomValueAsString(width)) == "10px");
    CHECK(prSvgDomValueSetAsString(width, "bad") == PrStatus_Syntax);
    CHECK(prSvgDomValueNewSpecifiedUnits(width, 99, 1) == PrStatus_NotSupported);
    PrSvgDomValue* animated = prSvgDomValueCreateReflecting(d.byId("r"), PrSvgAttribute_Width, PrSvgDomKind_Length, true);
    CHECK(prSvgDomValueIsReadOnly(animated));
    CHECK(prSvgDomValueSetResolved(animated, 1) == PrStatus_ReadOnly);
    prSvgDomValueRelease(animated);
    prSvgDomValueRelease(width);
}

TEST_CASE("svg dom: a list's item is the same value while it lives, and a removed item is detached with its value") {
    Document d("<text id='t' x='1 2 3'/>");
    PrSvgDomList* list = prSvgDomListCreate(d.byId("t"), PrSvgAttribute_X, PrSvgDomKind_Length, false);
    REQUIRE(prSvgDomListLength(list) == 3);
    PrSvgDomValue* second = nullptr;
    PrSvgDomValue* again = nullptr;
    REQUIRE(prSvgDomListItem(list, 1, &second) == PrStatus_Ok);
    REQUIRE(prSvgDomListItem(list, 1, &again) == PrStatus_Ok);
    CHECK(second == again);
    prSvgDomValueRelease(again);
    CHECK(prSvgDomValueSetResolved(second, 5) == PrStatus_Ok);
    CHECK(d.attribute("t", "x") == "1 5 3");
    PrSvgDomValue* removed = nullptr;
    REQUIRE(prSvgDomListRemove(list, 1, &removed) == PrStatus_Ok);
    CHECK(removed == second);
    CHECK(d.attribute("t", "x") == "1 3");
    CHECK(prSvgDomValueResolved(second) == doctest::Approx(5));
    CHECK(prSvgDomValueSetResolved(second, 7) == PrStatus_Ok);
    CHECK(d.attribute("t", "x") == "1 3");
    prSvgDomValueRelease(removed);
    // A detached value goes in itself, and an item of a list goes in as a copy.
    PrSvgDomValue* appended = nullptr;
    REQUIRE(prSvgDomListAppend(list, second, &appended) == PrStatus_Ok);
    CHECK(appended == second);
    CHECK(d.attribute("t", "x") == "1 3 7");
    PrSvgDomValue* copy = nullptr;
    REQUIRE(prSvgDomListInsert(list, appended, 0, &copy) == PrStatus_Ok);
    CHECK(copy != appended);
    CHECK(d.attribute("t", "x") == "7 1 3 7");
    prSvgDomValueRelease(copy);
    prSvgDomValueRelease(appended);
    prSvgDomValueRelease(second);
    // A change to the attribute reaches the list at its next use.
    prDomElementSetAttribute(prSvgElementAsElement(d.byId("t")), "x", "9");
    CHECK(prSvgDomListLength(list) == 1);
    prSvgDomListRelease(list);
}

TEST_CASE("svg dom: a point list's DOMPoint reflects its item, and a transform list consolidates into one matrix") {
    Document d("<polygon id='p' points='0,0 10,5'/><g id='g' transform='translate(5) scale(2)'/>");
    PrSvgDomList* points = prSvgDomListCreate(d.byId("p"), PrSvgAttribute_Points, PrSvgDomKind_Point, false);
    PrSvgDomValue* point = nullptr;
    REQUIRE(prSvgDomListItem(points, 1, &point) == PrStatus_Ok);
    PrDomReflected* reflected = prSvgDomValueReflected(point);
    CHECK(prSvgDomValueOfReflected(reflected) == point);
    reflected->reflection->read(reflected);
    CHECK(reflected->value.point.x == doctest::Approx(10));
    reflected->value.point.y = 7;
    CHECK(reflected->reflection->write(reflected) == PrStatus_Ok);
    CHECK(d.attribute("p", "points") == "0,0 10,7");
    prSvgDomValueRelease(point);
    prSvgDomListRelease(points);
    PrSvgDomList* transforms = prSvgDomListCreate(d.byId("g"), PrSvgAttribute_Transform, PrSvgDomKind_Transform, false);
    PrSvgDomValue* product = nullptr;
    REQUIRE(prSvgDomListConsolidate(transforms, &product) == PrStatus_Ok);
    REQUIRE(product != nullptr);
    CHECK(prSvgDomListLength(transforms) == 1);
    PrSvgDomItem item = prSvgDomValueGet(product);
    CHECK(item.transform.type == PrSvgTransformType_Matrix);
    prSvgDomValueRelease(product);
    prSvgDomListRelease(transforms);
}

TEST_CASE("svg dom: a string list changes its attribute, and an animated list and rect are read only") {
    Document d("<g id='g' systemLanguage='en, fr'/><svg id='s' viewBox='1 2 3 4'/>");
    PrSvgDomList* languages = prSvgDomListCreate(d.byId("g"), PrSvgAttribute_SystemLanguage, PrSvgDomKind_String, false);
    REQUIRE(prSvgDomListLength(languages) == 2);
    CHECK(prSvgDomListAppendString(languages, "de") == PrStatus_Ok);
    PrRawString removed = prRawStringNull();
    CHECK(prSvgDomListRemoveString(languages, 0, &removed) == PrStatus_Ok);
    CHECK(takeString(removed) == "en");
    PrStringView first = {};
    REQUIRE(prSvgDomListString(languages, 0, &first) == PrStatus_Ok);
    CHECK(String(first) == "fr");
    CHECK(prSvgDomListString(languages, 9, &first) == PrStatus_OutOfRange);
    prSvgDomListRelease(languages);
    PrDomReflected* view = prSvgDomReflectRect(d.byId("s"), PrSvgAttribute_ViewBox, true);
    view->reflection->read(view);
    CHECK(view->value.rect.width == doctest::Approx(3));
    CHECK(view->reflection->write(view) == PrStatus_ReadOnly);
    view->reflection->release(view);
}
