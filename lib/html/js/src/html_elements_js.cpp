// HTML's elements in lib/js (html_elements_js.h). An element's dataset is a view of the element, the same object at
// each read, whose named properties are the element's custom data attributes.

#include "html/js/src/html_elements_js.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/count_of.h"
#include "pr/css_js.h"
#include "pr/dom_reflect_js.h"
#include "pr/dom_tag.h"
#include "pr/html_forms.h"
#include "pr/html_table.h"
#include "pr/js_binding.h"
#include "pr/raw_string.h"
#include "pr/webidl_js.h"
#include "pr/webidl_js_binding.h"

#include "html/js/src/html_custom_elements_js.h"
#include "html/js/src/html_forms_js.h"
#include "html/js/src/html_media_js.h"
#include "html/js/src/html_reflect_js.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace pr;

namespace {

HtmlJsRealm* realmOf(void* PR_NULLABLE context) {
    return static_cast<HtmlJsRealm*>(context);
}

PrJsValue text(PrJsRealm* realm, PrStringView value) {
    return prJsString(prJsRealmHeap(realm), value);
}

PrHtmlElement* PR_NULLABLE thisHtmlElement(HtmlJsRealm* realm, PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &realm->engine->classes[HtmlJsClass_Element]);
    return handle != nullptr ? prHtmlElementQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
}

// A string member that converts null to the empty string ([LegacyNullToEmptyString]).
bool legacyNullToEmpty(PrJsRealm* realm, PrJsValue value, PrStringView* out) {
    *out = "";
    return prJsValueIsNull(value) || prJsValueToString(realm, value, out);
}

// ---------------------------------------------------------------------------------------------------------------------
// HTMLOrSVGElement (html/#htmlorsvgelement) and DOMStringMap (html/#domstringmap)

// A dataset's handle, which holds a reference to its element.
struct Dataset {
    PrDomElement* element;
};

Dataset* datasetOf(void* handle) {
    return static_cast<Dataset*>(handle);
}

bool datasetNamed(PrJsRealm* realm, void* handle, PrStringView name, PrJsValue* out) {
    PrStringView value = prHtmlDatasetGet(datasetOf(handle)->element, name);
    if (value.data == nullptr)
        return false;
    *out = text(realm, value);
    return true;
}

void datasetNames(PrJsRealm* realm, void* handle, PrJsNameFn add, void* PR_NULLABLE context) {
    (void)realm;
    const PrDomElement* element = datasetOf(handle)->element;
    RawArray<PrRawString> names{};
    names.resize(prHtmlDatasetNames(element, nullptr, 0));
    prHtmlDatasetNames(element, names.data, names.count);
    for (uint32_t i = 0; i < names.count; ++i) {
        add(context, prRawStringView(&names.data[i]));
        prRawStringReset(&names.data[i]);
    }
    names.reset();
}

bool datasetNamedSet(PrJsRealm* realm, void* handle, PrStringView name, PrJsValue value) {
    PrStringView item = {};
    if (!prJsValueToString(realm, value, &item))
        return false;
    switch (prHtmlDatasetSet(datasetOf(handle)->element, name, item)) {
        case PrStatus_Ok:
            return true;
        case PrStatus_Syntax:
            return prWebIdlJsThrow(realm, "SyntaxError", "A hyphen comes before a lowercase letter in the name");
        default:
            return prWebIdlJsThrow(realm, "InvalidCharacterError", "The name is no attribute's name");
    }
}

bool datasetNamedDelete(PrJsRealm* realm, void* handle, PrStringView name) {
    (void)realm;
    prHtmlDatasetDelete(datasetOf(handle)->element, name);
    return true;
}

constexpr PrJsHostClass kDatasetClass = {
    .name = "DOMStringMap",
    .releaseFn = [](void* handle) {
        prDomEventTargetRelease(prDomElementAsEventTarget(datasetOf(handle)->element));
        prMemoryFree(handle);
    },
    .rootFn = [](void* handle) { return prDomJsNodeRoot(prDomElementAsNode(datasetOf(handle)->element)); },
    .namedFn = datasetNamed,
    .namesFn = datasetNames,
    .namedSetFn = datasetNamedSet,
    .namedDeleteFn = datasetNamedDelete,
    .namedFlags = PrJsNamedFlag_OverrideBuiltIns,
};

// dataset (html/#dom-dataset), the same object at each read, of an HTML, SVG or MathML element.
bool dataset(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomElement* element = jsReflectElement(call);
    if (element == nullptr)
        return false;
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    PrJsValue value = jsSameObject(wrapper, kHtmlJsElementDataset, [&](PrJsRealm* home) {
        Dataset* map = allocZeroed<Dataset>();
        map->element = element;
        prDomEventTargetRetain(prDomElementAsEventTarget(element));
        return prJsObjectValue(prJsWrap(home, &kDatasetClass, map));
    });
    return prJsCallReturn(call, value);
}

bool tabIndex(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomElement* element = jsReflectElement(call);
    return element != nullptr && prJsCallReturn(call, prJsNumber(prHtmlTabIndex(element)));
}

bool setTabIndex(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomElement* element = jsReflectElement(call);
    int32_t value = 0;
    if (element == nullptr || !prJsValueToInt32(prJsCallRealm(call), prJsCallArg(call, 0), &value))
        return false;
    prHtmlSetTabIndex(element, value);
    return true;
}

// focus(options) (html/#dom-focus): the members of FocusOptions, read in order.
bool focus(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrDomElement* element = jsReflectElement(call);
    if (element == nullptr)
        return false;
    PrHtmlFocusOptions options = prHtmlFocusOptionsDefault();
    PrJsValue dictionary = prJsCallArg(call, 0);
    if (prJsValueObject(dictionary) == nullptr && !prJsValueIsUndefined(dictionary) && !prJsValueIsNull(dictionary))
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "The options are not a dictionary");
    if (prJsValueObject(dictionary) != nullptr) {
        PrJsValue visible = prJsUndefined();
        PrJsValue preventScroll = prJsUndefined();
        if (!prJsValueProperty(realm, dictionary, "focusVisible", &visible) ||
                !prJsValueProperty(realm, dictionary, "preventScroll", &preventScroll))
            return false;
        options.hasFocusVisible = !prJsValueIsUndefined(visible);
        options.focusVisible = prJsValueToBoolean(visible);
        options.preventScroll = prJsValueToBoolean(preventScroll);
    }
    prHtmlFocus(element, &options);
    return true;
}

bool blur(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomElement* element = jsReflectElement(call);
    if (element == nullptr)
        return false;
    prHtmlBlur(element);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// HTMLElement (html/#htmlelement)

bool click(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlElement* element = thisHtmlElement(realmOf(context), call);
    if (element == nullptr)
        return false;
    prHtmlElementClick(element);
    return true;
}

// contentEditable (html/#dom-contenteditable), whose setter takes only its keywords.
bool contentEditable(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlElement* element = thisHtmlElement(realmOf(context), call);
    return element != nullptr && prJsCallReturn(call,
        text(prJsCallRealm(call), prHtmlContentEditableKeyword(prHtmlElementContentEditable(element))));
}

bool setContentEditable(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrHtmlElement* element = thisHtmlElement(realmOf(context), call);
    PrStringView value = {};
    if (element == nullptr || !prJsValueToString(realm, prJsCallArg(call, 0), &value))
        return false;
    PrHtmlContentEditable state = PrHtmlContentEditable_Inherit;
    if (!prHtmlContentEditableFromKeyword(value, &state))
        return prWebIdlJsThrow(realm, "SyntaxError", "contentEditable is true, false, plaintext-only or inherit");
    prHtmlElementSetContentEditable(element, state);
    return true;
}

bool isContentEditable(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlElement* element = thisHtmlElement(realmOf(context), call);
    return element != nullptr && prJsCallReturn(call, prJsBool(prHtmlElementIsContentEditable(element)));
}

bool draggable(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlElement* element = thisHtmlElement(realmOf(context), call);
    return element != nullptr && prJsCallReturn(call, prJsBool(prHtmlElementDraggable(element)));
}

bool setDraggable(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlElement* element = thisHtmlElement(realmOf(context), call);
    if (element == nullptr)
        return false;
    prHtmlElementSetDraggable(element, prJsValueToBoolean(prJsCallArg(call, 0)));
    return true;
}

// innerText (html/#dom-innertext) and outerText (html/#dom-outertext), whose setters take null as the empty string.
bool innerText(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlElement* element = thisHtmlElement(realmOf(context), call);
    if (element == nullptr)
        return false;
    PrRawString value = prHtmlElementInnerText(element);
    PrJsValue string = text(prJsCallRealm(call), prRawStringView(&value));
    prRawStringReset(&value);
    return prJsCallReturn(call, string);
}

bool setInnerText(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlElement* element = thisHtmlElement(realmOf(context), call);
    PrStringView value = {};
    if (element == nullptr || !legacyNullToEmpty(prJsCallRealm(call), prJsCallArg(call, 0), &value))
        return false;
    prHtmlElementSetInnerText(element, value);
    return true;
}

bool setOuterText(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrHtmlElement* element = thisHtmlElement(realmOf(context), call);
    PrStringView value = {};
    if (element == nullptr || !legacyNullToEmpty(realm, prJsCallArg(call, 0), &value))
        return false;
    if (prHtmlElementSetOuterText(element, value) != PrStatus_Ok)
        return prWebIdlJsThrow(realm, "NoModificationAllowedError", "The element has no parent");
    return true;
}

// dir (html/#dom-dir), limited to ltr, rtl and auto.
bool dir(void* PR_NULLABLE context, PrJsCall* call) {
    constexpr PrStringView kDirs[] = {"", "ltr", "rtl", "auto"};
    PrHtmlElement* element = thisHtmlElement(realmOf(context), call);
    return element != nullptr && prJsCallReturn(call, text(prJsCallRealm(call), kDirs[prHtmlElementDir(element)]));
}

bool setDir(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlElement* element = thisHtmlElement(realmOf(context), call);
    PrStringView value = {};
    if (element == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &value))
        return false;
    prHtmlElementSetDir(element, value);
    return true;
}

// hidden (html/#dom-hidden), a (boolean or unrestricted double or DOMString), which is true, false or "until-found".
bool hidden(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlElement* element = thisHtmlElement(realmOf(context), call);
    if (element == nullptr)
        return false;
    PrHtmlHidden state = prHtmlElementHidden(element);
    if (state == PrHtmlHidden_UntilFound)
        return prJsCallReturn(call, text(prJsCallRealm(call), "until-found"));
    return prJsCallReturn(call, prJsBool(state == PrHtmlHidden_Hidden));
}

bool setHidden(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlElement* element = thisHtmlElement(realmOf(context), call);
    if (element == nullptr)
        return false;
    PrJsValue input = prJsCallArg(call, 0);
    PrHtmlHidden state = prJsValueToBoolean(input) ? PrHtmlHidden_Hidden : PrHtmlHidden_NotHidden;
    if (prJsValueIsString(input) && prAsciiEqualsFold(prJsStringView(input), "until-found"))
        state = PrHtmlHidden_UntilFound;
    prHtmlElementSetHidden(element, state);
    return true;
}

// offsetTop, offsetLeft, offsetWidth and offsetHeight (cssom-view-1/#extensions-to-the-htmlelement-interface).
template <int32_t (*Fn)(PrHtmlElement*)>
bool offset(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlElement* element = thisHtmlElement(realmOf(context), call);
    return element != nullptr && prJsCallReturn(call, prJsNumber(Fn(element)));
}

bool offsetParent(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlElement* element = thisHtmlElement(realm, call);
    if (element == nullptr)
        return false;
    PrDomElement* parent = prHtmlElementOffsetParent(element);
    PrJsValue value = prJsNull();
    if (parent != nullptr)
        value = prJsObjectValue(prDomJsWrap(realm->dom, prDomElementAsEventTarget(parent)));
    return prJsCallReturn(call, value);
}

// ---------------------------------------------------------------------------------------------------------------------
// The interfaces of particular elements (html/#elements-3)

// The DOM's binding of a member's realm, for the token lists and collections that the members make.
struct HtmlDom {
    static PrDomJs* dom(void* PR_NULLABLE context) {
        return realmOf(context)->dom;
    }
};

// The internal values of an element's wrapper at which its interface keeps its [SameObject] collections.
constexpr uint32_t kInternalFirstCollection = kHtmlJsElementInternalCount;
constexpr uint32_t kInternalSecondCollection = kHtmlJsElementInternalCount + 1;

// The element that the call's `this` is, of the interface that `Query` casts to.
template <typename T, T* PR_NULLABLE (*Query)(PrDomEventTarget* PR_NULLABLE)>
T* PR_NULLABLE thisOf(HtmlJsRealm* realm, PrJsCall* call, HtmlJsElement kind) {
    void* handle = prJsCallThisHandle(call, &realm->engine->elements[kind]);
    return handle != nullptr ? Query(static_cast<PrDomEventTarget*>(handle)) : nullptr;
}

PrJsValue elementValue(HtmlJsRealm* realm, PrDomElement* PR_NULLABLE element) {
    if (element == nullptr)
        return prJsNull();
    return prJsObjectValue(prDomJsWrap(realm->dom, prDomElementAsEventTarget(element)));
}

// The same collection at each read, which `make` makes, and the wrapper keeps at `Internal`.
template <uint32_t Internal, typename Make>
bool sameCollection(PrJsCall* call, Make make) {
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    return prJsCallReturn(call, jsSameObject(wrapper, Internal, [&](PrJsRealm* home) {
        return prJsObjectValue(prDomJsWrapHtmlCollection(htmlJsRealmOf(home)->dom, make(), nullptr));
    }));
}

// HTMLTitleElement's text (html/#dom-title-text): its child text content.
bool titleText(void* PR_NULLABLE context, PrJsCall* call) {
    PrDomElement* element = thisOf<PrDomElement, prDomElementQuery>(realmOf(context), call, HtmlJsElement_Title);
    if (element == nullptr)
        return false;
    PrRawString value = prDomNodeChildTextContent(prDomElementAsNode(element));
    PrJsValue string = text(prJsCallRealm(call), prRawStringView(&value));
    prRawStringReset(&value);
    return prJsCallReturn(call, string);
}

bool setTitleText(void* PR_NULLABLE context, PrJsCall* call) {
    PrDomElement* element = thisOf<PrDomElement, prDomElementQuery>(realmOf(context), call, HtmlJsElement_Title);
    PrStringView value = {};
    if (element == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &value))
        return false;
    prDomNodeSetTextContent(prDomElementAsNode(element), value);
    return true;
}

// HTMLMapElement's areas (html/#dom-map-areas) and HTMLDataListElement's options (html/#dom-datalist-options).
bool mapAreas(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlMapElement* map = thisOf<PrHtmlMapElement, prHtmlMapElementQuery>(realm, call, HtmlJsElement_Map);
    return map != nullptr && sameCollection<kInternalFirstCollection>(call, [&] { return prHtmlMapElementAreas(map); });
}

bool dataListOptions(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlDataListElement* list =
        thisOf<PrHtmlDataListElement, prHtmlDataListElementQuery>(realm, call, HtmlJsElement_DataList);
    return list != nullptr &&
        sameCollection<kInternalFirstCollection>(call, [&] { return prHtmlDataListElementOptions(list); });
}

// HTMLTableElement (html/#htmltableelement)

PrHtmlTableElement* PR_NULLABLE thisTable(HtmlJsRealm* realm, PrJsCall* call) {
    return thisOf<PrHtmlTableElement, prHtmlTableElementQuery>(realm, call, HtmlJsElement_Table);
}

// caption, tHead and tFoot, by `Part`.
template <PrHtmlTablePart Part>
bool tablePart(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlTableElement* table = thisTable(realm, call);
    return table != nullptr && prJsCallReturn(call, elementValue(realm, prHtmlTableElementPart(table, Part)));
}

template <PrHtmlTablePart Part>
bool setTablePart(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrHtmlTableElement* table = thisTable(realm, call);
    if (table == nullptr)
        return false;
    PrJsValue input = prJsCallArg(call, 0);
    PrDomElement* element = nullptr;
    if (!prJsValueIsNull(input) && !prJsValueIsUndefined(input)) {
        void* handle = prJsValueHandle(input, &realm->engine->classes[HtmlJsClass_Element]);
        if (handle == nullptr)
            return prJsThrowError(jsRealm, PrJsErrorKind_TypeError, "The value is not an HTML element");
        element = prDomElementQuery(static_cast<PrDomEventTarget*>(handle));
    }
    PrStatus status = prHtmlTableElementSetPart(table, Part, element);
    if (status == PrStatus_WrongType)
        return prJsThrowError(jsRealm, PrJsErrorKind_TypeError, "The element's interface is not the attribute's");
    return status == PrStatus_Ok || webIdlJsThrowStatus(call, status);
}

template <PrHtmlTablePart Part>
bool tableCreatePart(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlTableElement* table = thisTable(realm, call);
    return table != nullptr && prJsCallReturn(call, elementValue(realm, prHtmlTableElementEnsurePart(table, Part)));
}

template <PrHtmlTablePart Part>
bool tableDeletePart(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlTableElement* table = thisTable(realmOf(context), call);
    if (table == nullptr)
        return false;
    prHtmlTableElementDeletePart(table, Part);
    return true;
}

bool tableBodies(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlTableElement* table = thisTable(realm, call);
    return table != nullptr &&
        sameCollection<kInternalFirstCollection>(call, [&] { return prHtmlTableElementTBodies(table); });
}

bool tableCreateBody(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlTableElement* table = thisTable(realm, call);
    return table != nullptr && prJsCallReturn(call, elementValue(realm, prHtmlTableElementAddTBody(table)));
}

bool tableRows(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlTableElement* table = thisTable(realm, call);
    return table != nullptr &&
        sameCollection<kInternalSecondCollection>(call, [&] { return prHtmlTableElementRows(table); });
}

// insertRow and insertCell (html/#dom-table-insertrow), whose index is -1 where it is not given, by `Insert` of the
// interface `T` that `Kind` is.
template <typename T, T* PR_NULLABLE (*Query)(PrDomEventTarget* PR_NULLABLE), HtmlJsElement Kind,
        PrStatus (*Insert)(T*, int32_t, PrDomElement* PR_NULLABLE* PR_NONNULL)>
        bool insertInto(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    T* handle = thisOf<T, Query>(realm, call, Kind);
    int32_t index = -1;
    PrJsValue given = prJsCallArg(call, 0);
    if (handle == nullptr || (!prJsValueIsUndefined(given) && !prJsValueToInt32(prJsCallRealm(call), given, &index)))
        return false;
    PrDomElement* element = nullptr;
    PrStatus status = Insert(handle, index, &element);
    if (status != PrStatus_Ok)
        return webIdlJsThrowStatus(call, status);
    return prJsCallReturn(call, elementValue(realm, element));
}

// deleteRow and deleteCell, whose index is required, by `Delete`.
template <typename T, T* PR_NULLABLE (*Query)(PrDomEventTarget* PR_NULLABLE), HtmlJsElement Kind, PrStatus (*Delete)(T*, int32_t)>
bool deleteFrom(void* PR_NULLABLE context, PrJsCall* call) {
    T* handle = thisOf<T, Query>(realmOf(context), call, Kind);
    int32_t index = 0;
    if (handle == nullptr || !prJsValueToInt32(prJsCallRealm(call), prJsCallArg(call, 0), &index))
        return false;
    PrStatus status = Delete(handle, index);
    return status == PrStatus_Ok || webIdlJsThrowStatus(call, status);
}

// HTMLTableSectionElement, HTMLTableRowElement and HTMLTableCellElement (html/#tables)

bool sectionRows(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlTableSectionElement* section =
        thisOf<PrHtmlTableSectionElement, prHtmlTableSectionElementQuery>(realm, call, HtmlJsElement_TableSection);
    return section != nullptr &&
        sameCollection<kInternalFirstCollection>(call, [&] { return prHtmlTableSectionElementRows(section); });
}

PrHtmlTableRowElement* PR_NULLABLE thisRow(HtmlJsRealm* realm, PrJsCall* call) {
    return thisOf<PrHtmlTableRowElement, prHtmlTableRowElementQuery>(realm, call, HtmlJsElement_TableRow);
}

bool rowCells(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlTableRowElement* row = thisRow(realm, call);
    return row != nullptr &&
        sameCollection<kInternalFirstCollection>(call, [&] { return prHtmlTableRowElementCells(row); });
}

template <int32_t (*Get)(const PrHtmlTableRowElement*)>
bool rowNumber(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlTableRowElement* row = thisRow(realmOf(context), call);
    return row != nullptr && prJsCallReturn(call, prJsNumber(Get(row)));
}

template <typename R, R (*Get)(const PrHtmlTableCellElement*)>
bool cellNumber(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlTableCellElement* cell =
        thisOf<PrHtmlTableCellElement, prHtmlTableCellElementQuery>(realmOf(context), call, HtmlJsElement_TableCell);
    return cell != nullptr && prJsCallReturn(call, prJsNumber(Get(cell)));
}

// The token lists of the rel, blocking and sandbox attributes (html/#dom-a-rellist, html/#dom-link-blocking,
// html/#dom-iframe-sandbox) of an element of the interface `Kind`, whose supported tokens the element's kind gives, the
// same object at each read, which the wrapper keeps at `Internal`.
template <HtmlJsElement Kind, PrDomTokenList* (*Make)(PrHtmlElement*), uint32_t Internal>
bool elementTokenList(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlElement* element = thisOf<PrHtmlElement, prHtmlElementQuery>(realmOf(context), call, Kind);
    if (element == nullptr)
        return false;
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    PrJsValue value = jsSameObject(wrapper, Internal, [&](PrJsRealm* home) {
        PrDomElement* dom = prHtmlElementAsElement(element);
        return prJsObjectValue(prDomJsWrapTokenList(htmlJsRealmOf(home)->dom, dom, Make(element)));
    });
    return prJsCallReturn(call, value);
}

// The hyperlink that the call's `this` is, or null with a TypeError thrown for any other value, as the members of
// HTMLHyperlinkElementUtils, which a, area and MathML's and SVG's a share, take only a hyperlink.
PrDomElement* PR_NULLABLE thisHyperlink(PrJsCall* call) {
    PrDomElement* element = jsReflectElement(call);
    if (element != nullptr && !prHtmlElementIsHyperlink(element)) {
        prJsThrowError(prJsCallRealm(call), PrJsErrorKind_TypeError, "Illegal invocation");
        return nullptr;
    }
    return element;
}

// HTMLHyperlinkElementUtils (html/#api-for-a-and-area-elements), each attribute by its PrUrlComponent.
template <PrUrlComponent Component>
bool hyperlink(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomElement* element = thisHyperlink(call);
    if (element == nullptr)
        return false;
    PrRawString value = prHtmlHyperlinkComponent(element, Component);
    PrJsValue string = text(prJsCallRealm(call), prRawStringView(&value));
    prRawStringReset(&value);
    return prJsCallReturn(call, string);
}

template <PrUrlComponent Component>
bool setHyperlink(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomElement* element = thisHyperlink(call);
    PrStringView value = {};
    if (element == nullptr || !webIdlJsToUsvString(prJsCallRealm(call), prJsCallArg(call, 0), &value))
        return false;
    PrStatus status = prHtmlHyperlinkSetComponent(element, Component, value);
    return status == PrStatus_Ok || webIdlJsThrowStatus(call, status);
}

// An HTMLAnchorElement's text (html/#dom-a-text): its text content.
bool anchorText(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomElement* element = jsReflectElement(call);
    if (element == nullptr)
        return false;
    PrRawString value = prDomNodeTextContent(prDomElementAsNode(element));
    PrJsValue string = text(prJsCallRealm(call), prRawStringView(&value));
    prRawStringReset(&value);
    return prJsCallReturn(call, string);
}

bool setAnchorText(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomElement* element = jsReflectElement(call);
    PrStringView value = {};
    if (element == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &value))
        return false;
    prDomNodeSetTextContent(prDomElementAsNode(element), value);
    return true;
}

// HTMLBaseElement's href (html/#dom-base-href), the frozen base URL that it gives.
bool baseHref(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlBaseElement* base =
        thisOf<PrHtmlBaseElement, prHtmlBaseElementQuery>(realmOf(context), call, HtmlJsElement_Base);
    if (base == nullptr)
        return false;
    PrRawString value = prHtmlBaseElementHref(base);
    PrJsValue string = text(prJsCallRealm(call), prRawStringView(&value));
    prRawStringReset(&value);
    return prJsCallReturn(call, string);
}

// Navigable containers (html/#navigable-container): iframe, frame, object and embed, whose members read the browsing
// context that the element shows

// contentWindow (html/#dom-iframe-contentwindow): the window that the element shows, or null.
bool contentWindow(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlElement* element = htmlJsReflectElement(call);
    if (element == nullptr)
        return false;
    PrHtmlWindow* window = prHtmlElementContentWindow(element);
    return prJsCallReturn(call, window != nullptr ? htmlJsWindowValue(realmOf(context), window) : prJsNull());
}

// contentDocument (html/#dom-iframe-contentdocument), and getSVGDocument() (html/#dom-media-getsvgdocument): the
// document that the element shows, which `Document` reads, or null.
template <PrDomDocument* PR_NULLABLE (*Document)(PrHtmlElement*)>
bool contentDocument(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlElement* element = htmlJsReflectElement(call);
    if (element == nullptr)
        return false;
    PrDomDocument* document = Document(element);
    if (document == nullptr)
        return prJsCallReturn(call, prJsNull());
    PrDomEventTarget* target = prDomNodeAsEventTarget(prDomDocumentAsNode(document));
    return prJsCallReturn(call, prJsObjectValue(prDomJsWrap(realmOf(context)->dom, target)));
}

// The sandbox attribute's token list (html/#dom-iframe-sandbox).
PrDomTokenList* iframeSandbox(PrHtmlElement* element) {
    return prHtmlIFrameElementSandbox(prHtmlIFrameElementQuery(prHtmlElementAsEventTarget(element)));
}

// ---------------------------------------------------------------------------------------------------------------------
// HTMLDialogElement (html/#htmldialogelement)

PrHtmlDialogElement* PR_NULLABLE thisDialog(HtmlJsRealm* realm, PrJsCall* call) {
    return thisOf<PrHtmlDialogElement, prHtmlDialogElementQuery>(realm, call, HtmlJsElement_Dialog);
}

bool dialogOpen(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlDialogElement* dialog = thisDialog(realmOf(context), call);
    return dialog != nullptr && prJsCallReturn(call, prJsBool(prHtmlDialogElementOpen(dialog)));
}

bool setDialogOpen(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlDialogElement* dialog = thisDialog(realmOf(context), call);
    if (dialog == nullptr)
        return false;
    prHtmlDialogElementSetOpen(dialog, prJsValueToBoolean(prJsCallArg(call, 0)));
    return true;
}

bool dialogReturnValue(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlDialogElement* dialog = thisDialog(realmOf(context), call);
    return dialog != nullptr && prJsCallReturn(call, text(prJsCallRealm(call), prHtmlDialogElementReturnValue(dialog)));
}

bool setDialogReturnValue(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlDialogElement* dialog = thisDialog(realmOf(context), call);
    PrStringView value = {};
    if (dialog == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &value))
        return false;
    prHtmlDialogElementSetReturnValue(dialog, value);
    return true;
}

// show and showModal, by `Show`.
template <PrStatus (*Show)(PrHtmlDialogElement*)>
bool dialogShow(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlDialogElement* dialog = thisDialog(realmOf(context), call);
    if (dialog == nullptr)
        return false;
    if (Show(dialog) != PrStatus_Ok)
        return prWebIdlJsThrow(prJsCallRealm(call), "InvalidStateError", "The dialog cannot be shown");
    return true;
}

// close and requestClose, by `Close`. An omitted result leaves the return value as it is.
template <void (*Close)(PrHtmlDialogElement*, PrStringView)>
bool dialogClose(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlDialogElement* dialog = thisDialog(realmOf(context), call);
    PrStringView value = {};
    PrJsValue given = prJsCallArg(call, 0);
    if (dialog == nullptr || (!prJsValueIsUndefined(given) && !prJsValueToString(prJsCallRealm(call), given, &value)))
        return false;
    Close(dialog, value);
    return true;
}

// HTMLImageElement (html/#htmlimageelement)

PrHtmlImageElement* PR_NULLABLE thisImage(HtmlJsRealm* realm, PrJsCall* call) {
    return thisOf<PrHtmlImageElement, prHtmlImageElementQuery>(realm, call, HtmlJsElement_Image);
}

template <uint32_t (*Get)(const PrHtmlImageElement*)>
bool imageNumber(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlImageElement* image = thisImage(realmOf(context), call);
    return image != nullptr && prJsCallReturn(call, prJsNumber(Get(image)));
}

template <void (*Set)(PrHtmlImageElement*, uint32_t)>
bool setImageNumber(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlImageElement* image = thisImage(realmOf(context), call);
    uint32_t value = 0;
    if (image == nullptr || !prJsValueToUint32(prJsCallRealm(call), prJsCallArg(call, 0), &value))
        return false;
    Set(image, value);
    return true;
}

bool imageComplete(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlImageElement* image = thisImage(realmOf(context), call);
    return image != nullptr && prJsCallReturn(call, prJsBool(prHtmlImageElementComplete(image)));
}

bool imageCurrentSrc(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlImageElement* image = thisImage(realmOf(context), call);
    return image != nullptr && prJsCallReturn(call, text(prJsCallRealm(call), prHtmlImageElementCurrentSrc(image)));
}

// decode() (html/#dom-img-decode): a promise that settles once the current request decodes, breaks or changes.
bool imageDecode(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlImageElement* image = thisImage(realm, call);
    if (image == nullptr)
        return false;
    PrJsObject* promise = prJsObjectCreatePromise(prJsCallRealm(call));
    PrHtmlPromise decode = htmlJsPromise(realm, promise);
    prHtmlImageElementDecode(image, &decode);
    return prJsCallReturn(call, prJsObjectValue(promise));
}

// Image(width, height) (html/#dom-image), the legacy factory function: an img of the global's document, with the given
// dimensions.
bool imageFactory(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrHtmlWindow* window = htmlJsRealmWindow(realm);
    PrDomElement* element = nullptr;
    if (!prJsCallIsConstruct(call))
        return prJsThrowError(jsRealm, PrJsErrorKind_TypeError, "Image must be called with new");
    if (window == nullptr || prDomElementCreate(prHtmlWindowDocument(window), "img", nullptr, &element) != PrStatus_Ok)
        return prJsThrowError(jsRealm, PrJsErrorKind_TypeError, "Illegal constructor");
    PrJsObject* wrapper = prDomJsWrap(realm->dom, prDomElementAsEventTarget(element));
    prDomNodeRelease(prDomElementAsNode(element));
    PrHtmlImageElement* image = prHtmlImageElementQuery(prDomElementAsEventTarget(element));
    void (*const kSetters[])(PrHtmlImageElement*, uint32_t) = {prHtmlImageElementSetWidth, prHtmlImageElementSetHeight};
    for (uint32_t i = 0; i < 2; ++i) {
        uint32_t value = 0;
        if (prJsValueIsUndefined(prJsCallArg(call, i)))
            continue;
        if (!prJsValueToUint32(jsRealm, prJsCallArg(call, i), &value))
            return false;
        kSetters[i](image, value);
    }
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

// The sheet of an element that owns one (cssom-1/#dom-linkstyle-sheet): a link's, and a style element's.
bool linkSheet(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlLinkElement* link = thisOf<PrHtmlLinkElement, prHtmlLinkElementQuery>(realm, call, HtmlJsElement_Link);
    return link != nullptr && prJsCallReturn(call, prCssJsStyleSheet(realm->css, prHtmlLinkElementSheet(link)));
}

bool styleSheet(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrDomElement* element = thisOf<PrDomElement, prDomElementQuery>(realm, call, HtmlJsElement_Style);
    return element != nullptr && prJsCallReturn(call, prCssJsStyleSheet(realm->css, prCssElementSheet(element)));
}

// HTMLSlotElement (html/#htmlslotelement)

// assignedNodes(options) and assignedElements(options), by `Elements`.
template <bool Elements>
bool slotAssigned(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrHtmlSlotElement* slot = thisOf<PrHtmlSlotElement, prHtmlSlotElementQuery>(realm, call, HtmlJsElement_Slot);
    if (slot == nullptr)
        return false;
    PrJsValue options = prJsCallArg(call, 0);
    PrJsValue flatten = prJsUndefined();
    if (prJsValueObject(options) != nullptr && !prJsValueProperty(jsRealm, options, "flatten", &flatten))
        return false;
    bool flat = prJsValueToBoolean(flatten);
    RawArray<PrDomNode*> nodes{};
    nodes.resize(prHtmlSlotElementAssignedNodes(slot, flat, nullptr, 0));
    prHtmlSlotElementAssignedNodes(slot, flat, nodes.data, nodes.count);
    PrJsObject* array = prJsObjectCreateArray(jsRealm);
    for (uint32_t i = 0; i < nodes.count; ++i) {
        if (Elements && prDomNodeType(nodes.data[i]) != PrDomNodeType_Element)
            continue;
        prJsArrayPush(array, prJsObjectValue(prDomJsWrap(realm->dom, prDomNodeAsEventTarget(nodes.data[i]))));
    }
    nodes.reset();
    return prJsCallReturn(call, prJsObjectValue(array));
}

// assign(...nodes), of elements and text nodes.
bool slotAssign(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlSlotElement* slot =
        thisOf<PrHtmlSlotElement, prHtmlSlotElementQuery>(realmOf(context), call, HtmlJsElement_Slot);
    if (slot == nullptr)
        return false;
    RawArray<PrDomNode*> nodes{};
    for (uint32_t i = 0; i < prJsCallArgCount(call); ++i) {
        PrDomNode* node = prDomJsNodeFromValue(prJsCallArg(call, i));
        PrDomNodeType type = node != nullptr ? prDomNodeType(node) : PrDomNodeType_Document;
        if (type != PrDomNodeType_Element && type != PrDomNodeType_Text) {
            nodes.reset();
            return prJsThrowError(prJsCallRealm(call), PrJsErrorKind_TypeError, "assign takes elements and text nodes");
        }
        nodes.push(node);
    }
    prHtmlSlotElementAssign(slot, nodes.data, nodes.count);
    nodes.reset();
    return true;
}

// HTMLScriptElement (html/#htmlscriptelement)

PrHtmlScriptElement* PR_NULLABLE thisScript(HtmlJsRealm* realm, PrJsCall* call) {
    return thisOf<PrHtmlScriptElement, prHtmlScriptElementQuery>(realm, call, HtmlJsElement_Script);
}

bool scriptAsync(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlScriptElement* script = thisScript(realmOf(context), call);
    return script != nullptr && prJsCallReturn(call, prJsBool(prHtmlScriptElementAsync(script)));
}

bool setScriptAsync(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlScriptElement* script = thisScript(realmOf(context), call);
    if (script == nullptr)
        return false;
    prHtmlScriptElementSetAsync(script, prJsValueToBoolean(prJsCallArg(call, 0)));
    return true;
}

bool scriptText(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlScriptElement* script = thisScript(realmOf(context), call);
    if (script == nullptr)
        return false;
    PrRawString value = prHtmlScriptElementText(script);
    PrJsValue string = text(prJsCallRealm(call), prRawStringView(&value));
    prRawStringReset(&value);
    return prJsCallReturn(call, string);
}

bool setScriptText(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlScriptElement* script = thisScript(realmOf(context), call);
    PrStringView value = {};
    if (script == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &value))
        return false;
    prHtmlScriptElementSetText(script, value);
    return true;
}

// HTMLScriptElement.supports(type) (html/#dom-script-supports).
bool scriptSupports(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrStringView type = {};
    return prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &type) &&
        prJsCallReturn(call, prJsBool(prHtmlScriptElementSupports(type)));
}

// HTMLTemplateElement (html/#htmltemplateelement)

PrHtmlTemplateElement* PR_NULLABLE thisTemplate(HtmlJsRealm* realm, PrJsCall* call) {
    return thisOf<PrHtmlTemplateElement, prHtmlTemplateElementQuery>(realm, call, HtmlJsElement_Template);
}

bool templateContent(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlTemplateElement* element = thisTemplate(realm, call);
    if (element == nullptr)
        return false;
    PrDomNode* fragment = prDomDocumentFragmentAsNode(prHtmlTemplateElementContent(element));
    return prJsCallReturn(call, prJsObjectValue(prDomJsWrap(realm->dom, prDomNodeAsEventTarget(fragment))));
}

// shadowRootMode (html/#dom-template-shadowrootmode), limited to open and closed.
bool shadowRootMode(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlTemplateElement* element = thisTemplate(realmOf(context), call);
    if (element == nullptr)
        return false;
    PrDomShadowRootMode mode = PrDomShadowRootMode_Open;
    PrStringView value = "";
    if (prHtmlTemplateElementShadowRootMode(element, &mode))
        value = mode == PrDomShadowRootMode_Open ? "open" : "closed";
    return prJsCallReturn(call, text(prJsCallRealm(call), value));
}

bool shadowRootSlotAssignment(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlTemplateElement* element = thisTemplate(realmOf(context), call);
    if (element == nullptr)
        return false;
    bool manual = prHtmlTemplateElementShadowRootSlotAssignment(element) == PrDomSlotAssignmentMode_Manual;
    return prJsCallReturn(call, text(prJsCallRealm(call), manual ? "manual" : "named"));
}

// The keywords of the media elements' enumerated attributes that images, links and scripts share: preload and loading.
constexpr PrStringView kLoadingStates[] = {"lazy", "eager"};
constexpr JsReflectedKeywords kLoadingKeywords = {kLoadingStates, 2, "eager", "eager"};

constexpr PrStringView kScopeStates[] = {"row", "col", "rowgroup", "colgroup"};
constexpr JsReflectedKeywords kScopeKeywords = {kScopeStates, uint32_t(countOf(kScopeStates)), "", ""};

// ---------------------------------------------------------------------------------------------------------------------
// Classes

constexpr PrJsMember kHtmlElementMembers[] = {
    jsOperation("click", 0, click),
    jsAttribute("contentEditable", contentEditable, setContentEditable),
    jsAttribute("isContentEditable", isContentEditable),
    jsAttribute("draggable", draggable, setDraggable),
    jsReflectBoolMember<"inert", "inert">(),
    jsReflectStringMember<"accessKey", "accesskey">(),
    jsReflectStringMember<"enterKeyHint", "enterkeyhint">(),
    jsReflectStringMember<"inputMode", "inputmode">(),
    jsAttribute("innerText", innerText, setInnerText),
    jsAttribute("outerText", innerText, setOuterText),
    jsReflectStringMember<"title", "title">(),
    jsReflectStringMember<"lang", "lang">(),
    jsAttribute("dir", dir, setDir),
    jsAttribute("hidden", hidden, setHidden),
    jsAttribute("offsetParent", offsetParent),
    jsAttribute("offsetTop", offset<prHtmlElementOffsetTop>),
    jsAttribute("offsetLeft", offset<prHtmlElementOffsetLeft>),
    jsAttribute("offsetWidth", offset<prHtmlElementOffsetWidth>),
    jsAttribute("offsetHeight", offset<prHtmlElementOffsetHeight>),
};

template <JsName Name, JsName Attribute>
constexpr PrJsMember str() {
    return jsReflectStringMember<Name, Attribute>();
}

template <JsName Name, JsName Attribute>
constexpr PrJsMember flag() {
    return jsReflectBoolMember<Name, Attribute>();
}

template <JsName Name, JsName Attribute>
constexpr PrJsMember url() {
    return htmlJsReflectUrlMember<Name, Attribute>();
}

template <JsName Name, JsName Attribute, PrHtmlReflectedInteger Kind, int64_t Fallback>
constexpr PrJsMember integer() {
    return htmlJsReflectIntegerMember<Name, Attribute, Kind, Fallback>();
}

template <JsName Name, PrUrlComponent Component>
constexpr PrJsMember hyperlinkMember() {
    return jsAttribute(Name.view(), hyperlink<Component>, setHyperlink<Component>);
}

// HTMLHyperlinkElementUtils's members, which an a and an area element share, and its members but href and toString,
// which an SVG a element has in place of its href, an SVGAnimatedString.
#define PR_HYPERLINK_COMPONENTS                                                                                   \
    jsAttribute("origin", hyperlink<PrUrlComponent_Origin>), hyperlinkMember<"protocol", PrUrlComponent_Protocol>(), \
        hyperlinkMember<"username", PrUrlComponent_Username>(), hyperlinkMember<"password", PrUrlComponent_Password>(), \
        hyperlinkMember<"host", PrUrlComponent_Host>(), hyperlinkMember<"hostname", PrUrlComponent_Hostname>(),     \
        hyperlinkMember<"port", PrUrlComponent_Port>(), hyperlinkMember<"pathname", PrUrlComponent_Pathname>(),     \
        hyperlinkMember<"search", PrUrlComponent_Search>(), hyperlinkMember<"hash", PrUrlComponent_Hash>()
#define PR_HYPERLINK_UTILS                                                                                        \
    hyperlinkMember<"href", PrUrlComponent_Href>(), PR_HYPERLINK_COMPONENTS,                                     \
        jsOperation("toString", 0, hyperlink<PrUrlComponent_Href>)

// The relList and blocking attributes of the interface `Kind`, each of which takes only its own elements.
template <HtmlJsElement Kind>
constexpr PrJsMember kRelList = jsAttribute("relList",
    elementTokenList<Kind, prHtmlElementRelList, kInternalFirstCollection>,
    jsPutForwards<elementTokenList<Kind, prHtmlElementRelList, kInternalFirstCollection>, "value">);
template <HtmlJsElement Kind>
constexpr PrJsMember kBlocking = jsAttribute("blocking",
    elementTokenList<Kind, prHtmlElementBlocking, kInternalSecondCollection>,
    jsPutForwards<elementTokenList<Kind, prHtmlElementBlocking, kInternalSecondCollection>, "value">);
constexpr PrJsMember kCrossOrigin = jsReflectNullableEnumeratedMember<"crossOrigin", "crossorigin", &kJsCorsSettings>();
constexpr PrJsMember kReferrerPolicy = jsReflectEnumeratedMember<"referrerPolicy", "referrerpolicy",
    &kJsReferrerPolicy>();

constexpr PrJsMember kAnchorMembers[] = {
    kRelList<HtmlJsElement_Anchor>, str<"charset", "charset">(), str<"coords", "coords">(), str<"name", "name">(),
    str<"rev", "rev">(),
    str<"shape", "shape">(), str<"target", "target">(), str<"download", "download">(),
    jsReflectUsvStringMember<"ping", "ping">(), str<"rel", "rel">(), str<"hreflang", "hreflang">(),
    str<"type", "type">(), kReferrerPolicy, jsAttribute("text", anchorText, setAnchorText), PR_HYPERLINK_UTILS,
};
constexpr PrJsMember kAreaMembers[] = {
    kRelList<HtmlJsElement_Area>, flag<"noHref", "nohref">(), str<"alt", "alt">(), str<"coords", "coords">(),
    str<"shape", "shape">(),
    str<"target", "target">(), str<"download", "download">(), jsReflectUsvStringMember<"ping", "ping">(),
    str<"rel", "rel">(), kReferrerPolicy, PR_HYPERLINK_UTILS,
};
constexpr PrJsMember kBaseMembers[] = {
    jsAttribute("href", baseHref, jsSetReflectString<"href", true>), str<"target", "target">(),
};
constexpr PrJsMember kDialogMembers[] = {
    jsAttribute("open", dialogOpen, setDialogOpen),
    jsAttribute("returnValue", dialogReturnValue, setDialogReturnValue),
    jsOperation("show", 0, dialogShow<prHtmlDialogElementShow>),
    jsOperation("showModal", 0, dialogShow<prHtmlDialogElementShowModal>),
    jsOperation("close", 0, dialogClose<prHtmlDialogElementClose>),
    jsOperation("requestClose", 0, dialogClose<prHtmlDialogElementRequestClose>),
};
constexpr PrJsMember kImageMembers[] = {
    kCrossOrigin, str<"alt", "alt">(), url<"src", "src">(), jsReflectUsvStringMember<"srcset", "srcset">(),
    str<"sizes", "sizes">(), str<"useMap", "usemap">(), flag<"isMap", "ismap">(),
    jsAttribute("width", imageNumber<prHtmlImageElementWidth>, setImageNumber<prHtmlImageElementSetWidth>),
    jsAttribute("height", imageNumber<prHtmlImageElementHeight>, setImageNumber<prHtmlImageElementSetHeight>),
    jsAttribute("naturalWidth", imageNumber<prHtmlImageElementNaturalWidth>),
    jsAttribute("naturalHeight", imageNumber<prHtmlImageElementNaturalHeight>),
    jsAttribute("complete", imageComplete), jsAttribute("currentSrc", imageCurrentSrc), kReferrerPolicy,
    jsReflectEnumeratedMember<"loading", "loading", &kLoadingKeywords>(),
    jsOperation("decode", 0, imageDecode, PrJsMemberFlag_ReturnsPromise),
};
constexpr PrJsMember kLinkMembers[] = {
    kCrossOrigin, kRelList<HtmlJsElement_Link>, kBlocking<HtmlJsElement_Link>, str<"charset", "charset">(),
    str<"rev", "rev">(), str<"target", "target">(),
    url<"href", "href">(), str<"rel", "rel">(), str<"media", "media">(), str<"hreflang", "hreflang">(),
    str<"type", "type">(), str<"integrity", "integrity">(), jsReflectUsvStringMember<"imageSrcset", "imagesrcset">(),
    str<"imageSizes", "imagesizes">(), kReferrerPolicy, flag<"disabled", "disabled">(), jsAttribute("sheet", linkSheet),
};
constexpr PrJsMember kMetaMembers[] = {
    str<"name", "name">(), str<"httpEquiv", "http-equiv">(), str<"content", "content">(), str<"media", "media">(),
    str<"scheme", "scheme">(),
};
constexpr PrJsMember kScriptMembers[] = {
    kCrossOrigin, kBlocking<HtmlJsElement_Script>, url<"src", "src">(), str<"type", "type">(),
    flag<"noModule", "nomodule">(),
    jsAttribute("async", scriptAsync, setScriptAsync), flag<"defer", "defer">(), str<"charset", "charset">(),
    str<"integrity", "integrity">(), kReferrerPolicy, str<"event", "event">(), str<"htmlFor", "for">(),
    jsAttribute("text", scriptText, setScriptText), jsStaticOperation("supports", 1, scriptSupports),
};
constexpr PrJsMember kSlotMembers[] = {
    str<"name", "name">(), jsOperation("assignedNodes", 0, slotAssigned<false>),
    jsOperation("assignedElements", 0, slotAssigned<true>), jsOperation("assign", 0, slotAssign),
};
constexpr PrJsMember kSourceMembers[] = {
    url<"src", "src">(), str<"type", "type">(), jsReflectUsvStringMember<"srcset", "srcset">(), str<"sizes", "sizes">(),
    str<"media", "media">(), str<"width", "width">(), str<"height", "height">(),
};
constexpr PrJsMember kStyleMembers[] = {
    jsAttribute("sheet", styleSheet), kBlocking<HtmlJsElement_Style>, str<"media", "media">(),
    flag<"disabled", "disabled">(),
};
constexpr PrJsMember kTemplateMembers[] = {
    jsAttribute("content", templateContent),
    jsAttribute("shadowRootMode", shadowRootMode, jsSetReflectString<"shadowrootmode">),
    flag<"shadowRootDelegatesFocus", "shadowrootdelegatesfocus">(),
    flag<"shadowRootClonable", "shadowrootclonable">(),
    flag<"shadowRootSerializable", "shadowrootserializable">(),
    jsAttribute("shadowRootSlotAssignment", shadowRootSlotAssignment, jsSetReflectString<"shadowrootslotassignment">),
};

// HTMLCanvasElement (html/#htmlcanvaselement)

PrHtmlCanvasElement* PR_NULLABLE thisCanvas(HtmlJsRealm* realm, PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &realm->engine->elements[HtmlJsElement_Canvas]);
    return handle != nullptr ? prHtmlCanvasElementQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
}

template <uint32_t (*Get)(const PrHtmlCanvasElement*)>
bool canvasDimension(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlCanvasElement* canvas = thisCanvas(realmOf(context), call);
    return canvas != nullptr && prJsCallReturn(call, prJsNumber(Get(canvas)));
}

// width's and height's setters, which throw an InvalidStateError for a placeholder canvas.
template <PrStatus (*Set)(PrHtmlCanvasElement*, uint32_t)>
bool setCanvasDimension(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlCanvasElement* canvas = thisCanvas(realmOf(context), call);
    uint32_t value = 0;
    if (canvas == nullptr || !prJsValueToUint32(prJsCallRealm(call), prJsCallArg(call, 0), &value))
        return false;
    return Set(canvas, value) == PrStatus_Ok || prWebIdlJsThrow(prJsCallRealm(call), "InvalidStateError", "");
}

// getContext(contextId, options) (html/#dom-canvas-getcontext): a 2D context, the same object each time, which the
// canvas's wrapper keeps, or null for any other context.
bool canvasGetContext(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrHtmlCanvasElement* canvas = thisCanvas(realm, call);
    PrStringView id = {};
    if (canvas == nullptr || !prJsValueToString(jsRealm, prJsCallArg(call, 0), &id))
        return false;
    PrHtmlCanvasContextMode mode = prHtmlCanvasElementContextMode(canvas);
    if (mode == PrHtmlCanvasContextMode_Placeholder)
        return prWebIdlJsThrow(jsRealm, "InvalidStateError", "");
    if (id != "2d")
        return prJsCallReturn(call, prJsNull());
    PrCanvasSettings settings = prCanvasSettingsDefault();
    if (mode == PrHtmlCanvasContextMode_None && !prCanvasJsSettingsRead(jsRealm, prJsCallArg(call, 1), &settings))
        return false;
    PrCanvas* rendering = nullptr;
    if (prHtmlCanvasElementGetContext2D(canvas, &settings, &rendering) != PrStatus_Ok || rendering == nullptr)
        return prJsCallReturn(call, prJsNull());
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    return prJsCallReturn(call, jsSameObject(wrapper, kInternalFirstCollection, [&](PrJsRealm* home) {
        return prJsObjectValue(prCanvasJsContext(htmlJsRealmOf(home)->canvas, rendering, wrapper));
    }));
}

// toDataURL(type, quality) (html/#dom-canvas-todataurl). The quality is not read: no type that the engine encodes has
// one.
bool canvasToDataUrl(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrHtmlCanvasElement* canvas = thisCanvas(realmOf(context), call);
    PrStringView type = "image/png";
    if (canvas == nullptr ||
            (!prJsValueIsUndefined(prJsCallArg(call, 0)) && !prJsValueToString(realm, prJsCallArg(call, 0), &type)))
        return false;
    PrRawString url = prRawStringNull();
    if (prHtmlCanvasElementToDataUrl(canvas, type, &url) != PrStatus_Ok)
        return prWebIdlJsThrow(realm, "SecurityError", "");
    PrJsValue value = text(realm, prRawStringView(&url));
    prRawStringReset(&url);
    return prJsCallReturn(call, value);
}

constexpr PrJsMember kCanvasMembers[] = {
    jsAttribute("width", canvasDimension<prHtmlCanvasElementWidth>, setCanvasDimension<prHtmlCanvasElementSetWidth>),
    jsAttribute("height", canvasDimension<prHtmlCanvasElementHeight>, setCanvasDimension<prHtmlCanvasElementSetHeight>),
    jsOperation("getContext", 1, canvasGetContext),
    jsOperation("toDataURL", 0, canvasToDataUrl),
};

// MathML's a element, which takes HTMLHyperlinkElementUtils (mathml-core/#dom-mathmlanchorelement).
constexpr PrJsMember kMathMlAnchorMembers[] = {str<"target", "target">(), PR_HYPERLINK_UTILS};
constexpr PrJsMember kSvgAnchorMembers[] = {PR_HYPERLINK_COMPONENTS};

#undef PR_HYPERLINK_UTILS
#undef PR_HYPERLINK_COMPONENTS

constexpr PrJsMember kBodyMembers[] = {
    str<"text", "text">(), str<"link", "link">(), str<"vLink", "vlink">(), str<"aLink", "alink">(),
    str<"bgColor", "bgcolor">(), str<"background", "background">(),
};
constexpr PrJsMember kBrMembers[] = {str<"clear", "clear">()};
constexpr PrJsMember kDataMembers[] = {str<"value", "value">()};
constexpr PrJsMember kDataListMembers[] = {jsAttribute("options", dataListOptions)};
constexpr PrJsMember kDivMembers[] = {str<"align", "align">()};
constexpr PrJsMember kDListMembers[] = {flag<"compact", "compact">()};
constexpr PrJsMember kEmbedMembers[] = {
    url<"src", "src">(), str<"type", "type">(), str<"width", "width">(), str<"height", "height">(),
    jsOperation("getSVGDocument", 0, contentDocument<prHtmlElementSvgDocument>), str<"align", "align">(),
    str<"name", "name">(),
};
constexpr PrJsMember kFontMembers[] = {str<"color", "color">(), str<"face", "face">(), str<"size", "size">()};
constexpr PrJsMember kFrameMembers[] = {
    str<"name", "name">(), str<"scrolling", "scrolling">(), url<"src", "src">(),
    str<"frameBorder", "frameborder">(), url<"longDesc", "longdesc">(), flag<"noResize", "noresize">(),
    jsAttribute("contentDocument", contentDocument<prHtmlElementContentDocument>),
    jsAttribute("contentWindow", contentWindow), str<"marginHeight", "marginheight">(),
    str<"marginWidth", "marginwidth">(),
};
constexpr PrJsMember kFrameSetMembers[] = {str<"cols", "cols">(), str<"rows", "rows">()};
constexpr PrJsMember kHeadingMembers[] = {str<"align", "align">()};
constexpr PrJsMember kHrMembers[] = {
    str<"align", "align">(), str<"color", "color">(), flag<"noShade", "noshade">(), str<"size", "size">(),
    str<"width", "width">(),
};
constexpr PrJsMember kHtmlMembers[] = {str<"version", "version">()};
constexpr PrJsMember kIFrameMembers[] = {
    url<"src", "src">(), str<"srcdoc", "srcdoc">(), str<"name", "name">(),
    jsAttribute("sandbox", elementTokenList<HtmlJsElement_IFrame, iframeSandbox, kInternalFirstCollection>,
        jsPutForwards<elementTokenList<HtmlJsElement_IFrame, iframeSandbox, kInternalFirstCollection>, "value">),
    str<"allow", "allow">(), flag<"allowFullscreen", "allowfullscreen">(), str<"width", "width">(),
    str<"height", "height">(), kReferrerPolicy, jsReflectEnumeratedMember<"loading", "loading", &kLoadingKeywords>(),
    jsAttribute("contentDocument", contentDocument<prHtmlElementContentDocument>),
    jsAttribute("contentWindow", contentWindow),
    jsOperation("getSVGDocument", 0, contentDocument<prHtmlElementSvgDocument>), str<"align", "align">(),
    str<"scrolling", "scrolling">(), str<"frameBorder", "frameborder">(), url<"longDesc", "longdesc">(),
    str<"marginHeight", "marginheight">(), str<"marginWidth", "marginwidth">(),
};
constexpr PrJsMember kLiMembers[] = {
    integer<"value", "value", PrHtmlReflectedInteger_Long, 0>(), str<"type", "type">(),
};
constexpr PrJsMember kMapMembers[] = {str<"name", "name">(), jsAttribute("areas", mapAreas)};
constexpr PrJsMember kMarqueeMembers[] = {
    str<"behavior", "behavior">(), str<"bgColor", "bgcolor">(), str<"direction", "direction">(),
    str<"height", "height">(), integer<"hspace", "hspace", PrHtmlReflectedInteger_Unsigned, 0>(),
    integer<"loop", "loop", PrHtmlReflectedInteger_Long, -1>(),
    integer<"scrollAmount", "scrollamount", PrHtmlReflectedInteger_Unsigned, 6>(),
    integer<"scrollDelay", "scrolldelay", PrHtmlReflectedInteger_Unsigned, 85>(), flag<"trueSpeed", "truespeed">(),
    integer<"vspace", "vspace", PrHtmlReflectedInteger_Unsigned, 0>(), str<"width", "width">(),
};
constexpr PrJsMember kMenuMembers[] = {flag<"compact", "compact">()};
constexpr PrJsMember kModMembers[] = {url<"cite", "cite">(), str<"dateTime", "datetime">()};
constexpr PrJsMember kObjectMembers[] = {
    url<"data", "data">(), str<"type", "type">(), str<"name", "name">(), str<"useMap", "usemap">(),
    str<"width", "width">(), str<"height", "height">(), str<"align", "align">(), str<"archive", "archive">(),
    str<"code", "code">(), flag<"declare", "declare">(),
    integer<"hspace", "hspace", PrHtmlReflectedInteger_Unsigned, 0>(), str<"standby", "standby">(),
    integer<"vspace", "vspace", PrHtmlReflectedInteger_Unsigned, 0>(), url<"codeBase", "codebase">(),
    str<"codeType", "codetype">(), str<"border", "border">(),
    jsAttribute("contentDocument", contentDocument<prHtmlElementContentDocument>),
    jsAttribute("contentWindow", contentWindow),
    jsOperation("getSVGDocument", 0, contentDocument<prHtmlElementSvgDocument>),
};
constexpr PrJsMember kOListMembers[] = {
    flag<"reversed", "reversed">(), integer<"start", "start", PrHtmlReflectedInteger_Long, 1>(),
    str<"type", "type">(), flag<"compact", "compact">(),
};
constexpr PrJsMember kOptGroupMembers[] = {flag<"disabled", "disabled">(), str<"label", "label">()};
constexpr PrJsMember kParagraphMembers[] = {str<"align", "align">()};
constexpr PrJsMember kParamMembers[] = {
    str<"name", "name">(), str<"value", "value">(), str<"type", "type">(), str<"valueType", "valuetype">(),
};
constexpr PrJsMember kPreMembers[] = {integer<"width", "width", PrHtmlReflectedInteger_Long, 0>()};
constexpr PrJsMember kQuoteMembers[] = {url<"cite", "cite">()};
constexpr PrJsMember kTableCaptionMembers[] = {str<"align", "align">()};
constexpr PrJsMember kTableCellMembers[] = {
    jsAttribute("colSpan", cellNumber<uint32_t, prHtmlTableCellElementColSpan>,
        htmlJsSetReflectInteger<"colspan", PrHtmlReflectedInteger_Unsigned, 1>),
    jsAttribute("rowSpan", cellNumber<uint32_t, prHtmlTableCellElementRowSpan>,
        htmlJsSetReflectInteger<"rowspan", PrHtmlReflectedInteger_Unsigned, 1>),
    str<"headers", "headers">(),
    jsAttribute("cellIndex", cellNumber<int32_t, prHtmlTableCellElementCellIndex>),
    jsReflectEnumeratedMember<"scope", "scope", &kScopeKeywords>(),
    str<"abbr", "abbr">(), str<"axis", "axis">(), str<"align", "align">(), str<"ch", "char">(),
    str<"chOff", "charoff">(), flag<"noWrap", "nowrap">(), str<"vAlign", "valign">(), str<"width", "width">(),
    str<"height", "height">(), str<"bgColor", "bgcolor">(),
};
constexpr PrJsMember kTableColMembers[] = {
    integer<"span", "span", PrHtmlReflectedInteger_Unsigned, 1>(), str<"align", "align">(), str<"ch", "char">(),
    str<"chOff", "charoff">(), str<"vAlign", "valign">(), str<"width", "width">(),
};
constexpr PrJsMember kTableMembers[] = {
    jsAttribute("caption", tablePart<PrHtmlTablePart_Caption>, setTablePart<PrHtmlTablePart_Caption>),
    jsOperation("createCaption", 0, tableCreatePart<PrHtmlTablePart_Caption>),
    jsOperation("deleteCaption", 0, tableDeletePart<PrHtmlTablePart_Caption>),
    jsAttribute("tHead", tablePart<PrHtmlTablePart_THead>, setTablePart<PrHtmlTablePart_THead>),
    jsOperation("createTHead", 0, tableCreatePart<PrHtmlTablePart_THead>),
    jsOperation("deleteTHead", 0, tableDeletePart<PrHtmlTablePart_THead>),
    jsAttribute("tFoot", tablePart<PrHtmlTablePart_TFoot>, setTablePart<PrHtmlTablePart_TFoot>),
    jsOperation("createTFoot", 0, tableCreatePart<PrHtmlTablePart_TFoot>),
    jsOperation("deleteTFoot", 0, tableDeletePart<PrHtmlTablePart_TFoot>),
    jsAttribute("tBodies", tableBodies),
    jsOperation("createTBody", 0, tableCreateBody),
    jsAttribute("rows", tableRows),
    jsOperation("insertRow", 0,
        insertInto<PrHtmlTableElement, prHtmlTableElementQuery, HtmlJsElement_Table, prHtmlTableElementInsertRow>),
    jsOperation("deleteRow", 1,
        deleteFrom<PrHtmlTableElement, prHtmlTableElementQuery, HtmlJsElement_Table, prHtmlTableElementDeleteRow>),
    str<"align", "align">(), str<"border", "border">(), str<"frame", "frame">(), str<"rules", "rules">(),
    str<"summary", "summary">(), str<"width", "width">(), str<"bgColor", "bgcolor">(),
    str<"cellPadding", "cellpadding">(), str<"cellSpacing", "cellspacing">(),
};
constexpr PrJsMember kTableRowMembers[] = {
    jsAttribute("rowIndex", rowNumber<prHtmlTableRowElementRowIndex>),
    jsAttribute("sectionRowIndex", rowNumber<prHtmlTableRowElementSectionRowIndex>),
    jsAttribute("cells", rowCells),
    jsOperation("insertCell", 0, insertInto<PrHtmlTableRowElement, prHtmlTableRowElementQuery, HtmlJsElement_TableRow,
        prHtmlTableRowElementInsertCell>),
    jsOperation("deleteCell", 1, deleteFrom<PrHtmlTableRowElement, prHtmlTableRowElementQuery, HtmlJsElement_TableRow,
        prHtmlTableRowElementDeleteCell>),
    str<"align", "align">(), str<"ch", "char">(), str<"chOff", "charoff">(), str<"vAlign", "valign">(),
    str<"bgColor", "bgcolor">(),
};
constexpr PrJsMember kTableSectionMembers[] = {
    jsAttribute("rows", sectionRows),
    jsOperation("insertRow", 0, insertInto<PrHtmlTableSectionElement, prHtmlTableSectionElementQuery,
        HtmlJsElement_TableSection, prHtmlTableSectionElementInsertRow>),
    jsOperation("deleteRow", 1, deleteFrom<PrHtmlTableSectionElement, prHtmlTableSectionElementQuery,
        HtmlJsElement_TableSection, prHtmlTableSectionElementDeleteRow>),
    str<"align", "align">(), str<"ch", "char">(), str<"chOff", "charoff">(), str<"vAlign", "valign">(),
};
constexpr PrJsMember kTimeMembers[] = {str<"dateTime", "datetime">()};
constexpr PrJsMember kTitleMembers[] = {jsAttribute("text", titleText, setTitleText)};
constexpr PrJsMember kTrackMembers[] = {
    url<"src", "src">(), str<"srclang", "srclang">(), str<"label", "label">(), flag<"default", "default">(),
};
constexpr PrJsMember kUListMembers[] = {flag<"compact", "compact">(), str<"type", "type">()};

// An interface of particular elements.
struct ElementInterface {
    HtmlJsElement kind;
    PrStringView name;
    const PrJsMember* PR_NULLABLE members;
    uint32_t memberCount;
};

template <size_t Count>
constexpr ElementInterface interfaceOf(HtmlJsElement kind, PrStringView name, const PrJsMember (&members)[Count]) {
    return {.kind = kind, .name = name, .members = members, .memberCount = uint32_t(Count)};
}

constexpr ElementInterface bare(HtmlJsElement kind, PrStringView name) {
    return {.kind = kind, .name = name, .members = nullptr, .memberCount = 0};
}

constexpr ElementInterface kElementInterfaces[] = {
    interfaceOf(HtmlJsElement_Body, "HTMLBodyElement", kBodyMembers),
    interfaceOf(HtmlJsElement_Br, "HTMLBRElement", kBrMembers),
    interfaceOf(HtmlJsElement_Canvas, "HTMLCanvasElement", kCanvasMembers),
    interfaceOf(HtmlJsElement_Data, "HTMLDataElement", kDataMembers),
    interfaceOf(HtmlJsElement_DataList, "HTMLDataListElement", kDataListMembers),
    interfaceOf(HtmlJsElement_Div, "HTMLDivElement", kDivMembers),
    interfaceOf(HtmlJsElement_DList, "HTMLDListElement", kDListMembers),
    interfaceOf(HtmlJsElement_Embed, "HTMLEmbedElement", kEmbedMembers),
    interfaceOf(HtmlJsElement_Font, "HTMLFontElement", kFontMembers),
    interfaceOf(HtmlJsElement_Frame, "HTMLFrameElement", kFrameMembers),
    interfaceOf(HtmlJsElement_FrameSet, "HTMLFrameSetElement", kFrameSetMembers),
    bare(HtmlJsElement_Head, "HTMLHeadElement"),
    interfaceOf(HtmlJsElement_Heading, "HTMLHeadingElement", kHeadingMembers),
    interfaceOf(HtmlJsElement_Hr, "HTMLHRElement", kHrMembers),
    interfaceOf(HtmlJsElement_Html, "HTMLHtmlElement", kHtmlMembers),
    interfaceOf(HtmlJsElement_IFrame, "HTMLIFrameElement", kIFrameMembers),
    interfaceOf(HtmlJsElement_Li, "HTMLLIElement", kLiMembers),
    interfaceOf(HtmlJsElement_Map, "HTMLMapElement", kMapMembers),
    interfaceOf(HtmlJsElement_Marquee, "HTMLMarqueeElement", kMarqueeMembers),
    interfaceOf(HtmlJsElement_Menu, "HTMLMenuElement", kMenuMembers),
    interfaceOf(HtmlJsElement_Mod, "HTMLModElement", kModMembers),
    interfaceOf(HtmlJsElement_Object, "HTMLObjectElement", kObjectMembers),
    interfaceOf(HtmlJsElement_OList, "HTMLOListElement", kOListMembers),
    interfaceOf(HtmlJsElement_OptGroup, "HTMLOptGroupElement", kOptGroupMembers),
    interfaceOf(HtmlJsElement_Paragraph, "HTMLParagraphElement", kParagraphMembers),
    interfaceOf(HtmlJsElement_Param, "HTMLParamElement", kParamMembers),
    interfaceOf(HtmlJsElement_Pre, "HTMLPreElement", kPreMembers),
    interfaceOf(HtmlJsElement_Quote, "HTMLQuoteElement", kQuoteMembers),
    bare(HtmlJsElement_Span, "HTMLSpanElement"),
    interfaceOf(HtmlJsElement_TableCaption, "HTMLTableCaptionElement", kTableCaptionMembers),
    interfaceOf(HtmlJsElement_TableCell, "HTMLTableCellElement", kTableCellMembers),
    interfaceOf(HtmlJsElement_TableCol, "HTMLTableColElement", kTableColMembers),
    interfaceOf(HtmlJsElement_Table, "HTMLTableElement", kTableMembers),
    interfaceOf(HtmlJsElement_TableRow, "HTMLTableRowElement", kTableRowMembers),
    interfaceOf(HtmlJsElement_TableSection, "HTMLTableSectionElement", kTableSectionMembers),
    interfaceOf(HtmlJsElement_Time, "HTMLTimeElement", kTimeMembers),
    interfaceOf(HtmlJsElement_Title, "HTMLTitleElement", kTitleMembers),
    interfaceOf(HtmlJsElement_Track, "HTMLTrackElement", kTrackMembers),
    interfaceOf(HtmlJsElement_UList, "HTMLUListElement", kUListMembers),
    bare(HtmlJsElement_Unknown, "HTMLUnknownElement"),
    interfaceOf(HtmlJsElement_Anchor, "HTMLAnchorElement", kAnchorMembers),
    interfaceOf(HtmlJsElement_Area, "HTMLAreaElement", kAreaMembers),
    interfaceOf(HtmlJsElement_Base, "HTMLBaseElement", kBaseMembers),
    interfaceOf(HtmlJsElement_Dialog, "HTMLDialogElement", kDialogMembers),
    interfaceOf(HtmlJsElement_Image, "HTMLImageElement", kImageMembers),
    interfaceOf(HtmlJsElement_Link, "HTMLLinkElement", kLinkMembers),
    interfaceOf(HtmlJsElement_Meta, "HTMLMetaElement", kMetaMembers),
    bare(HtmlJsElement_Picture, "HTMLPictureElement"),
    interfaceOf(HtmlJsElement_Script, "HTMLScriptElement", kScriptMembers),
    interfaceOf(HtmlJsElement_Slot, "HTMLSlotElement", kSlotMembers),
    interfaceOf(HtmlJsElement_Source, "HTMLSourceElement", kSourceMembers),
    interfaceOf(HtmlJsElement_Style, "HTMLStyleElement", kStyleMembers),
    interfaceOf(HtmlJsElement_Template, "HTMLTemplateElement", kTemplateMembers),
};
static_assert(countOf(kElementInterfaces) + kHtmlJsFormInterfaceCount + kHtmlJsMediaInterfaceCount ==
    HtmlJsElement_Count);

// The interface of an element, by its tag (html/#elements-3), or HtmlJsElement_Count for HTMLElement's. An element of
// an unknown name is an HTMLUnknownElement unless its name is a valid custom element name.
HtmlJsElement elementInterface(PrDomElement* element) {
    switch (prDomElementTag(element)) {
        case PrDomTag_Applet:
        case PrDomTag_Bgsound:
        case PrDomTag_Keygen:
            return HtmlJsElement_Unknown;
        case PrDomTag_Unknown:
            if (prDomIsValidCustomElementName(prDomElementLocalName(element)))
                return HtmlJsElement_Count;
            return HtmlJsElement_Unknown;
        case PrDomTag_A: return HtmlJsElement_Anchor;
        case PrDomTag_Area: return HtmlJsElement_Area;
        case PrDomTag_Base: return HtmlJsElement_Base;
        case PrDomTag_Dialog: return HtmlJsElement_Dialog;
        case PrDomTag_Img: return HtmlJsElement_Image;
        case PrDomTag_Link: return HtmlJsElement_Link;
        case PrDomTag_Meta: return HtmlJsElement_Meta;
        case PrDomTag_Picture: return HtmlJsElement_Picture;
        case PrDomTag_Script: return HtmlJsElement_Script;
        case PrDomTag_Slot: return HtmlJsElement_Slot;
        case PrDomTag_Source: return HtmlJsElement_Source;
        case PrDomTag_Style: return HtmlJsElement_Style;
        case PrDomTag_Template: return HtmlJsElement_Template;
        case PrDomTag_Blockquote:
        case PrDomTag_Q:
            return HtmlJsElement_Quote;
        case PrDomTag_Body: return HtmlJsElement_Body;
        case PrDomTag_Br: return HtmlJsElement_Br;
        case PrDomTag_Canvas: return HtmlJsElement_Canvas;
        case PrDomTag_Caption: return HtmlJsElement_TableCaption;
        case PrDomTag_Col:
        case PrDomTag_Colgroup:
            return HtmlJsElement_TableCol;
        case PrDomTag_Data: return HtmlJsElement_Data;
        case PrDomTag_Datalist: return HtmlJsElement_DataList;
        case PrDomTag_Del:
        case PrDomTag_Ins:
            return HtmlJsElement_Mod;
        case PrDomTag_Div: return HtmlJsElement_Div;
        case PrDomTag_Dl: return HtmlJsElement_DList;
        case PrDomTag_Embed: return HtmlJsElement_Embed;
        case PrDomTag_Font: return HtmlJsElement_Font;
        case PrDomTag_Frame: return HtmlJsElement_Frame;
        case PrDomTag_Frameset: return HtmlJsElement_FrameSet;
        case PrDomTag_H1:
        case PrDomTag_H2:
        case PrDomTag_H3:
        case PrDomTag_H4:
        case PrDomTag_H5:
        case PrDomTag_H6:
            return HtmlJsElement_Heading;
        case PrDomTag_Head: return HtmlJsElement_Head;
        case PrDomTag_Hr: return HtmlJsElement_Hr;
        case PrDomTag_Html: return HtmlJsElement_Html;
        case PrDomTag_Iframe: return HtmlJsElement_IFrame;
        case PrDomTag_Li: return HtmlJsElement_Li;
        case PrDomTag_Listing:
        case PrDomTag_Pre:
        case PrDomTag_Xmp:
            return HtmlJsElement_Pre;
        case PrDomTag_Map: return HtmlJsElement_Map;
        case PrDomTag_Marquee: return HtmlJsElement_Marquee;
        case PrDomTag_Menu: return HtmlJsElement_Menu;
        case PrDomTag_Object: return HtmlJsElement_Object;
        case PrDomTag_Ol: return HtmlJsElement_OList;
        case PrDomTag_Optgroup: return HtmlJsElement_OptGroup;
        case PrDomTag_P: return HtmlJsElement_Paragraph;
        case PrDomTag_Param: return HtmlJsElement_Param;
        case PrDomTag_Span: return HtmlJsElement_Span;
        case PrDomTag_Table: return HtmlJsElement_Table;
        case PrDomTag_Tbody:
        case PrDomTag_Tfoot:
        case PrDomTag_Thead:
            return HtmlJsElement_TableSection;
        case PrDomTag_Td:
        case PrDomTag_Th:
            return HtmlJsElement_TableCell;
        case PrDomTag_Time: return HtmlJsElement_Time;
        case PrDomTag_Title: return HtmlJsElement_Title;
        case PrDomTag_Tr: return HtmlJsElement_TableRow;
        case PrDomTag_Track: return HtmlJsElement_Track;
        case PrDomTag_Ul: return HtmlJsElement_UList;
        case PrDomTag_Audio:
        case PrDomTag_Video:
            return htmlJsMediaElementInterface(element);
        default: return htmlJsFormElementInterface(element);
    }
}

// HTMLOrSVGElement's members, which HTML, SVG and MathML elements share.
constexpr PrJsMember kHtmlOrSvgElementMembers[] = {
    jsAttribute("dataset", dataset),
    jsAttribute("tabIndex", tabIndex, setTabIndex),
    jsReflectBoolMember<"autofocus", "autofocus">(),
    jsOperation("focus", 0, focus),
    jsOperation("blur", 0, blur),
};

// Gives the realm's element interface `name` the members that HTML's elements share with it.
void defineHtmlOrSvgElement(HtmlJsRealm* realm, PrStringView name) {
    jsExtendClass(realm->realm, name, kHtmlOrSvgElementMembers, realm);
    // The interfaces that include HTMLOrSVGElement include ElementCSSInlineStyle too.
    prCssJsDefineInlineStyle(realm->css, name);
    prDomJsDefineEventHandlerMixins(realm->dom, name, PrDomEventHandlerMixin_Global);
}

} // namespace

void htmlJsElementClasses(HtmlJsEngine* engine) {
    const PrJsHostClass* htmlElement = &engine->classes[HtmlJsClass_Element];
    for (const ElementInterface& interface : kElementInterfaces)
        engine->elements[interface.kind] = jsDerivedClass(*htmlElement, htmlElement, interface.name);
}

const PrJsHostClass* htmlJsElementClass(HtmlJsEngine* engine, PrDomElement* element) {
    HtmlJsElement kind = elementInterface(element);
    return kind != HtmlJsElement_Count ? &engine->elements[kind] : &engine->classes[HtmlJsClass_Element];
}

void htmlJsDefineForeignElements(HtmlJsRealm* realm) {
    defineHtmlOrSvgElement(realm, "MathMLElement");
    jsExtendClass(realm->realm, "MathMLAnchorElement", kMathMlAnchorMembers, realm);
    defineHtmlOrSvgElement(realm, "SVGElement");
    jsExtendClass(realm->realm, "SVGAElement", kSvgAnchorMembers, realm);
}

void htmlJsDefineElements(HtmlJsRealm* realm) {
    PrJsRealm* jsRealm = realm->realm;
    const PrJsClassDesc htmlElement = {
        .name = "HTMLElement",
        .parent = "Element",
        .hostClass = &realm->engine->classes[HtmlJsClass_Element],
        .constructor = htmlJsElementConstruct,
        .members = kHtmlElementMembers,
        .memberCount = countOf(kHtmlElementMembers),
    };
    prJsRealmDefineClass(jsRealm, &htmlElement, realm);
    defineHtmlOrSvgElement(realm, "HTMLElement");
    for (const ElementInterface& interface : kElementInterfaces) {
        const PrJsClassDesc desc = {
            .name = interface.name,
            .parent = "HTMLElement",
            .hostClass = &realm->engine->elements[interface.kind],
            .members = interface.members,
            .memberCount = interface.memberCount,
        };
        prJsRealmDefineClass(jsRealm, &desc, realm);
    }
    prJsRealmDefineLegacyFactory(jsRealm, "HTMLImageElement", "Image", 0, imageFactory, realm);
    // The body's and the frameset's event handlers of WindowEventHandlers (html/#windoweventhandlers).
    prDomJsDefineEventHandlerMixins(realm->dom, "HTMLBodyElement", PrDomEventHandlerMixin_Window);
    prDomJsDefineEventHandlerMixins(realm->dom, "HTMLFrameSetElement", PrDomEventHandlerMixin_Window);
    const PrJsClassDesc stringMap = {.name = "DOMStringMap", .hostClass = &kDatasetClass};
    prJsRealmDefineClass(jsRealm, &stringMap, realm);
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
