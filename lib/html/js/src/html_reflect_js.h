// IDL attributes in lib/js that reflect content attributes only HTML elements have: URLs and integers
// (html/#reflecting-content-attributes-in-idl-attributes). Those of every element are pr/dom_reflect_js.h's.
//
// html - https://html.spec.whatwg.org/multipage/common-dom-interfaces.html

#pragma once

#include "pr/dom_reflect_js.h"
#include "pr/html.h"
#include "pr/js_binding.h"
#include "pr/raw_string.h"
#include "pr/webidl_js.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace pr;

// The HTML element that the call's `this` is, or null after throwing.
inline PrHtmlElement* PR_NULLABLE htmlJsReflectElement(PrJsCall* call) {
    PrDomElement* element = jsReflectElement(call);
    if (element == nullptr)
        return nullptr;
    PrHtmlElement* html = prHtmlElementQuery(prDomElementAsEventTarget(element));
    if (html == nullptr)
        prJsThrowError(prJsCallRealm(call), PrJsErrorKind_TypeError, "The receiver is not an HTML element");
    return html;
}

// A USVString attribute's getter that reflects a URL: the content attribute parsed against the document's base URL.
template <JsName Name>
bool htmlJsReflectUrl(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlElement* element = htmlJsReflectElement(call);
    if (element == nullptr)
        return false;
    PrRawString url = prHtmlElementReflectedUrl(element, Name.view());
    prJsCallReturn(call, prJsString(prJsRealmHeap(prJsCallRealm(call)), prRawStringView(&url)));
    prRawStringReset(&url);
    return true;
}

// An integer attribute's getter, of `Kind` with the default `Fallback`.
template <JsName Name, PrHtmlReflectedInteger Kind, int64_t Fallback>
bool htmlJsReflectInteger(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlElement* element = htmlJsReflectElement(call);
    if (element == nullptr)
        return false;
    return prJsCallReturn(call,
        prJsNumber(double(prHtmlElementReflectedInteger(element, Name.view(), Kind, Fallback))));
}

// An integer attribute's setter, which converts a long or an unsigned long as `Kind` is. A Positive or NonNegative
// attribute's setter throws an IndexSizeError for a value outside its range.
template <JsName Name, PrHtmlReflectedInteger Kind, int64_t Fallback>
bool htmlJsSetReflectInteger(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrHtmlElement* element = htmlJsReflectElement(call);
    if (element == nullptr)
        return false;
    int64_t value = 0;
    if (Kind == PrHtmlReflectedInteger_NonNegative || Kind == PrHtmlReflectedInteger_Long) {
        int32_t number = 0;
        if (!prJsValueToInt32(realm, prJsCallArg(call, 0), &number))
            return false;
        value = number;
    } else {
        uint32_t number = 0;
        if (!prJsValueToUint32(realm, prJsCallArg(call, 0), &number))
            return false;
        value = number;
    }
    if (prHtmlElementSetReflectedInteger(element, Name.view(), Kind, value, Fallback) != PrStatus_Ok)
        return prWebIdlJsThrow(realm, "IndexSizeError", "The value is outside the attribute's range");
    return true;
}

// The member that reflects the URL of the content attribute `Attribute` in an IDL attribute named `Name`, whose setter
// sets the attribute to a USVString.
template <JsName Name, JsName Attribute>
constexpr PrJsMember htmlJsReflectUrlMember() {
    return jsAttribute(Name.view(), htmlJsReflectUrl<Attribute>, jsSetReflectString<Attribute, true>);
}

// The member that reflects the integer content attribute `Attribute` in an IDL attribute named `Name`.
template <JsName Name, JsName Attribute, PrHtmlReflectedInteger Kind, int64_t Fallback>
constexpr PrJsMember htmlJsReflectIntegerMember() {
    return jsAttribute(Name.view(), htmlJsReflectInteger<Attribute, Kind, Fallback>,
        htmlJsSetReflectInteger<Attribute, Kind, Fallback>);
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
