// Forms in lib/js (html_forms_js.h). A form and a select are collections of their own: their wrappers' indices are
// their listed elements and their options, and a form's names are its elements' and its past names'. The form controls'
// collections and RadioNodeList derive from the DOM's HTMLCollection and NodeList, whose handles they share.

#include "html/js/src/html_forms_js.h"

#include "pr/count_of.h"
#include "pr/dom_js_binding.h"
#include "pr/dom_reflect_js.h"
#include "pr/dom_tag.h"
#include "pr/float.h"
#include "pr/html_forms.h"
#include "pr/js_binding.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/webidl_js.h"
#include "pr/webidl_js_binding.h"

#include "html/js/src/html_elements_js.h"
#include "html/js/src/html_reflect_js.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace pr;

namespace {

// The internal values of a form element's wrapper at which its interface keeps its [SameObject] members.
constexpr uint32_t kInternalFirst = kHtmlJsElementInternalCount;          // elements, options or htmlFor
constexpr uint32_t kInternalSecond = kHtmlJsElementInternalCount + 1;     // relList or selectedOptions
constexpr uint32_t kInternalLabels = kHtmlJsElementInternalCount + 2;     // labels
constexpr uint32_t kInternalRadioLists = kHtmlJsElementInternalCount + 3; // a form's RadioNodeLists, by name

// The internal value of a form's controls collection's wrapper: its RadioNodeLists, by name.
constexpr uint32_t kInternalCollectionRadioLists = 0;

// The internal value of a FormDataEvent's wrapper: its formData.
constexpr uint32_t kInternalFormData = kPrDomJsInternalCount;

HtmlJsRealm* realmOf(void* PR_NULLABLE context) {
    return static_cast<HtmlJsRealm*>(context);
}

PrJsValue text(PrJsRealm* realm, PrStringView value) {
    return prJsString(prJsRealmHeap(realm), value);
}

// A string that the caller owns, which this frees.
PrJsValue takeText(PrJsRealm* realm, PrRawString value) {
    PrJsValue string = text(realm, prRawStringView(&value));
    prRawStringReset(&value);
    return string;
}

bool typeError(PrJsRealm* realm, PrStringView message) {
    return prJsThrowError(realm, PrJsErrorKind_TypeError, message);
}

PrJsValue elementValue(HtmlJsRealm* realm, PrDomElement* PR_NULLABLE element) {
    if (element == nullptr)
        return prJsNull();
    return prJsObjectValue(prDomJsWrap(realm->dom, prDomElementAsEventTarget(element)));
}

PrJsValue formValue(HtmlJsRealm* realm, PrHtmlFormElement* PR_NULLABLE form) {
    return elementValue(realm, form != nullptr ? prHtmlFormElementAsElement(form) : nullptr);
}

// The element that the call's `this` is, of the interface that `Query` casts to.
template <typename T, T* PR_NULLABLE (*Query)(PrDomEventTarget* PR_NULLABLE)>
T* PR_NULLABLE thisOf(HtmlJsRealm* realm, PrJsCall* call, HtmlJsElement kind) {
    void* handle = prJsCallThisHandle(call, &realm->engine->elements[kind]);
    return handle != nullptr ? Query(static_cast<PrDomEventTarget*>(handle)) : nullptr;
}

// The HTML element that a value is the wrapper of, or null for any other value.
PrHtmlElement* PR_NULLABLE htmlElementOf(HtmlJsRealm* realm, PrJsValue value) {
    void* handle = prJsValueHandle(value, &realm->engine->classes[HtmlJsClass_Element]);
    return handle != nullptr ? prHtmlElementQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
}

// The same object at each read, which `make(home)` makes with the engine's realm of the wrapper (jsSameObject), and the
// wrapper keeps at `Internal`.
template <uint32_t Internal, typename Make>
bool sameObject(PrJsCall* call, Make make) {
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    return prJsCallReturn(call, jsSameObject(wrapper, Internal, [&](PrJsRealm* home) { return make(htmlJsRealmOf(home)); }));
}

// ---------------------------------------------------------------------------------------------------------------------
// The members that form controls share

// The keywords of the enumerated attributes that reflect limited to only known values. A form's attributes default to
// their first state, and a submitter's override nothing while they are missing.
constexpr PrStringView kAutocompleteKeywords[] = {"on", "off"};
constexpr PrStringView kEnctypeKeywords[] = {"application/x-www-form-urlencoded", "multipart/form-data", "text/plain"};
constexpr PrStringView kMethodKeywords[] = {"get", "post", "dialog"};
constexpr PrStringView kColorSpaceKeywords[] = {"limited-srgb", "display-p3"};
constexpr JsReflectedKeywords kAutocomplete = {kAutocompleteKeywords, 2, "on", "on"};
constexpr JsReflectedKeywords kEnctype = {
    kEnctypeKeywords, 3, "application/x-www-form-urlencoded", "application/x-www-form-urlencoded",
};
constexpr JsReflectedKeywords kFormEnctype = {kEnctypeKeywords, 3, "", "application/x-www-form-urlencoded"};
constexpr JsReflectedKeywords kMethod = {kMethodKeywords, 3, "get", "get"};
constexpr JsReflectedKeywords kFormMethod = {kMethodKeywords, 3, "", "get"};
constexpr JsReflectedKeywords kColorSpace = {kColorSpaceKeywords, 2, "limited-srgb", "limited-srgb"};

// form (html/#dom-fae-form), the element's form owner.
bool elementForm(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlElement* element = htmlJsReflectElement(call);
    return element != nullptr && prJsCallReturn(call, formValue(realmOf(context), prHtmlElementForm(element)));
}

// labels (html/#dom-lfe-labels), the same NodeList at each read, or null for an element that no label can label.
bool elementLabels(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlElement* element = htmlJsReflectElement(call);
    if (element == nullptr)
        return false;
    // An element is labelable or not as its type says when it is read, and the list is made once, when first needed.
    if (!prHtmlElementIsLabelable(element))
        return prJsCallReturn(call, prJsNull());
    return sameObject<kInternalLabels>(call, [&](HtmlJsRealm* home) {
        PrDomNodeList* list = prHtmlElementLabels(element);
        return prJsObjectValue(prDomJsWrapNodeList(home->dom, list, prHtmlElementAsNode(element), nullptr));
    });
}

// action and formAction, which name the document's URL while the attribute is missing or empty. The setter is a
// USVString attribute's.
template <JsName Name>
bool formActionUrl(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlElement* element = htmlJsReflectElement(call);
    return element != nullptr &&
        prJsCallReturn(call, takeText(prJsCallRealm(call), prHtmlElementFormActionUrl(element, Name.view())));
}

// The type of an element whose type is its local name, as a fieldset's is.
template <JsName Type>
bool fixedType(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    return htmlJsReflectElement(call) != nullptr && prJsCallReturn(call, text(prJsCallRealm(call), Type.view()));
}

// The setter of a double attribute of a progress or a meter element, which throws a TypeError for a value that is not
// finite.
template <JsName Name>
bool setReflectedDouble(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrHtmlElement* element = htmlJsReflectElement(call);
    double value = 0;
    if (element == nullptr || !prJsValueToNumber(realm, prJsCallArg(call, 0), &value))
        return false;
    if (prHtmlElementSetReflectedDouble(element, Name.view(), value) != PrStatus_Ok)
        return typeError(realm, "The value is not finite");
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// RadioNodeList (html/#radionodelist) and HTMLFormControlsCollection (html/#htmlformcontrolscollection)

// The radio of a list whose value is `value`, or the checked radio for the null view.
PrHtmlInputElement* PR_NULLABLE findRadio(PrDomNodeList* list, PrStringView value) {
    for (uint32_t i = 0; i < prDomNodeListLength(list); ++i) {
        PrHtmlInputElement* input = prHtmlInputElementQuery(prDomNodeAsEventTarget(prDomNodeListNodeAt(list, i)));
        if (input == nullptr || prHtmlInputElementType(input) != PrDomInputType_Radio)
            continue;
        if (value.data == nullptr) {
            if (prHtmlInputElementChecked(input))
                return input;
            continue;
        }
        PrStringView own = prDomElementGetAttribute(prHtmlInputElementAsElement(input), "value");
        if (own.data == nullptr ? value == "on" : own == value)
            return input;
    }
    return nullptr;
}

PrDomNodeList* PR_NULLABLE thisRadioList(HtmlJsRealm* realm, PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &realm->engine->classes[HtmlJsClass_RadioNodeList]);
    return handle != nullptr ? prDomJsNodeListFromHandle(handle) : nullptr;
}

// value (html/#dom-radionodelist-value): the value of the checked radio, or the empty string if none is checked.
bool radioValue(void* PR_NULLABLE context, PrJsCall* call) {
    PrDomNodeList* list = thisRadioList(realmOf(context), call);
    if (list == nullptr)
        return false;
    PrHtmlInputElement* checked = findRadio(list, PrStringView{});
    if (checked == nullptr)
        return prJsCallReturn(call, text(prJsCallRealm(call), ""));
    return prJsCallReturn(call, takeText(prJsCallRealm(call), prHtmlInputElementValue(checked)));
}

// Checks the first radio whose value is the given value.
bool setRadioValue(void* PR_NULLABLE context, PrJsCall* call) {
    PrDomNodeList* list = thisRadioList(realmOf(context), call);
    PrStringView value = {};
    if (list == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &value))
        return false;
    if (PrHtmlInputElement* radio = findRadio(list, value))
        prHtmlInputElementSetChecked(radio, true);
    return true;
}

// The radios of a form that share a name, as the form's named getter and its collection's give them, whose wrapper
// lives by the form's tree.
PrJsValue radioNodeList(HtmlJsRealm* realm, PrHtmlFormElement* form, PrDomNodeList* list) {
    PrDomNode* node = prDomElementAsNode(prHtmlFormElementAsElement(form));
    return prJsObjectValue(prDomJsWrapNodeList(realm->dom, list, node,
        &realm->engine->classes[HtmlJsClass_RadioNodeList]));
}

// The RadioNodeList of the controls of `form` named `name`, which the map that `wrapper` keeps at `internal` holds, so
// that each read of the name gives the same list (html/#dom-htmlformcontrolscollection-nameditem,
// html/#dom-form-nameditem).
PrJsValue sameRadioNodeList(HtmlJsRealm* realm, PrJsRealm* jsRealm, PrJsObject* wrapper, uint32_t internal,
        PrHtmlFormElement* form, PrStringView name) {
    PrJsObject* lists = jsBacking(wrapper, internal, true);
    PrJsValue key = prJsString(prJsRealmHeap(jsRealm), name);
    PrJsValue list = prJsUndefined();
    if (prJsCollectionHas(lists, key, &list))
        return list;
    list = radioNodeList(realm, form, prHtmlFormElementRadioNodeList(form, name, false));
    prJsCollectionSet(lists, key, list);
    return list;
}

// The named getter of a form's controls (html/#dom-htmlformcontrolscollection-nameditem): the one control of the name,
// or a RadioNodeList of several. A collection's controls are those of one form, which the first of them names.
bool controlsNamed(PrJsRealm* jsRealm, void* handle, PrStringView name, PrJsValue* out) {
    PrDomHtmlCollection* collection = prDomJsHtmlCollectionFromHandle(handle);
    if (name.size == 0)
        return false;
    PrDomElement* found = nullptr;
    uint32_t count = 0;
    for (uint32_t i = 0; i < prDomHtmlCollectionLength(collection); ++i) {
        PrDomElement* element = prDomHtmlCollectionElementAt(collection, i);
        if (prDomElementGetAttribute(element, "id") == name || prDomElementGetAttribute(element, "name") == name) {
            found = found != nullptr ? found : element;
            ++count;
        }
    }
    if (count == 0)
        return false;
    HtmlJsRealm* realm = htmlJsRealmOf(jsRealm);
    if (count == 1) {
        *out = elementValue(realm, found);
        return true;
    }
    PrHtmlFormElement* form = prHtmlElementForm(prHtmlElementQuery(prDomElementAsEventTarget(found)));
    PrJsObject* wrapper = prJsWrap(jsRealm, &realm->engine->classes[HtmlJsClass_FormControlsCollection], handle);
    *out = sameRadioNodeList(realm, jsRealm, wrapper, kInternalCollectionRadioLists, form, name);
    return true;
}

void controlsNames(PrJsRealm* realm, void* handle, PrJsNameFn add, void* PR_NULLABLE context) {
    (void)realm;
    const PrDomHtmlCollection* collection = prDomJsHtmlCollectionFromHandle(handle);
    RawArray<PrStringView> names{};
    names.resize(prDomHtmlCollectionNames(collection, nullptr, 0));
    prDomHtmlCollectionNames(collection, names.data, names.count);
    for (uint32_t i = 0; i < names.count; ++i)
        add(context, names.data[i]);
    names.reset();
}

// namedItem (html/#dom-htmlformcontrolscollection-nameditem), which gives null where the named getter gives none.
bool controlsNamedItem(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    void* handle = prJsCallThisHandle(call, &realm->engine->classes[HtmlJsClass_FormControlsCollection]);
    PrStringView name = {};
    if (handle == nullptr || !prJsValueToString(jsRealm, prJsCallArg(call, 0), &name))
        return false;
    PrJsValue value = prJsNull();
    controlsNamed(jsRealm, handle, name, &value);
    return prJsCallReturn(call, value);
}

// ---------------------------------------------------------------------------------------------------------------------
// HTMLFormElement (html/#htmlformelement)

PrHtmlFormElement* formOf(void* handle) {
    PrHtmlFormElement* form = prHtmlFormElementQuery(static_cast<PrDomEventTarget*>(handle));
    PR_ASSERT(form != nullptr);
    return form;
}

PrHtmlFormElement* PR_NULLABLE thisForm(HtmlJsRealm* realm, PrJsCall* call) {
    return thisOf<PrHtmlFormElement, prHtmlFormElementQuery>(realm, call, HtmlJsElement_Form);
}

// elements (html/#dom-form-elements), the same collection at each read.
bool formElements(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlFormElement* form = thisForm(realm, call);
    return form != nullptr && sameObject<kInternalFirst>(call, [&](HtmlJsRealm* home) {
        return prJsObjectValue(prDomJsWrapHtmlCollection(home->dom, prHtmlFormElementElements(form),
            &realm->engine->classes[HtmlJsClass_FormControlsCollection]));
    });
}

bool formLengthGetter(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlFormElement* form = thisForm(realmOf(context), call);
    return form != nullptr && prJsCallReturn(call, prJsNumber(prHtmlFormElementLength(form)));
}

// submit() (html/#dom-form-submit).
bool formSubmit(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlFormElement* form = thisForm(realmOf(context), call);
    if (form == nullptr)
        return false;
    prHtmlFormElementSubmit(form);
    return prJsCallReturn(call, prJsUndefined());
}

// requestSubmit(optional HTMLElement? submitter = null) (html/#dom-form-requestsubmit).
bool formRequestSubmit(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrHtmlFormElement* form = thisForm(realm, call);
    if (form == nullptr)
        return false;
    PrHtmlElement* submitter = nullptr;
    PrJsValue given = prJsCallArg(call, 0);
    if (!prJsValueIsUndefined(given) && !prJsValueIsNull(given)) {
        submitter = htmlElementOf(realm, given);
        if (submitter == nullptr)
            return typeError(jsRealm, "The submitter is not an HTMLElement");
    }
    switch (prHtmlFormElementRequestSubmit(form, submitter)) {
        case PrStatus_Ok:
            return prJsCallReturn(call, prJsUndefined());
        case PrStatus_WrongType:
            return typeError(jsRealm, "The submitter is not a submit button");
        default:
            return prWebIdlJsThrow(jsRealm, "NotFoundError", "The submitter is not the form's");
    }
}

// A form's indexed properties, its listed elements (html/#dom-form-item).
bool formIndex(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* out) {
    PrDomElement* element = prHtmlFormElementItem(formOf(handle), index);
    if (element == nullptr)
        return false;
    *out = elementValue(htmlJsRealmOf(realm), element);
    return true;
}

// A form's named properties (html/#dom-form-nameditem): the one element of the name, or a RadioNodeList of several.
bool formNamed(PrJsRealm* jsRealm, void* handle, PrStringView name, PrJsValue* out) {
    PrHtmlFormElement* form = formOf(handle);
    HtmlJsRealm* realm = htmlJsRealmOf(jsRealm);
    PrDomElement* element = nullptr;
    uint32_t count = prHtmlFormElementNamedItem(form, name, &element);
    if (count == 0)
        return false;
    if (count == 1) {
        *out = elementValue(realm, element);
        return true;
    }
    // The controls of the name, or else its img elements.
    PrDomNodeList* controls = prHtmlFormElementRadioNodeList(form, name, false);
    bool images = prDomNodeListLength(controls) == 0;
    prDomNodeListDestroy(controls);
    if (images) {
        *out = radioNodeList(realm, form, prHtmlFormElementRadioNodeList(form, name, true));
        return true;
    }
    PrJsObject* wrapper = prDomJsWrap(realm->dom, prDomElementAsEventTarget(prHtmlFormElementAsElement(form)));
    *out = sameRadioNodeList(realm, jsRealm, wrapper, kInternalRadioLists, form, name);
    return true;
}

void formNames(PrJsRealm* realm, void* handle, PrJsNameFn add, void* PR_NULLABLE context) {
    (void)realm;
    PrHtmlFormElement* form = formOf(handle);
    RawArray<PrRawString> names{};
    names.resize(prHtmlFormElementNames(form, nullptr, 0));
    prHtmlFormElementNames(form, names.data, names.count);
    for (uint32_t i = 0; i < names.count; ++i) {
        add(context, prRawStringView(&names.data[i]));
        prRawStringReset(&names.data[i]);
    }
    names.reset();
}

// relList (html/#dom-form-rellist), the same DOMTokenList of the rel attribute at each read.
bool formRelList(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlFormElement* form = thisForm(realm, call);
    return form != nullptr && sameObject<kInternalSecond>(call, [&](HtmlJsRealm* home) {
        PrDomTokenList* list = prHtmlElementRelList(prHtmlFormElementAsHtmlElement(form));
        return prJsObjectValue(prDomJsWrapTokenList(home->dom, prHtmlFormElementAsElement(form), list));
    });
}

// ---------------------------------------------------------------------------------------------------------------------
// The selection API of text controls (html/#textFieldSelection), which input and textarea elements share

// The input or the textarea that the call's `this` is.
PrDomElement* PR_NULLABLE thisTextControl(HtmlJsRealm* realm, PrJsCall* call) {
    PrJsValue self = prJsCallThis(call);
    void* handle = prJsValueHandle(self, &realm->engine->elements[HtmlJsElement_Input]);
    if (handle == nullptr)
        handle = prJsValueHandle(self, &realm->engine->elements[HtmlJsElement_TextArea]);
    if (handle == nullptr) {
        typeError(prJsCallRealm(call), "The receiver is not a text control");
        return nullptr;
    }
    return prDomElementQuery(static_cast<PrDomEventTarget*>(handle));
}

bool invalidState(PrJsCall* call) {
    return prWebIdlJsThrow(prJsCallRealm(call), "InvalidStateError", "The selection does not apply to the control");
}

PrStringView directionName(PrDomSelectionDirection direction) {
    switch (direction) {
        case PrDomSelectionDirection_Forwards:
            return "forward";
        case PrDomSelectionDirection_Backwards:
            return "backward";
        default:
            return "none";
    }
}

// The direction that `name` names, or none for a name that is no direction (html/#set-the-selection-range).
PrDomSelectionDirection directionFromName(PrStringView name) {
    if (name == "forward")
        return PrDomSelectionDirection_Forwards;
    if (name == "backward")
        return PrDomSelectionDirection_Backwards;
    return PrDomSelectionDirection_None;
}

// selectionStart and selectionEnd, by `Get`, which are null where the selection does not apply.
template <uint32_t (*Get)(PrDomElement*)>
bool selectionOffset(void* PR_NULLABLE context, PrJsCall* call) {
    PrDomElement* element = thisTextControl(realmOf(context), call);
    if (element == nullptr)
        return false;
    if (!prHtmlTextControlSelectionApplies(element))
        return prJsCallReturn(call, prJsNull());
    return prJsCallReturn(call, prJsNumber(Get(element)));
}

bool selectionDirection(void* PR_NULLABLE context, PrJsCall* call) {
    PrDomElement* element = thisTextControl(realmOf(context), call);
    if (element == nullptr)
        return false;
    if (!prHtmlTextControlSelectionApplies(element))
        return prJsCallReturn(call, prJsNull());
    return prJsCallReturn(call, text(prJsCallRealm(call), directionName(prHtmlTextControlSelectionDirection(element))));
}

// A nullable unsigned long, whose null is 0.
bool readOffset(PrJsRealm* realm, PrJsValue value, uint32_t* out) {
    *out = 0;
    return prJsValueIsNull(value) || prJsValueToUint32(realm, value, out);
}

// The setters of selectionStart (`Start`) and selectionEnd, which keep the end at or past the start.
template <bool Start>
bool setSelectionOffset(void* PR_NULLABLE context, PrJsCall* call) {
    PrDomElement* element = thisTextControl(realmOf(context), call);
    uint32_t offset = 0;
    if (element == nullptr || !readOffset(prJsCallRealm(call), prJsCallArg(call, 0), &offset))
        return false;
    if (!prHtmlTextControlSelectionApplies(element))
        return invalidState(call);
    PrDomSelectionDirection direction = prHtmlTextControlSelectionDirection(element);
    if (Start) {
        uint32_t end = prHtmlTextControlSelectionEnd(element);
        prHtmlTextControlSetSelectionRange(element, offset, end > offset ? end : offset, direction);
    } else {
        prHtmlTextControlSetSelectionRange(element, prHtmlTextControlSelectionStart(element), offset, direction);
    }
    return true;
}

bool setSelectionDirection(void* PR_NULLABLE context, PrJsCall* call) {
    PrDomElement* element = thisTextControl(realmOf(context), call);
    PrStringView name = {};
    PrJsValue input = prJsCallArg(call, 0);
    if (element == nullptr || (!prJsValueIsNull(input) && !prJsValueToString(prJsCallRealm(call), input, &name)))
        return false;
    if (!prHtmlTextControlSelectionApplies(element))
        return invalidState(call);
    prHtmlTextControlSetSelectionRange(element, prHtmlTextControlSelectionStart(element),
        prHtmlTextControlSelectionEnd(element), directionFromName(name));
    return true;
}

bool select(void* PR_NULLABLE context, PrJsCall* call) {
    PrDomElement* element = thisTextControl(realmOf(context), call);
    if (element == nullptr)
        return false;
    prHtmlTextControlSelect(element);
    return true;
}

// setSelectionRange(start, end, direction) (html/#dom-textarea/input-setselectionrange).
bool setSelectionRange(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrDomElement* element = thisTextControl(realmOf(context), call);
    uint32_t start = 0;
    uint32_t end = 0;
    PrStringView name = {};
    PrJsValue given = prJsCallArg(call, 2);
    if (element == nullptr || !prJsValueToUint32(realm, prJsCallArg(call, 0), &start) ||
            !prJsValueToUint32(realm, prJsCallArg(call, 1), &end) ||
            (!prJsValueIsUndefined(given) && !prJsValueToString(realm, given, &name)))
        return false;
    if (!prHtmlTextControlSelectionApplies(element))
        return invalidState(call);
    prHtmlTextControlSetSelectionRange(element, start, end, directionFromName(name));
    return true;
}

// setRangeText(replacement) and setRangeText(replacement, start, end, selectionMode)
// (html/#dom-textarea/input-setrangetext).
bool setRangeText(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrDomElement* element = thisTextControl(realmOf(context), call);
    PrStringView replacement = {};
    if (element == nullptr || !prJsValueToString(realm, prJsCallArg(call, 0), &replacement))
        return false;
    uint32_t count = prJsCallArgCount(call);
    if (count == 2)
        return typeError(realm, "setRangeText takes a start and an end together");
    bool ranged = count >= 3;
    uint32_t start = 0;
    uint32_t end = 0;
    if (ranged && (!prJsValueToUint32(realm, prJsCallArg(call, 1), &start) ||
            !prJsValueToUint32(realm, prJsCallArg(call, 2), &end)))
        return false;
    PrHtmlSelectionMode mode = PrHtmlSelectionMode_Preserve;
    PrJsValue given = prJsCallArg(call, 3);
    if (!prJsValueIsUndefined(given)) {
        PrStringView name = {};
        if (!prJsValueToString(realm, given, &name))
            return false;
        if (name == "select")
            mode = PrHtmlSelectionMode_Select;
        else if (name == "start")
            mode = PrHtmlSelectionMode_Start;
        else if (name == "end")
            mode = PrHtmlSelectionMode_End;
        else if (name != "preserve")
            return typeError(realm, "The selection mode is not a SelectionMode");
    }
    if (!prHtmlTextControlSelectionApplies(element))
        return invalidState(call);
    if (!ranged) {
        start = prHtmlTextControlSelectionStart(element);
        end = prHtmlTextControlSelectionEnd(element);
    }
    if (prHtmlTextControlSetRangeText(element, replacement, start, end, mode) != PrStatus_Ok)
        return prWebIdlJsThrow(realm, "IndexSizeError", "The start is past the end");
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// HTMLInputElement (html/#htmlinputelement)

PrHtmlInputElement* PR_NULLABLE thisInput(HtmlJsRealm* realm, PrJsCall* call) {
    return thisOf<PrHtmlInputElement, prHtmlInputElementQuery>(realm, call, HtmlJsElement_Input);
}

// type (html/#dom-input-type), limited to the known values. Its setter is a DOMString attribute's.
bool inputType(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlInputElement* input = thisInput(realmOf(context), call);
    return input != nullptr &&
        prJsCallReturn(call, text(prJsCallRealm(call), prDomInputTypeKeyword(prHtmlInputElementType(input))));
}

bool inputValue(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlInputElement* input = thisInput(realmOf(context), call);
    return input != nullptr && prJsCallReturn(call, takeText(prJsCallRealm(call), prHtmlInputElementValue(input)));
}

// value's setter, which treats null as the empty string ([LegacyNullToEmptyString]).
bool setInputValue(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrHtmlInputElement* input = thisInput(realmOf(context), call);
    PrStringView value = "";
    PrJsValue given = prJsCallArg(call, 0);
    if (input == nullptr || (!prJsValueIsNull(given) && !prJsValueToString(realm, given, &value)))
        return false;
    if (prHtmlInputElementSetValue(input, value) != PrStatus_Ok)
        return prWebIdlJsThrow(realm, "InvalidStateError", "A file input's value can only be emptied");
    return true;
}

template <bool (*Get)(const PrHtmlInputElement*)>
bool inputFlag(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlInputElement* input = thisInput(realmOf(context), call);
    return input != nullptr && prJsCallReturn(call, prJsBool(Get(input)));
}

template <void (*Set)(PrHtmlInputElement*, bool)>
bool setInputFlag(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlInputElement* input = thisInput(realmOf(context), call);
    if (input == nullptr)
        return false;
    Set(input, prJsValueToBoolean(prJsCallArg(call, 0)));
    return true;
}

template <uint32_t (*Get)(const PrHtmlInputElement*)>
bool inputNumber(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlInputElement* input = thisInput(realmOf(context), call);
    return input != nullptr && prJsCallReturn(call, prJsNumber(Get(input)));
}

template <void (*Set)(PrHtmlInputElement*, uint32_t)>
bool setInputNumber(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlInputElement* input = thisInput(realmOf(context), call);
    uint32_t value = 0;
    if (input == nullptr || !prJsValueToUint32(prJsCallRealm(call), prJsCallArg(call, 0), &value))
        return false;
    Set(input, value);
    return true;
}

bool valueAsNumber(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlInputElement* input = thisInput(realmOf(context), call);
    return input != nullptr && prJsCallReturn(call, prJsNumber(prHtmlInputElementValueAsNumber(input)));
}

bool setValueAsNumber(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrHtmlInputElement* input = thisInput(realmOf(context), call);
    double value = 0;
    if (input == nullptr || !prJsValueToNumber(realm, prJsCallArg(call, 0), &value))
        return false;
    switch (prHtmlInputElementSetValueAsNumber(input, value)) {
        case PrStatus_Ok:
            return true;
        case PrStatus_WrongType:
            return typeError(realm, "The value is infinite");
        default:
            return prWebIdlJsThrow(realm, "InvalidStateError", "valueAsNumber does not apply to the input's type");
    }
}

// valueAsDate (html/#dom-input-valueasdate), a Date or null.
bool valueAsDate(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrHtmlInputElement* input = thisInput(realmOf(context), call);
    if (input == nullptr)
        return false;
    double time = 0;
    if (!prHtmlInputElementValueAsDate(input, &time))
        return prJsCallReturn(call, prJsNull());
    return prJsCallReturn(call, prJsObjectValue(prJsObjectCreateDate(realm, time)));
}

// The setter takes null or a Date, and an invalid Date or null empties the value.
bool setValueAsDate(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrHtmlInputElement* input = thisInput(realmOf(context), call);
    if (input == nullptr)
        return false;
    double time = kPrF64Nan;
    PrJsValue given = prJsCallArg(call, 0);
    if (!prJsValueIsNull(given) && !prJsValueDateTime(given, &time))
        return typeError(realm, "The value is not a Date");
    if (prHtmlInputElementSetValueAsDate(input, time) != PrStatus_Ok)
        return prWebIdlJsThrow(realm, "InvalidStateError", "valueAsDate does not apply to the input's type");
    return true;
}

// stepUp and stepDown (html/#dom-input-stepup), by `Step`, which take an optional long that defaults to 1.
template <PrStatus (*Step)(PrHtmlInputElement*, int32_t)>
bool inputStep(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrHtmlInputElement* input = thisInput(realmOf(context), call);
    int32_t n = 1;
    PrJsValue given = prJsCallArg(call, 0);
    if (input == nullptr || (!prJsValueIsUndefined(given) && !prJsValueToInt32(realm, given, &n)))
        return false;
    if (Step(input, n) != PrStatus_Ok)
        return prWebIdlJsThrow(realm, "InvalidStateError", "The input cannot step");
    return true;
}

bool inputList(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlInputElement* input = thisInput(realm, call);
    return input != nullptr && prJsCallReturn(call, elementValue(realm, prHtmlInputElementList(input)));
}

// files (html/#dom-input-files), which is null until the File API comes, and whose setter ignores null.
bool inputFiles(void* PR_NULLABLE context, PrJsCall* call) {
    return thisInput(realmOf(context), call) != nullptr && prJsCallReturn(call, prJsNull());
}

bool setInputFiles(void* PR_NULLABLE context, PrJsCall* call) {
    return thisInput(realmOf(context), call) != nullptr;
}

// ---------------------------------------------------------------------------------------------------------------------
// HTMLButtonElement, HTMLTextAreaElement, HTMLFieldSetElement, HTMLLabelElement, HTMLOutputElement, HTMLProgressElement
// and HTMLMeterElement (html/#forms)

bool buttonType(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlButtonElement* button =
        thisOf<PrHtmlButtonElement, prHtmlButtonElementQuery>(realmOf(context), call, HtmlJsElement_Button);
    return button != nullptr && prJsCallReturn(call, text(prJsCallRealm(call), prHtmlButtonElementType(button)));
}

PrHtmlTextAreaElement* PR_NULLABLE thisTextArea(HtmlJsRealm* realm, PrJsCall* call) {
    return thisOf<PrHtmlTextAreaElement, prHtmlTextAreaElementQuery>(realm, call, HtmlJsElement_TextArea);
}

template <PrRawString (*Get)(const PrHtmlTextAreaElement*)>
bool textAreaText(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlTextAreaElement* area = thisTextArea(realmOf(context), call);
    return area != nullptr && prJsCallReturn(call, takeText(prJsCallRealm(call), Get(area)));
}

// The setters of defaultValue and value, which takes null as the empty string ([LegacyNullToEmptyString]).
template <void (*Set)(PrHtmlTextAreaElement*, PrStringView)>
bool setTextAreaText(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlTextAreaElement* area = thisTextArea(realmOf(context), call);
    PrStringView value = "";
    PrJsValue given = prJsCallArg(call, 0);
    if (area == nullptr || (!prJsValueIsNull(given) && !prJsValueToString(prJsCallRealm(call), given, &value)))
        return false;
    Set(area, value);
    return true;
}

bool textLength(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlTextAreaElement* area = thisTextArea(realmOf(context), call);
    return area != nullptr && prJsCallReturn(call, prJsNumber(prHtmlTextAreaElementTextLength(area)));
}

bool fieldSetElements(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlFieldSetElement* fieldset =
        thisOf<PrHtmlFieldSetElement, prHtmlFieldSetElementQuery>(realm, call, HtmlJsElement_FieldSet);
    return fieldset != nullptr && sameObject<kInternalFirst>(call, [&](HtmlJsRealm* home) {
        return prJsObjectValue(prDomJsWrapHtmlCollection(home->dom, prHtmlFieldSetElementElements(fieldset), nullptr));
    });
}

PrHtmlLabelElement* PR_NULLABLE thisLabel(HtmlJsRealm* realm, PrJsCall* call) {
    return thisOf<PrHtmlLabelElement, prHtmlLabelElementQuery>(realm, call, HtmlJsElement_Label);
}

bool labelControl(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlLabelElement* label = thisLabel(realm, call);
    return label != nullptr && prJsCallReturn(call, elementValue(realm, prHtmlLabelElementControl(label)));
}

// form (html/#dom-label-form), the form owner of the labeled control.
bool labelForm(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlLabelElement* label = thisLabel(realm, call);
    if (label == nullptr)
        return false;
    PrDomElement* control = prHtmlLabelElementControl(label);
    PrHtmlElement* element = control != nullptr ? prHtmlElementQuery(prDomElementAsEventTarget(control)) : nullptr;
    return prJsCallReturn(call, formValue(realm, element != nullptr ? prHtmlElementForm(element) : nullptr));
}

PrHtmlOutputElement* PR_NULLABLE thisOutput(HtmlJsRealm* realm, PrJsCall* call) {
    return thisOf<PrHtmlOutputElement, prHtmlOutputElementQuery>(realm, call, HtmlJsElement_Output);
}

// htmlFor (html/#dom-output-htmlfor), the same DOMTokenList of the for attribute at each read.
bool outputFor(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlOutputElement* output = thisOutput(realm, call);
    return output != nullptr && sameObject<kInternalFirst>(call, [&](HtmlJsRealm* home) {
        PrDomElement* element = prHtmlOutputElementAsElement(output);
        return prJsObjectValue(prDomJsWrapTokenList(home->dom, element, prDomTokenListCreate(element, "for", nullptr)));
    });
}

template <PrRawString (*Get)(const PrHtmlOutputElement*)>
bool outputText(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlOutputElement* output = thisOutput(realmOf(context), call);
    return output != nullptr && prJsCallReturn(call, takeText(prJsCallRealm(call), Get(output)));
}

template <void (*Set)(PrHtmlOutputElement*, PrStringView)>
bool setOutputText(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlOutputElement* output = thisOutput(realmOf(context), call);
    PrStringView value = {};
    if (output == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &value))
        return false;
    Set(output, value);
    return true;
}

PrHtmlProgressElement* PR_NULLABLE thisProgress(HtmlJsRealm* realm, PrJsCall* call) {
    return thisOf<PrHtmlProgressElement, prHtmlProgressElementQuery>(realm, call, HtmlJsElement_Progress);
}

// value (html/#dom-progress-value), which is zero while the progress is indeterminate.
bool progressValue(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlProgressElement* progress = thisProgress(realmOf(context), call);
    if (progress == nullptr)
        return false;
    double value = prHtmlProgressElementPosition(progress) < 0 ? 0 : prHtmlProgressElementValue(progress);
    return prJsCallReturn(call, prJsNumber(value));
}

template <double (*Get)(const PrHtmlProgressElement*)>
bool progressNumber(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlProgressElement* progress = thisProgress(realmOf(context), call);
    return progress != nullptr && prJsCallReturn(call, prJsNumber(Get(progress)));
}

template <double PrHtmlMeterValues::* Value>
bool meterValue(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMeterElement* meter =
        thisOf<PrHtmlMeterElement, prHtmlMeterElementQuery>(realmOf(context), call, HtmlJsElement_Meter);
    return meter != nullptr && prJsCallReturn(call, prJsNumber(prHtmlMeterElementValues(meter).*Value));
}

// ---------------------------------------------------------------------------------------------------------------------
// HTMLOptionElement (html/#htmloptionelement)

PrHtmlOptionElement* PR_NULLABLE thisOption(HtmlJsRealm* realm, PrJsCall* call) {
    return thisOf<PrHtmlOptionElement, prHtmlOptionElementQuery>(realm, call, HtmlJsElement_Option);
}

template <PrRawString (*Get)(const PrHtmlOptionElement*)>
bool optionText(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlOptionElement* option = thisOption(realmOf(context), call);
    return option != nullptr && prJsCallReturn(call, takeText(prJsCallRealm(call), Get(option)));
}

bool setOptionText(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlOptionElement* option = thisOption(realmOf(context), call);
    PrStringView value = {};
    if (option == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &value))
        return false;
    prHtmlOptionElementSetText(option, value);
    return true;
}

bool optionSelected(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlOptionElement* option = thisOption(realmOf(context), call);
    return option != nullptr && prJsCallReturn(call, prJsBool(prHtmlOptionElementSelected(option)));
}

bool setOptionSelected(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlOptionElement* option = thisOption(realmOf(context), call);
    if (option == nullptr)
        return false;
    prHtmlOptionElementSetSelected(option, prJsValueToBoolean(prJsCallArg(call, 0)));
    return true;
}

bool optionIndex(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlOptionElement* option = thisOption(realmOf(context), call);
    return option != nullptr && prJsCallReturn(call, prJsNumber(prHtmlOptionElementIndex(option)));
}

bool optionForm(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlOptionElement* option = thisOption(realm, call);
    return option != nullptr && prJsCallReturn(call, formValue(realm, prHtmlOptionElementForm(option)));
}

// Option(text, value, defaultSelected, selected) (html/#dom-option), the legacy factory function.
bool optionFactory(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrHtmlWindow* window = htmlJsRealmWindow(realm);
    if (!prJsCallIsConstruct(call))
        return typeError(jsRealm, "Option must be called with new");
    if (window == nullptr)
        return typeError(jsRealm, "Illegal constructor");
    PrHtmlOptionDesc desc = {};
    if (!prJsValueIsUndefined(prJsCallArg(call, 0)) && !prJsValueToString(jsRealm, prJsCallArg(call, 0), &desc.text))
        return false;
    if (!prJsValueIsUndefined(prJsCallArg(call, 1)) && !prJsValueToString(jsRealm, prJsCallArg(call, 1), &desc.value))
        return false;
    desc.defaultSelected = prJsValueToBoolean(prJsCallArg(call, 2));
    desc.selected = prJsValueToBoolean(prJsCallArg(call, 3));
    PrHtmlOptionElement* option = prHtmlOptionElementCreate(prHtmlWindowDocument(window), &desc);
    PrJsValue wrapper = elementValue(realm, prHtmlOptionElementAsElement(option));
    prDomNodeRelease(prHtmlOptionElementAsNode(option));
    return prJsCallReturn(call, wrapper);
}

// ---------------------------------------------------------------------------------------------------------------------
// HTMLSelectElement (html/#htmlselectelement) and HTMLOptionsCollection (html/#htmloptionscollection)

PrHtmlSelectElement* selectOf(void* handle) {
    PrHtmlSelectElement* select = prHtmlSelectElementQuery(static_cast<PrDomEventTarget*>(handle));
    PR_ASSERT(select != nullptr);
    return select;
}

// The select of an options collection's handle, which is the collection's root.
PrHtmlSelectElement* collectionSelect(void* handle) {
    PrDomNode* root = prDomHtmlCollectionRoot(prDomJsHtmlCollectionFromHandle(handle));
    return selectOf(prDomNodeAsEventTarget(root));
}

// The select of the call's `this`: a select's, for `Options` false, or an options collection's.
template <bool Options>
PrHtmlSelectElement* PR_NULLABLE thisSelect(HtmlJsRealm* realm, PrJsCall* call) {
    if (!Options)
        return thisOf<PrHtmlSelectElement, prHtmlSelectElementQuery>(realm, call, HtmlJsElement_Select);
    void* handle = prJsCallThisHandle(call, &realm->engine->classes[HtmlJsClass_OptionsCollection]);
    return handle != nullptr ? collectionSelect(handle) : nullptr;
}

template <bool Options>
bool selectLength(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlSelectElement* select = thisSelect<Options>(realmOf(context), call);
    return select != nullptr && prJsCallReturn(call, prJsNumber(prHtmlSelectElementLength(select)));
}

template <bool Options>
bool setSelectLength(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlSelectElement* select = thisSelect<Options>(realmOf(context), call);
    uint32_t length = 0;
    if (select == nullptr || !prJsValueToUint32(prJsCallRealm(call), prJsCallArg(call, 0), &length))
        return false;
    prHtmlSelectElementSetLength(select, length);
    return true;
}

template <bool Options>
bool selectedIndex(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlSelectElement* select = thisSelect<Options>(realmOf(context), call);
    return select != nullptr && prJsCallReturn(call, prJsNumber(prHtmlSelectElementSelectedIndex(select)));
}

template <bool Options>
bool setSelectedIndex(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlSelectElement* select = thisSelect<Options>(realmOf(context), call);
    int32_t index = 0;
    if (select == nullptr || !prJsValueToInt32(prJsCallRealm(call), prJsCallArg(call, 0), &index))
        return false;
    prHtmlSelectElementSetSelectedIndex(select, index);
    return true;
}

// add(element, before) (html/#dom-htmloptionscollection-add): an option or an optgroup, before an element, an index or
// nothing.
template <bool Options>
bool selectAdd(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrHtmlSelectElement* select = thisSelect<Options>(realm, call);
    if (select == nullptr)
        return false;
    PrHtmlElement* element = htmlElementOf(realm, prJsCallArg(call, 0));
    PrDomTag tag = element != nullptr ? prDomElementTag(prHtmlElementAsElement(element)) : PrDomTag_Unknown;
    if (tag != PrDomTag_Option && tag != PrDomTag_Optgroup)
        return typeError(jsRealm, "add takes an option or an optgroup");
    PrJsValue before = prJsCallArg(call, 1);
    PrStatus status = PrStatus_Ok;
    if (prJsValueIsNull(before) || prJsValueIsUndefined(before)) {
        status = prHtmlSelectElementAdd(select, element, nullptr);
    } else if (prJsValueObject(before) != nullptr) {
        PrHtmlElement* reference = htmlElementOf(realm, before);
        if (reference == nullptr)
            return typeError(jsRealm, "The reference is not an HTML element");
        status = prHtmlSelectElementAdd(select, element, reference);
    } else {
        int32_t index = 0;
        if (!prJsValueToInt32(jsRealm, before, &index))
            return false;
        if (index < 0)
            status = prHtmlSelectElementAdd(select, element, nullptr);
        else
            status = prHtmlSelectElementAddAt(select, element, uint32_t(index));
    }
    return status == PrStatus_Ok || webIdlJsThrowStatus(call, status);
}

// remove(index) on either. A select's remove() with no argument is ChildNode's.
template <bool Options>
bool selectRemove(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrHtmlSelectElement* select = thisSelect<Options>(realmOf(context), call);
    if (select == nullptr)
        return false;
    if (prJsCallArgCount(call) == 0) {
        if (Options)
            return typeError(realm, "remove takes an index");
        prDomNodeRemove(prHtmlSelectElementAsNode(select));
        return true;
    }
    int32_t index = 0;
    if (!prJsValueToInt32(realm, prJsCallArg(call, 0), &index))
        return false;
    prHtmlSelectElementRemove(select, index);
    return true;
}

// The indexed properties that a select and its options collection share, its options (html/#htmloptionscollection), and
// their setter (html/#dom-htmloptionscollection-setter).
bool optionAt(PrJsRealm* realm, PrHtmlSelectElement* select, uint32_t index, PrJsValue* out) {
    PrHtmlOptionElement* option = prHtmlSelectElementItem(select, index);
    if (option == nullptr)
        return false;
    *out = elementValue(htmlJsRealmOf(realm), prHtmlOptionElementAsElement(option));
    return true;
}

bool setOptionAt(PrJsRealm* jsRealm, PrHtmlSelectElement* select, uint32_t index, PrJsValue value) {
    HtmlJsRealm* realm = htmlJsRealmOf(jsRealm);
    PrHtmlOptionElement* option = nullptr;
    if (!prJsValueIsNull(value) && !prJsValueIsUndefined(value)) {
        void* handle = prJsValueHandle(value, &realm->engine->elements[HtmlJsElement_Option]);
        if (handle == nullptr)
            return typeError(jsRealm, "The value is not an option");
        option = prHtmlOptionElementQuery(static_cast<PrDomEventTarget*>(handle));
    }
    PrStatus status = prHtmlSelectElementSetItem(select, index, option);
    if (status == PrStatus_Ok)
        return true;
    return prWebIdlJsThrow(jsRealm, "HierarchyRequestError", "The option cannot be set there");
}

bool selectIndex(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* out) {
    return optionAt(realm, selectOf(handle), index, out);
}

bool selectIndexSet(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue value) {
    return setOptionAt(realm, selectOf(handle), index, value);
}

bool optionsIndex(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* out) {
    return optionAt(realm, collectionSelect(handle), index, out);
}

bool optionsIndexSet(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue value) {
    return setOptionAt(realm, collectionSelect(handle), index, value);
}

// options (html/#dom-select-options) and selectedOptions (html/#dom-select-selectedoptions), the same collections at
// each read.
bool selectOptions(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlSelectElement* select = thisSelect<false>(realm, call);
    return select != nullptr && sameObject<kInternalFirst>(call, [&](HtmlJsRealm* home) {
        return prJsObjectValue(prDomJsWrapHtmlCollection(home->dom, prHtmlSelectElementOptions(select),
            &realm->engine->classes[HtmlJsClass_OptionsCollection]));
    });
}

bool selectSelectedOptions(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlSelectElement* select = thisSelect<false>(realm, call);
    return select != nullptr && sameObject<kInternalSecond>(call, [&](HtmlJsRealm* home) {
        return prJsObjectValue(prDomJsWrapHtmlCollection(home->dom, prHtmlSelectElementSelectedOptions(select), nullptr));
    });
}

bool selectType(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlSelectElement* select = thisSelect<false>(realmOf(context), call);
    return select != nullptr && prJsCallReturn(call, text(prJsCallRealm(call), prHtmlSelectElementType(select)));
}

bool selectItem(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlSelectElement* select = thisSelect<false>(realm, call);
    uint32_t index = 0;
    if (select == nullptr || !prJsValueToUint32(prJsCallRealm(call), prJsCallArg(call, 0), &index))
        return false;
    PrHtmlOptionElement* option = prHtmlSelectElementItem(select, index);
    return prJsCallReturn(call, elementValue(realm, option != nullptr ? prHtmlOptionElementAsElement(option) : nullptr));
}

bool selectNamedItem(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlSelectElement* select = thisSelect<false>(realm, call);
    PrStringView name = {};
    if (select == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &name))
        return false;
    PrDomHtmlCollection* options = prHtmlSelectElementOptions(select);
    PrDomElement* element = prDomHtmlCollectionNamedItem(options, name);
    prDomHtmlCollectionDestroy(options);
    return prJsCallReturn(call, elementValue(realm, element));
}

bool selectValue(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlSelectElement* select = thisSelect<false>(realmOf(context), call);
    return select != nullptr && prJsCallReturn(call, takeText(prJsCallRealm(call), prHtmlSelectElementValue(select)));
}

bool setSelectValue(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlSelectElement* select = thisSelect<false>(realmOf(context), call);
    PrStringView value = {};
    if (select == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &value))
        return false;
    prHtmlSelectElementSetValue(select, value);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// FormData (xhr/#interface-formdata)

PrHtmlFormData* formDataOf(void* handle) {
    return static_cast<PrHtmlFormData*>(handle);
}

// The entry at `index`, which a pair iterator reads (webidl/#dfn-value-pairs-to-iterate-over).
bool formDataPair(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* key, PrJsValue* value) {
    PrStringView name = {};
    PrStringView item = {};
    if (!prHtmlFormDataEntry(formDataOf(handle), index, &name, &item))
        return false;
    *key = text(realm, name);
    *value = text(realm, item);
    return true;
}

constexpr PrJsHostClass kFormDataClass = {
    .name = "FormData",
    .retainFn = [](void* handle) { prHtmlFormDataRetain(formDataOf(handle)); },
    .releaseFn = [](void* handle) { prHtmlFormDataRelease(formDataOf(handle)); },
    .pairFn = formDataPair,
};

PrHtmlFormData* PR_NULLABLE thisFormData(PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kFormDataClass);
    return handle != nullptr ? formDataOf(handle) : nullptr;
}

// constructor(optional HTMLFormElement form, optional HTMLElement? submitter = null) (xhr/#dom-formdata).
bool formDataConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(jsRealm, "FormData must be called with new");
    PrHtmlFormElement* form = nullptr;
    PrHtmlElement* submitter = nullptr;
    if (!prJsValueIsUndefined(prJsCallArg(call, 0))) {
        void* handle = prJsValueHandle(prJsCallArg(call, 0), &realm->engine->elements[HtmlJsElement_Form]);
        if (handle == nullptr)
            return typeError(jsRealm, "The form is not an HTMLFormElement");
        form = formOf(handle);
    }
    PrJsValue given = prJsCallArg(call, 1);
    if (!prJsValueIsUndefined(given) && !prJsValueIsNull(given)) {
        submitter = htmlElementOf(realm, given);
        if (submitter == nullptr)
            return typeError(jsRealm, "The submitter is not an HTMLElement");
    }
    PrHtmlFormData* data = nullptr;
    switch (prHtmlFormDataCreate(form, submitter, &data)) {
        case PrStatus_Ok:
            break;
        case PrStatus_WrongType:
            return typeError(jsRealm, "The submitter is not a submit button");
        case PrStatus_NotFound:
            return prWebIdlJsThrow(jsRealm, "NotFoundError", "The submitter is not the form's");
        default:
            return prWebIdlJsThrow(jsRealm, "InvalidStateError", "The form is constructing its entry list");
    }
    PrJsObject* wrapper = prJsWrap(jsRealm, &kFormDataClass, data);
    prHtmlFormDataRelease(data);
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

// append(name, value) and set(name, value), by `Pair`, whose values are strings.
template <void (*Pair)(PrHtmlFormData*, PrStringView, PrStringView)>
bool formDataPairMethod(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrHtmlFormData* data = thisFormData(call);
    PrStringView name = {};
    PrStringView value = {};
    if (data == nullptr || !webIdlJsToUsvString(realm, prJsCallArg(call, 0), &name) ||
            !webIdlJsToUsvString(realm, prJsCallArg(call, 1), &value))
        return false;
    Pair(data, name, value);
    return true;
}

// The name of the call's first argument, a USVString.
bool formDataName(PrJsCall* call, PrHtmlFormData* PR_NULLABLE* PR_NONNULL data, PrStringView* name) {
    *data = thisFormData(call);
    return *data != nullptr && webIdlJsToUsvString(prJsCallRealm(call), prJsCallArg(call, 0), name);
}

bool formDataDelete(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlFormData* data = nullptr;
    PrStringView name = {};
    if (!formDataName(call, &data, &name))
        return false;
    prHtmlFormDataDelete(data, name);
    return true;
}

bool formDataGet(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlFormData* data = nullptr;
    PrStringView name = {};
    if (!formDataName(call, &data, &name))
        return false;
    PrStringView value = prHtmlFormDataGet(data, name);
    return prJsCallReturn(call, value.data != nullptr ? text(prJsCallRealm(call), value) : prJsNull());
}

bool formDataGetAll(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrHtmlFormData* data = nullptr;
    PrStringView name = {};
    if (!formDataName(call, &data, &name))
        return false;
    RawArray<PrStringView> values{};
    values.resize(prHtmlFormDataGetAll(data, name, nullptr, 0));
    prHtmlFormDataGetAll(data, name, values.data, values.count);
    PrJsObject* array = prJsObjectCreateArray(realm);
    for (uint32_t i = 0; i < values.count; ++i)
        prJsArrayPush(array, text(realm, values.data[i]));
    values.reset();
    return prJsCallReturn(call, prJsObjectValue(array));
}

bool formDataHas(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlFormData* data = nullptr;
    PrStringView name = {};
    return formDataName(call, &data, &name) && prJsCallReturn(call, prJsBool(prHtmlFormDataHas(data, name)));
}

// ---------------------------------------------------------------------------------------------------------------------
// SubmitEvent (html/#submitevent), FormDataEvent (html/#formdataevent), ToggleEvent (html/#toggleevent) and
// CommandEvent (html/#commandevent)

// Reads the event's type, its EventInit members, and whether its dictionary is an object.
bool readEvent(PrJsCall* call, PrStringView* type, PrDomEventInit* init) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "an event's constructor must be called with new");
    *init = prDomEventInitDefault();
    return prJsValueToString(realm, prJsCallArg(call, 0), type) && prDomJsEventInitRead(realm, prJsCallArg(call, 1), init);
}

// A nullable member of an event's dictionary that is a wrapper of `hostClass`, whose handle this writes.
bool readMember(PrJsRealm* realm, PrJsValue dictionary, PrStringView name, const PrJsHostClass* hostClass,
        void* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    PrJsValue value = prJsUndefined();
    if (prJsValueObject(dictionary) == nullptr)
        return true;
    if (!prJsValueProperty(realm, dictionary, name, &value))
        return false;
    if (prJsValueIsUndefined(value) || prJsValueIsNull(value))
        return true;
    *out = prJsValueHandle(value, hostClass);
    return *out != nullptr || typeError(realm, "A member of the dictionary is not of its interface");
}

// A string member of an event's dictionary, "" where it is not given.
bool readString(PrJsRealm* realm, PrJsValue dictionary, PrStringView name, PrStringView* out) {
    *out = "";
    PrJsValue value = prJsUndefined();
    if (prJsValueObject(dictionary) == nullptr)
        return true;
    return prJsValueProperty(realm, dictionary, name, &value) &&
        (prJsValueIsUndefined(value) || prJsValueToString(realm, value, out));
}

// The wrapper of an event that the constructor made, of the engine's class `kind`.
bool constructed(HtmlJsRealm* realm, PrJsCall* call, HtmlJsClass kind, PrDomEvent* event) {
    PrJsObject* wrapper = prJsWrap(prJsCallRealm(call), &realm->engine->classes[kind], event);
    prDomEventRelease(event);
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

// SubmitEventInit, after EventInit: submitter.
bool submitConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrStringView type = {};
    PrDomEventInit init = {};
    void* submitter = nullptr;
    if (!readEvent(call, &type, &init) || !readMember(prJsCallRealm(call), prJsCallArg(call, 1), "submitter",
            &realm->engine->classes[HtmlJsClass_Element], &submitter))
        return false;
    PrHtmlElement* element = submitter != nullptr ? prHtmlElementQuery(static_cast<PrDomEventTarget*>(submitter)) : nullptr;
    return constructed(realm, call, HtmlJsClass_SubmitEvent,
        prHtmlSubmitEventAsEvent(prHtmlSubmitEventCreate(type, &init, element)));
}

// FormDataEventInit, after EventInit: formData, which is required.
bool formDataEventConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrStringView type = {};
    PrDomEventInit init = {};
    void* data = nullptr;
    if (!readEvent(call, &type, &init) || !readMember(jsRealm, prJsCallArg(call, 1), "formData", &kFormDataClass, &data))
        return false;
    if (data == nullptr)
        return typeError(jsRealm, "The formData member is required");
    return constructed(realm, call, HtmlJsClass_FormDataEvent,
        prHtmlFormDataEventAsEvent(prHtmlFormDataEventCreate(type, &init, formDataOf(data))));
}

PrDomElement* PR_NULLABLE sourceOf(void* PR_NULLABLE handle) {
    return handle != nullptr ? prDomElementQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
}

// ToggleEventInit, after EventInit: newState, oldState and source.
bool toggleConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrStringView type = {};
    PrDomEventInit init = {};
    PrStringView newState = {};
    PrStringView oldState = {};
    void* source = nullptr;
    PrJsValue dictionary = prJsCallArg(call, 1);
    if (!readEvent(call, &type, &init) || !readString(jsRealm, dictionary, "newState", &newState) ||
            !readString(jsRealm, dictionary, "oldState", &oldState) ||
            !readMember(jsRealm, dictionary, "source", &kDomJsElementClass, &source))
        return false;
    return constructed(realm, call, HtmlJsClass_ToggleEvent,
        prHtmlToggleEventAsEvent(prHtmlToggleEventCreate(type, &init, oldState, newState, sourceOf(source))));
}

// CommandEventInit, after EventInit: command and source.
bool commandConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrStringView type = {};
    PrDomEventInit init = {};
    PrStringView command = {};
    void* source = nullptr;
    PrJsValue dictionary = prJsCallArg(call, 1);
    if (!readEvent(call, &type, &init) || !readString(jsRealm, dictionary, "command", &command) ||
            !readMember(jsRealm, dictionary, "source", &kDomJsElementClass, &source))
        return false;
    return constructed(realm, call, HtmlJsClass_CommandEvent,
        prHtmlCommandEventAsEvent(prHtmlCommandEventCreate(type, &init, command, sourceOf(source))));
}

// The event that the call's `this` is, of the engine's class `kind`, which `Query` casts to.
template <typename T, T* PR_NULLABLE (*Query)(PrDomEvent* PR_NULLABLE)>
T* PR_NULLABLE thisEvent(HtmlJsRealm* realm, PrJsCall* call, HtmlJsClass kind) {
    void* handle = prJsCallThisHandle(call, &realm->engine->classes[kind]);
    return handle != nullptr ? Query(static_cast<PrDomEvent*>(handle)) : nullptr;
}

bool submitter(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlSubmitEvent* event = thisEvent<PrHtmlSubmitEvent,
        prHtmlSubmitEventQuery>(realm, call, HtmlJsClass_SubmitEvent);
    if (event == nullptr)
        return false;
    PrHtmlElement* element = prHtmlSubmitEventSubmitter(event);
    return prJsCallReturn(call, elementValue(realm, element != nullptr ? prHtmlElementAsElement(element) : nullptr));
}

// formData (html/#dom-formdataevent-formdata), the same object at each read.
bool eventFormData(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlFormDataEvent* event =
        thisEvent<PrHtmlFormDataEvent, prHtmlFormDataEventQuery>(realm, call, HtmlJsClass_FormDataEvent);
    if (event == nullptr)
        return false;
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    return prJsCallReturn(call, jsSameObject(wrapper, kInternalFormData, [&](PrJsRealm* home) {
        return prJsObjectValue(prJsWrap(home, &kFormDataClass, prHtmlFormDataEventFormData(event)));
    }));
}

template <PrStringView (*Get)(const PrHtmlToggleEvent*)>
bool toggleState(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlToggleEvent* event =
        thisEvent<PrHtmlToggleEvent, prHtmlToggleEventQuery>(realmOf(context), call, HtmlJsClass_ToggleEvent);
    return event != nullptr && prJsCallReturn(call, text(prJsCallRealm(call), Get(event)));
}

bool toggleSource(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlToggleEvent* event = thisEvent<PrHtmlToggleEvent,
        prHtmlToggleEventQuery>(realm, call, HtmlJsClass_ToggleEvent);
    return event != nullptr && prJsCallReturn(call, elementValue(realm, prHtmlToggleEventSource(event)));
}

bool commandSource(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlCommandEvent* event =
        thisEvent<PrHtmlCommandEvent, prHtmlCommandEventQuery>(realm, call, HtmlJsClass_CommandEvent);
    return event != nullptr && prJsCallReturn(call, elementValue(realm, prHtmlCommandEventSource(event)));
}

bool command(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlCommandEvent* event =
        thisEvent<PrHtmlCommandEvent, prHtmlCommandEventQuery>(realmOf(context), call, HtmlJsClass_CommandEvent);
    return event != nullptr && prJsCallReturn(call, text(prJsCallRealm(call), prHtmlCommandEventCommand(event)));
}

// ---------------------------------------------------------------------------------------------------------------------
// Classes

template <JsName Name, JsName Attribute>
constexpr PrJsMember str() {
    return jsReflectStringMember<Name, Attribute>();
}

template <JsName Name, JsName Attribute>
constexpr PrJsMember flag() {
    return jsReflectBoolMember<Name, Attribute>();
}

template <JsName Name, JsName Attribute, PrHtmlReflectedInteger Kind, int64_t Fallback>
constexpr PrJsMember integer() {
    return htmlJsReflectIntegerMember<Name, Attribute, Kind, Fallback>();
}

constexpr PrJsMember kForm = jsAttribute("form", elementForm);
constexpr PrJsMember kLabels = jsAttribute("labels", elementLabels);

// The members of a submit button that override its form's (html/#form-submission-attributes).
#define PR_SUBMITTER_ATTRIBUTES                                                                                   \
    jsAttribute("formAction", formActionUrl<"formaction">, jsSetReflectString<"formaction", true>),               \
        jsReflectEnumeratedMember<"formEnctype", "formenctype", &kFormEnctype>(),                                  \
        jsReflectEnumeratedMember<"formMethod", "formmethod", &kFormMethod>(),                                     \
        flag<"formNoValidate", "formnovalidate">(), str<"formTarget", "formtarget">()

// The selection API of text controls (html/#textFieldSelection).
#define PR_TEXT_CONTROL_SELECTION                                                                                 \
    jsAttribute("selectionStart", selectionOffset<prHtmlTextControlSelectionStart>, setSelectionOffset<true>),    \
        jsAttribute("selectionEnd", selectionOffset<prHtmlTextControlSelectionEnd>, setSelectionOffset<false>),   \
        jsAttribute("selectionDirection", selectionDirection, setSelectionDirection),                             \
        jsOperation("select", 0, select), jsOperation("setSelectionRange", 2, setSelectionRange),                 \
        jsOperation("setRangeText", 1, setRangeText)

constexpr PrJsMember kFormMembers[] = {
    str<"acceptCharset", "accept-charset">(),
    jsAttribute("action", formActionUrl<"action">, jsSetReflectString<"action", true>),
    jsReflectEnumeratedMember<"autocomplete", "autocomplete", &kAutocomplete>(),
    jsReflectEnumeratedMember<"enctype", "enctype", &kEnctype>(),
    jsReflectEnumeratedMember<"encoding", "enctype", &kEnctype>(),
    jsReflectEnumeratedMember<"method", "method", &kMethod>(),
    str<"name", "name">(), flag<"noValidate", "novalidate">(), str<"target", "target">(), str<"rel", "rel">(),
    jsAttribute("relList", formRelList, jsPutForwards<formRelList, "value">),
    jsAttribute("elements", formElements),
    jsAttribute("length", formLengthGetter),
    jsOperation("submit", 0, formSubmit),
    jsOperation("requestSubmit", 0, formRequestSubmit),
};

constexpr PrJsMember kFormControlsCollectionMembers[] = {jsOperation("namedItem", 1, controlsNamedItem)};

constexpr PrJsMember kRadioNodeListMembers[] = {jsAttribute("value", radioValue, setRadioValue)};

constexpr PrJsMember kInputMembers[] = {
    PR_TEXT_CONTROL_SELECTION,
    str<"accept", "accept">(), flag<"alpha", "alpha">(), str<"alt", "alt">(), flag<"defaultChecked", "checked">(),
    jsAttribute("checked", inputFlag<prHtmlInputElementChecked>, setInputFlag<prHtmlInputElementSetChecked>),
    jsReflectEnumeratedMember<"colorSpace", "colorspace", &kColorSpace>(), str<"dirName", "dirname">(),
    flag<"disabled", "disabled">(), kForm, jsAttribute("files", inputFiles, setInputFiles), PR_SUBMITTER_ATTRIBUTES,
    jsAttribute("height", inputNumber<prHtmlInputElementHeight>, setInputNumber<prHtmlInputElementSetHeight>),
    jsAttribute("indeterminate", inputFlag<prHtmlInputElementIndeterminate>,
        setInputFlag<prHtmlInputElementSetIndeterminate>),
    jsAttribute("list", inputList), str<"max", "max">(),
    integer<"maxLength", "maxlength", PrHtmlReflectedInteger_NonNegative, -1>(), str<"min", "min">(),
    integer<"minLength", "minlength", PrHtmlReflectedInteger_NonNegative, -1>(), flag<"multiple", "multiple">(),
    str<"name", "name">(), str<"pattern", "pattern">(), str<"placeholder", "placeholder">(),
    flag<"readOnly", "readonly">(), flag<"required", "required">(),
    integer<"size", "size", PrHtmlReflectedInteger_Positive, 20>(), htmlJsReflectUrlMember<"src", "src">(),
    str<"step", "step">(), jsAttribute("type", inputType, jsSetReflectString<"type">),
    str<"defaultValue", "value">(), jsAttribute("value", inputValue, setInputValue),
    jsAttribute("valueAsDate", valueAsDate, setValueAsDate),
    jsAttribute("valueAsNumber", valueAsNumber, setValueAsNumber),
    jsAttribute("width", inputNumber<prHtmlInputElementWidth>, setInputNumber<prHtmlInputElementSetWidth>),
    jsOperation("stepUp", 0, inputStep<prHtmlInputElementStepUp>),
    jsOperation("stepDown", 0, inputStep<prHtmlInputElementStepDown>),
    kLabels, str<"align", "align">(), str<"useMap", "usemap">(),
};

constexpr PrJsMember kButtonMembers[] = {
    flag<"disabled", "disabled">(), kForm, PR_SUBMITTER_ATTRIBUTES, str<"name", "name">(),
    jsAttribute("type", buttonType, jsSetReflectString<"type">), str<"value", "value">(), kLabels,
};

constexpr PrJsMember kTextAreaMembers[] = {
    PR_TEXT_CONTROL_SELECTION,
    integer<"cols", "cols", PrHtmlReflectedInteger_Positive, 20>(), str<"dirName", "dirname">(),
    flag<"disabled", "disabled">(), kForm, integer<"maxLength", "maxlength", PrHtmlReflectedInteger_NonNegative, -1>(),
    integer<"minLength", "minlength", PrHtmlReflectedInteger_NonNegative, -1>(), str<"name", "name">(),
    str<"placeholder", "placeholder">(), flag<"readOnly", "readonly">(), flag<"required", "required">(),
    integer<"rows", "rows", PrHtmlReflectedInteger_Positive, 2>(), str<"wrap", "wrap">(),
    jsAttribute("type", fixedType<"textarea">),
    jsAttribute("defaultValue", textAreaText<prHtmlTextAreaElementDefaultValue>,
        setTextAreaText<prHtmlTextAreaElementSetDefaultValue>),
    jsAttribute("value", textAreaText<prHtmlTextAreaElementValue>, setTextAreaText<prHtmlTextAreaElementSetValue>),
    jsAttribute("textLength", textLength), kLabels,
};

constexpr PrJsMember kFieldSetMembers[] = {
    flag<"disabled", "disabled">(), kForm, str<"name", "name">(), jsAttribute("type", fixedType<"fieldset">),
    jsAttribute("elements", fieldSetElements),
};

constexpr PrJsMember kLegendMembers[] = {kForm, str<"align", "align">()};

constexpr PrJsMember kLabelMembers[] = {
    jsAttribute("form", labelForm), str<"htmlFor", "for">(), jsAttribute("control", labelControl),
};

constexpr PrJsMember kOutputMembers[] = {
    jsAttribute("htmlFor", outputFor, jsPutForwards<outputFor, "value">), kForm, str<"name", "name">(),
    jsAttribute("type", fixedType<"output">),
    jsAttribute("defaultValue", outputText<prHtmlOutputElementDefaultValue>,
        setOutputText<prHtmlOutputElementSetDefaultValue>),
    jsAttribute("value", outputText<prHtmlOutputElementValue>, setOutputText<prHtmlOutputElementSetValue>),
    kLabels,
};

constexpr PrJsMember kProgressMembers[] = {
    jsAttribute("value", progressValue, setReflectedDouble<"value">),
    jsAttribute("max", progressNumber<prHtmlProgressElementMax>, setReflectedDouble<"max">),
    jsAttribute("position", progressNumber<prHtmlProgressElementPosition>), kLabels,
};

constexpr PrJsMember kMeterMembers[] = {
    jsAttribute("value", meterValue<&PrHtmlMeterValues::value>, setReflectedDouble<"value">),
    jsAttribute("min", meterValue<&PrHtmlMeterValues::min>, setReflectedDouble<"min">),
    jsAttribute("max", meterValue<&PrHtmlMeterValues::max>, setReflectedDouble<"max">),
    jsAttribute("low", meterValue<&PrHtmlMeterValues::low>, setReflectedDouble<"low">),
    jsAttribute("high", meterValue<&PrHtmlMeterValues::high>, setReflectedDouble<"high">),
    jsAttribute("optimum", meterValue<&PrHtmlMeterValues::optimum>, setReflectedDouble<"optimum">), kLabels,
};

constexpr PrJsMember kDetailsMembers[] = {str<"name", "name">(), flag<"open", "open">()};

constexpr PrJsMember kOptionMembers[] = {
    flag<"disabled", "disabled">(), jsAttribute("form", optionForm),
    jsAttribute("label", optionText<prHtmlOptionElementLabel>, jsSetReflectString<"label">),
    flag<"defaultSelected", "selected">(), jsAttribute("selected", optionSelected, setOptionSelected),
    jsAttribute("value", optionText<prHtmlOptionElementValue>, jsSetReflectString<"value">),
    jsAttribute("text", optionText<prHtmlOptionElementText>, setOptionText), jsAttribute("index", optionIndex),
};

constexpr PrJsMember kSelectMembers[] = {
    str<"autocomplete", "autocomplete">(), flag<"disabled", "disabled">(), kForm, flag<"multiple", "multiple">(),
    str<"name", "name">(), flag<"required", "required">(),
    integer<"size", "size", PrHtmlReflectedInteger_Unsigned, 0>(), jsAttribute("type", selectType),
    jsAttribute("options", selectOptions), jsAttribute("length", selectLength<false>, setSelectLength<false>),
    jsOperation("item", 1, selectItem), jsOperation("namedItem", 1, selectNamedItem),
    jsOperation("add", 1, selectAdd<false>), jsOperation("remove", 0, selectRemove<false>),
    jsAttribute("selectedOptions", selectSelectedOptions),
    jsAttribute("selectedIndex", selectedIndex<false>, setSelectedIndex<false>),
    jsAttribute("value", selectValue, setSelectValue), kLabels,
};

constexpr PrJsMember kOptionsCollectionMembers[] = {
    jsAttribute("length", selectLength<true>, setSelectLength<true>),
    jsOperation("add", 1, selectAdd<true>),
    jsOperation("remove", 1, selectRemove<true>),
    jsAttribute("selectedIndex", selectedIndex<true>, setSelectedIndex<true>),
};

constexpr PrJsMember kFormDataMembers[] = {
    jsOperation("append", 2, formDataPairMethod<prHtmlFormDataAppend>),
    jsOperation("delete", 1, formDataDelete),
    jsOperation("get", 1, formDataGet),
    jsOperation("getAll", 1, formDataGetAll),
    jsOperation("has", 1, formDataHas),
    jsOperation("set", 2, formDataPairMethod<prHtmlFormDataSet>),
};

constexpr PrJsMember kSubmitEventMembers[] = {jsAttribute("submitter", submitter)};
constexpr PrJsMember kFormDataEventMembers[] = {jsAttribute("formData", eventFormData)};
constexpr PrJsMember kToggleEventMembers[] = {
    jsAttribute("oldState", toggleState<prHtmlToggleEventOldState>),
    jsAttribute("newState", toggleState<prHtmlToggleEventNewState>),
    jsAttribute("source", toggleSource),
};
constexpr PrJsMember kCommandEventMembers[] = {jsAttribute("source", commandSource), jsAttribute("command", command)};

#undef PR_SUBMITTER_ATTRIBUTES
#undef PR_TEXT_CONTROL_SELECTION

// An interface of a form's element.
struct FormInterface {
    HtmlJsElement kind;
    PrStringView name;
    const PrJsMember* members;
    uint32_t memberCount;
};

template <size_t Count>
constexpr FormInterface interfaceOf(HtmlJsElement kind, PrStringView name, const PrJsMember (&members)[Count]) {
    return {.kind = kind, .name = name, .members = members, .memberCount = uint32_t(Count)};
}

constexpr FormInterface kFormInterfaces[] = {
    interfaceOf(HtmlJsElement_Form, "HTMLFormElement", kFormMembers),
    interfaceOf(HtmlJsElement_Input, "HTMLInputElement", kInputMembers),
    interfaceOf(HtmlJsElement_Button, "HTMLButtonElement", kButtonMembers),
    interfaceOf(HtmlJsElement_TextArea, "HTMLTextAreaElement", kTextAreaMembers),
    interfaceOf(HtmlJsElement_FieldSet, "HTMLFieldSetElement", kFieldSetMembers),
    interfaceOf(HtmlJsElement_Legend, "HTMLLegendElement", kLegendMembers),
    interfaceOf(HtmlJsElement_Label, "HTMLLabelElement", kLabelMembers),
    interfaceOf(HtmlJsElement_Output, "HTMLOutputElement", kOutputMembers),
    interfaceOf(HtmlJsElement_Progress, "HTMLProgressElement", kProgressMembers),
    interfaceOf(HtmlJsElement_Meter, "HTMLMeterElement", kMeterMembers),
    interfaceOf(HtmlJsElement_Details, "HTMLDetailsElement", kDetailsMembers),
    interfaceOf(HtmlJsElement_Option, "HTMLOptionElement", kOptionMembers),
    interfaceOf(HtmlJsElement_Select, "HTMLSelectElement", kSelectMembers),
};
static_assert(countOf(kFormInterfaces) == kHtmlJsFormInterfaceCount);

} // namespace

HtmlJsElement htmlJsFormElementInterface(PrDomElement* element) {
    switch (prDomElementTag(element)) {
        case PrDomTag_Form: return HtmlJsElement_Form;
        case PrDomTag_Input: return HtmlJsElement_Input;
        case PrDomTag_Button: return HtmlJsElement_Button;
        case PrDomTag_Textarea: return HtmlJsElement_TextArea;
        case PrDomTag_Fieldset: return HtmlJsElement_FieldSet;
        case PrDomTag_Legend: return HtmlJsElement_Legend;
        case PrDomTag_Label: return HtmlJsElement_Label;
        case PrDomTag_Output: return HtmlJsElement_Output;
        case PrDomTag_Progress: return HtmlJsElement_Progress;
        case PrDomTag_Meter: return HtmlJsElement_Meter;
        case PrDomTag_Details: return HtmlJsElement_Details;
        case PrDomTag_Option: return HtmlJsElement_Option;
        case PrDomTag_Select: return HtmlJsElement_Select;
        default: return HtmlJsElement_Count;
    }
}

void htmlJsFormClasses(HtmlJsEngine* engine) {
    const PrJsHostClass* htmlElement = &engine->classes[HtmlJsClass_Element];
    for (const FormInterface& interface : kFormInterfaces) {
        engine->elements[interface.kind] = jsDerivedClass(*htmlElement, htmlElement, interface.name);
    }
    // A form's indices are its listed elements, and its names theirs ([LegacyOverrideBuiltIns],
    // [LegacyUnenumerableNamedProperties]); a select's indices are its options, which its setter sets.
    PrJsHostClass* form = &engine->elements[HtmlJsElement_Form];
    form->indexFn = formIndex;
    form->namedFn = formNamed;
    form->namesFn = formNames;
    form->namedFlags = PrJsNamedFlag_OverrideBuiltIns | PrJsNamedFlag_Unenumerable;
    PrJsHostClass* select = &engine->elements[HtmlJsElement_Select];
    select->indexFn = selectIndex;
    select->indexSetFn = selectIndexSet;
    PrJsHostClass* controls = &engine->classes[HtmlJsClass_FormControlsCollection];
    controls->namedFn = controlsNamed;
    controls->namesFn = controlsNames;
    PrJsHostClass* options = &engine->classes[HtmlJsClass_OptionsCollection];
    options->indexFn = optionsIndex;
    options->indexSetFn = optionsIndexSet;
}

void htmlJsDefineForms(HtmlJsRealm* realm) {
    PrJsRealm* jsRealm = realm->realm;
    HtmlJsEngine* engine = realm->engine;
    for (const FormInterface& interface : kFormInterfaces) {
        const PrJsClassDesc desc = {
            .name = interface.name,
            .parent = "HTMLElement",
            .hostClass = &engine->elements[interface.kind],
            .members = interface.members,
            .memberCount = interface.memberCount,
        };
        prJsRealmDefineClass(jsRealm, &desc, realm);
    }
    struct Derived {
        HtmlJsClass kind;
        PrStringView parent;
        PrJsNativeFn PR_NULLABLE constructor;
        uint32_t length;
        const PrJsMember* members;
        uint32_t memberCount;
    };
    const Derived derived[] = {
        {
            HtmlJsClass_FormControlsCollection, "HTMLCollection", nullptr, 0, kFormControlsCollectionMembers,
            countOf(kFormControlsCollectionMembers),
        },
        {
            HtmlJsClass_OptionsCollection, "HTMLCollection", nullptr, 0, kOptionsCollectionMembers,
            countOf(kOptionsCollectionMembers),
        },
        {HtmlJsClass_RadioNodeList, "NodeList", nullptr, 0, kRadioNodeListMembers, countOf(kRadioNodeListMembers)},
        {HtmlJsClass_SubmitEvent, "Event", submitConstruct, 1, kSubmitEventMembers, countOf(kSubmitEventMembers)},
        {
            HtmlJsClass_FormDataEvent, "Event", formDataEventConstruct, 2, kFormDataEventMembers,
            countOf(kFormDataEventMembers),
        },
        {HtmlJsClass_ToggleEvent, "Event", toggleConstruct, 1, kToggleEventMembers, countOf(kToggleEventMembers)},
        {HtmlJsClass_CommandEvent, "Event", commandConstruct, 1, kCommandEventMembers, countOf(kCommandEventMembers)},
    };
    for (const Derived& entry : derived) {
        const PrJsClassDesc desc = {
            .name = engine->classes[entry.kind].name,
            .parent = entry.parent,
            .hostClass = &engine->classes[entry.kind],
            .constructor = entry.constructor,
            .length = entry.length,
            .members = entry.members,
            .memberCount = entry.memberCount,
        };
        prJsRealmDefineClass(jsRealm, &desc, realm);
    }
    const PrJsClassDesc formData = {
        .name = "FormData",
        .hostClass = &kFormDataClass,
        .constructor = formDataConstruct,
        .members = kFormDataMembers,
        .memberCount = countOf(kFormDataMembers),
        .flags = PrJsClassFlag_PairIterable,
    };
    prJsRealmDefineClass(jsRealm, &formData, realm);
    prJsRealmDefineLegacyFactory(jsRealm, "HTMLOptionElement", "Option", 0, optionFactory, realm);
}

bool htmlJsFormDataBody(void* PR_NULLABLE context, PrJsValue value, PrRawString* bytes, PrRawString* type) {
    (void)context;
    void* handle = prJsValueHandle(value, &kFormDataClass);
    if (handle == nullptr)
        return false;
    *bytes = prHtmlFormDataEncodeMultipart(formDataOf(handle), type);
    return true;
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
