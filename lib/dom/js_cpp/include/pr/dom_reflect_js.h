// IDL attributes that reflect an element's content attributes (html/#reflecting-content-attributes-in-idl-attributes),
// for the binding toolkit (js_binding.h), for the elements of every namespace: strings, booleans, enumerated attributes
// limited to only known values, and token lists. Each is a member of an Element's class, or of a class that derives
// from it, whose `this` is any element.
//
// A token list is the same object at each read, which the element's wrapper keeps as the internal value that the member
// names, of the element wrapper's realm, through that realm's DOM binding (prDomJsFromRealm).
//
// html - https://html.spec.whatwg.org/multipage/

#pragma once

#include "pr/ascii.h"
#include "pr/dom.h"
#include "pr/dom_js.h"
#include "pr/dom_js_binding.h"
#include "pr/js.h"
#include "pr/js_binding.h"
#include "pr/string_view.h"
#include "pr/webidl_js_binding.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr {

// The element that the call's `this` is, or null after throwing.
inline PrDomElement* PR_NULLABLE jsReflectElement(PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kDomJsElementClass);
    return handle != nullptr ? prDomElementQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
}

// Sets the content attribute, and throws the DOMException of a status that the DOM returns.
inline bool jsReflectSet(PrJsCall* call, PrDomElement* element, PrStringView name, PrStringView value) {
    PrStatus status = prDomElementSetAttribute(element, name, value);
    return status == PrStatus_Ok || webIdlJsThrowStatus(call, status);
}

// A DOMString attribute's getter: the content attribute, or the empty string without one.
template <JsName Name>
bool jsReflectString(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomElement* element = jsReflectElement(call);
    if (element == nullptr)
        return false;
    PrStringView value = prDomElementGetAttribute(element, Name.view());
    return prJsCallReturn(call, prJsString(prJsRealmHeap(prJsCallRealm(call)), value));
}

// A DOMString attribute's setter, which sets the content attribute, to a USVString if `Usv`.
template <JsName Name, bool Usv = false>
bool jsSetReflectString(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrDomElement* element = jsReflectElement(call);
    PrStringView value = {};
    if (element == nullptr)
        return false;
    bool read = false;
    if (Usv)
        read = webIdlJsToUsvString(realm, prJsCallArg(call, 0), &value);
    else
        read = prJsValueToString(realm, prJsCallArg(call, 0), &value);
    return read && jsReflectSet(call, element, Name.view(), value);
}

// A boolean attribute's getter: true if the content attribute is present.
template <JsName Name>
bool jsReflectBool(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomElement* element = jsReflectElement(call);
    if (element == nullptr)
        return false;
    return prJsCallReturn(call, prJsBool(prDomElementHasAttribute(element, Name.view())));
}

// A boolean attribute's setter, which adds the content attribute, empty, or removes it.
template <JsName Name>
bool jsSetReflectBool(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomElement* element = jsReflectElement(call);
    if (element == nullptr)
        return false;
    if (prJsValueToBoolean(prJsCallArg(call, 0)))
        return jsReflectSet(call, element, Name.view(), "");
    prDomElementRemoveAttribute(element, Name.view());
    return true;
}

// The keywords of an enumerated attribute limited to only known values: the canonical keyword of each state, and the
// keywords that a missing value and an invalid value reflect as. Each default is the empty string if the attribute has
// none.
struct JsReflectedKeywords {
    const PrStringView* keywords;
    uint32_t count;
    PrStringView missing;
    PrStringView invalid;
};

// A DOMString attribute limited to only known values: the keyword that the content attribute matches ASCII
// case-insensitively, or the default for a missing or an invalid value. Its setter is a DOMString attribute's.
template <JsName Name, const JsReflectedKeywords* PR_NONNULL Keywords>
bool jsReflectEnumerated(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomElement* element = jsReflectElement(call);
    if (element == nullptr)
        return false;
    PrStringView value = prDomElementGetAttribute(element, Name.view());
    PrStringView keyword = value.data == nullptr ? Keywords->missing : Keywords->invalid;
    for (uint32_t i = 0; value.data != nullptr && i < Keywords->count; ++i) {
        if (prAsciiEqualsFold(value, Keywords->keywords[i]))
            keyword = Keywords->keywords[i];
    }
    return prJsCallReturn(call, prJsString(prJsRealmHeap(prJsCallRealm(call)), keyword));
}

// A nullable DOMString attribute limited to only known values: null without the content attribute, and otherwise as
// jsReflectEnumerated reflects it.
template <JsName Name, const JsReflectedKeywords* PR_NONNULL Keywords>
bool jsReflectNullableEnumerated(void* PR_NULLABLE context, PrJsCall* call) {
    PrDomElement* element = jsReflectElement(call);
    if (element == nullptr)
        return false;
    if (prDomElementGetAttribute(element, Name.view()).data == nullptr) {
        return prJsCallReturn(call, prJsNull());
    }
    return jsReflectEnumerated<Name, Keywords>(context, call);
}

// A nullable DOMString attribute's setter, which removes the content attribute for null or undefined, and otherwise
// sets it.
template <JsName Name>
bool jsSetReflectNullableString(void* PR_NULLABLE context, PrJsCall* call) {
    // A nullable string is null for undefined as for null (webidl/#es-nullable-type).
    PrJsValue value = prJsCallArg(call, 0);
    if (!prJsValueIsNull(value) && !prJsValueIsUndefined(value))
        return jsSetReflectString<Name>(context, call);
    PrDomElement* element = jsReflectElement(call);
    if (element == nullptr)
        return false;
    prDomElementRemoveAttribute(element, Name.view());
    return true;
}

// The keywords of a CORS settings attribute (html/#cors-settings-attribute), whose invalid value is Anonymous.
inline constexpr PrStringView kJsCorsSettingsKeywords[] = {"anonymous", "use-credentials"};
inline constexpr JsReflectedKeywords kJsCorsSettings = {kJsCorsSettingsKeywords, 2, "", "anonymous"};

// The keywords of a referrer policy attribute (html/#referrer-policy-attribute), whose missing and invalid values are
// the empty string.
inline constexpr PrStringView kJsReferrerPolicyKeywords[] = {
    "no-referrer", "no-referrer-when-downgrade", "same-origin", "origin", "strict-origin", "origin-when-cross-origin",
    "strict-origin-when-cross-origin", "unsafe-url",
};
inline constexpr JsReflectedKeywords kJsReferrerPolicy = {kJsReferrerPolicyKeywords, 8, "", ""};

// The supported tokens of a hyperlink's rel attribute: the link types that it acts on (html/#linkTypes).
inline constexpr PrStringView kJsHyperlinkRelTokens[] = {"noopener", "noreferrer", "opener"};
inline constexpr PrDomTokenSet kJsHyperlinkRel = {kJsHyperlinkRelTokens, 3};

// A DOMTokenList of the content attribute, the same object at each read, which the element's wrapper keeps at
// `Internal`, with the attribute's supported tokens, or none if `Supported` is null. Its `this` is an element of the
// interface whose member it is, whose traits name its class (Interface::hostClass()), as the internal value is the
// interface's own.
template <JsName Name, uint32_t Internal, typename Interface, const PrDomTokenSet* PR_NULLABLE Supported = nullptr>
bool jsReflectTokenList(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    void* handle = prJsCallThisHandle(call, Interface::hostClass());
    PrDomElement* element = handle != nullptr ? prDomElementQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
    if (element == nullptr)
        return false;
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    PrJsValue value = jsSameObject(wrapper, Internal, [&](PrJsRealm* home) {
        PrDomTokenList* list = prDomTokenListCreate(element, Name.view(), Supported);
        return prJsObjectValue(prDomJsWrapTokenList(prDomJsFromRealm(home), element, list));
    });
    return prJsCallReturn(call, value);
}

// The members that reflect the content attribute `Attribute` in an IDL attribute named `Name`: a DOMString attribute.
template <JsName Name, JsName Attribute>
constexpr PrJsMember jsReflectStringMember() {
    return jsAttribute(Name.view(), jsReflectString<Attribute>, jsSetReflectString<Attribute>);
}

// A USVString attribute.
template <JsName Name, JsName Attribute>
constexpr PrJsMember jsReflectUsvStringMember() {
    return jsAttribute(Name.view(), jsReflectString<Attribute>, jsSetReflectString<Attribute, true>);
}

// A boolean attribute.
template <JsName Name, JsName Attribute>
constexpr PrJsMember jsReflectBoolMember() {
    return jsAttribute(Name.view(), jsReflectBool<Attribute>, jsSetReflectBool<Attribute>);
}

// A DOMString attribute limited to only known values.
template <JsName Name, JsName Attribute, const JsReflectedKeywords* PR_NONNULL Keywords>
constexpr PrJsMember jsReflectEnumeratedMember() {
    return jsAttribute(Name.view(), jsReflectEnumerated<Attribute, Keywords>, jsSetReflectString<Attribute>);
}

// A nullable DOMString attribute limited to only known values.
template <JsName Name, JsName Attribute, const JsReflectedKeywords* PR_NONNULL Keywords>
constexpr PrJsMember jsReflectNullableEnumeratedMember() {
    return jsAttribute(Name.view(), jsReflectNullableEnumerated<Attribute, Keywords>,
        jsSetReflectNullableString<Attribute>);
}

// A token list's member, whose setter sets the list's value ([PutForwards=value]).
template <JsName Name, JsName Attribute, uint32_t Internal, typename Interface,
        const PrDomTokenSet* PR_NULLABLE Supported = nullptr> constexpr PrJsMember jsReflectTokenListMember() {
    return jsAttribute(Name.view(), jsReflectTokenList<Attribute, Internal, Interface, Supported>,
        jsPutForwards<jsReflectTokenList<Attribute, Internal, Interface, Supported>, "value">);
}

} // namespace pr

PR_ASSUME_NONNULL_END
