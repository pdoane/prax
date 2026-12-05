// The members that HTML gives Document and ShadowRoot in lib/js (html_document_js.h). A document's collections are each
// the same object at every read, which the document's wrapper keeps; plugins is the collection that embeds is.

#include "html/js/src/html_document_js.h"

#include "pr/count_of.h"
#include "pr/css_js.h"
#include "pr/dom_js_binding.h"
#include "pr/js_binding.h"
#include "pr/raw_string.h"
#include "pr/text_buffer.h"
#include "pr/webidl_js.h"
#include "pr/webidl_js_binding.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace pr;

namespace {

// The internal values of a document's wrapper, after the CSSOM's: its collections, by PrHtmlDocumentCollection.
constexpr uint32_t kInternalCollections = kPrCssJsInternalCount;

HtmlJsRealm* realmOf(void* PR_NULLABLE context) {
    return static_cast<HtmlJsRealm*>(context);
}

PrJsValue text(PrJsRealm* realm, PrStringView value) {
    return prJsString(prJsRealmHeap(realm), value);
}

PrDomDocument* PR_NULLABLE thisDocument(PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kDomJsDocumentClass);
    return handle != nullptr ? prDomDocumentQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
}

// An element's wrapper, or null for none.
PrJsValue elementValue(HtmlJsRealm* realm, PrDomElement* PR_NULLABLE element) {
    if (element == nullptr)
        return prJsNull();
    return prJsObjectValue(prDomJsWrap(realm->dom, prDomElementAsEventTarget(element)));
}

// The document's collection of `Kind`, the same object at each read.
template <PrHtmlDocumentCollection Kind>
bool documentCollection(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomDocument* document = thisDocument(call);
    if (document == nullptr)
        return false;
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    PrJsValue value = jsSameObject(wrapper, kInternalCollections + Kind, [&](PrJsRealm* home) {
        PrDomHtmlCollection* collection = prHtmlDocumentCollection(document, Kind);
        return prJsObjectValue(prDomJsWrapHtmlCollection(htmlJsRealmOf(home)->dom, collection, nullptr));
    });
    return prJsCallReturn(call, value);
}

// activeElement (html/#dom-documentorshadowroot-activeelement), of a Document or a ShadowRoot.
bool activeElement(void* PR_NULLABLE context, PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kDomJsNodeClass);
    PrDomNode* root = handle != nullptr ? prDomNodeQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
    return root != nullptr && prJsCallReturn(call, elementValue(realmOf(context), prHtmlActiveElement(root)));
}

bool hasFocus(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomDocument* document = thisDocument(call);
    return document != nullptr && prJsCallReturn(call, prJsBool(prHtmlDocumentHasFocus(document)));
}

// visibilityState (html/#dom-document-visibilitystate) and hidden (html/#dom-document-hidden).
bool visibilityState(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomDocument* document = thisDocument(call);
    if (document == nullptr)
        return false;
    bool visible = prHtmlDocumentVisibilityState(document) == PrHtmlVisibility_Visible;
    return prJsCallReturn(call, text(prJsCallRealm(call), visible ? "visible" : "hidden"));
}

bool hidden(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomDocument* document = thisDocument(call);
    return document != nullptr &&
        prJsCallReturn(call, prJsBool(prHtmlDocumentVisibilityState(document) != PrHtmlVisibility_Visible));
}

bool currentScript(void* PR_NULLABLE context, PrJsCall* call) {
    PrDomDocument* document = thisDocument(call);
    return document != nullptr &&
        prJsCallReturn(call, elementValue(realmOf(context), prHtmlDocumentCurrentScript(document)));
}

bool referrer(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomDocument* document = thisDocument(call);
    return document != nullptr && prJsCallReturn(call, text(prJsCallRealm(call), prHtmlDocumentReferrer(document)));
}

// cookie (html/#dom-document-cookie), as for a user agent that blocks every cookie: a document reads none and its
// writes are ignored. The value still converts to a string, which may run script and throw.
bool cookie(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    return thisDocument(call) != nullptr && prJsCallReturn(call, text(prJsCallRealm(call), ""));
}

bool setCookie(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrStringView value = {};
    return thisDocument(call) != nullptr && webIdlJsToUsvString(prJsCallRealm(call), prJsCallArg(call, 0), &value);
}

// domain (html/#dom-document-domain), whose setter relaxes the document's origin to a registrable suffix of its host.
bool domain(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomDocument* document = thisDocument(call);
    if (document == nullptr)
        return false;
    PrRawString value = prHtmlDocumentDomain(document);
    PrJsValue string = text(prJsCallRealm(call), prRawStringView(&value));
    prRawStringReset(&value);
    return prJsCallReturn(call, string);
}

bool setDomain(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrDomDocument* document = thisDocument(call);
    PrStringView value = {};
    if (document == nullptr || !prJsValueToString(realm, prJsCallArg(call, 0), &value))
        return false;
    if (prHtmlDocumentSetDomain(document, value) != PrStatus_Ok)
        return prWebIdlJsThrow(realm, "SecurityError", "The domain cannot be set to the value");
    return true;
}

// open() (html/#dom-document-open), which returns the document, and open(url, name, features), which is window.open().
// The engine opens no windows.
bool open(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrDomDocument* document = thisDocument(call);
    if (document == nullptr)
        return false;
    // html/#dom-document-open-window: open(url, name, features) opens a window from the document's, which a document
    // that is not fully active does not have.
    if (prJsCallArgCount(call) > 2) {
        PrHtmlWindow* window = prHtmlDocumentDefaultView(document);
        if (window == nullptr || prHtmlWindowIsClosed(window))
            return prWebIdlJsThrow(realm, "InvalidAccessError", "The document has no window to open from");
        return htmlJsOpenWindow(realmOf(context), call, window);
    }
    if (prHtmlDocumentOpen(document) != PrStatus_Ok)
        return prWebIdlJsThrow(realm, "InvalidStateError", "The document cannot be opened");
    return prJsCallReturn(call, prJsCallThis(call));
}

// write(...text) and writeln(...text) (html/#dom-document-write), by `Line`, which adds a line feed.
template <bool Line>
bool write(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrDomDocument* document = thisDocument(call);
    if (document == nullptr)
        return false;
    PrTextBuffer markup = {};
    bool ok = true;
    for (uint32_t i = 0; i < prJsCallArgCount(call) && ok; ++i) {
        PrStringView part = {};
        ok = prJsValueToString(realm, prJsCallArg(call, i), &part);
        if (ok)
            prTextBufferAppend(&markup, part);
    }
    if (Line)
        prTextBufferAppendChar(&markup, '\n');
    PrStatus status = ok ? prHtmlDocumentWrite(document, prTextBufferView(&markup)) : PrStatus_Ok;
    prTextBufferReset(&markup);
    if (!ok)
        return false;
    if (status == PrStatus_InvalidState)
        return prWebIdlJsThrow(realm, "InvalidStateError", "The document cannot be written");
    // Another status is that of script that the written markup ran, which left its exception pending.
    return status == PrStatus_Ok;
}

bool close(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrDomDocument* document = thisDocument(call);
    if (document == nullptr)
        return false;
    PrStatus status = prHtmlDocumentClose(document);
    if (status == PrStatus_InvalidState)
        return prWebIdlJsThrow(realm, "InvalidStateError", "The document cannot be closed");
    return status == PrStatus_Ok;
}

// getElementsByName(elementName) (html/#dom-document-getelementsbyname), a new live NodeList at each call.
bool elementsByName(void* PR_NULLABLE context, PrJsCall* call) {
    PrDomDocument* document = thisDocument(call);
    PrStringView name = {};
    if (document == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &name))
        return false;
    PrDomNodeList* list = prDomNodeListCreateByName(document, name);
    return prJsCallReturn(call, prJsObjectValue(
        prDomJsWrapNodeList(realmOf(context)->dom, list, prDomDocumentAsNode(document), nullptr)));
}

// fgColor, bgColor, linkColor, vlinkColor and alinkColor (html/#dom-document-fgcolor), which reflect the body's text,
// bgcolor, link, vlink and alink, by `Attribute`.
template <JsName Attribute>
bool bodyColor(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomDocument* document = thisDocument(call);
    return document != nullptr &&
        prJsCallReturn(call, text(prJsCallRealm(call), prHtmlDocumentBodyAttribute(document, Attribute.view())));
}

// [LegacyNullToEmptyString]
template <JsName Attribute>
bool setBodyColor(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomDocument* document = thisDocument(call);
    PrStringView value = "";
    PrJsValue input = prJsCallArg(call, 0);
    if (document == nullptr || (!prJsValueIsNull(input) && !prJsValueToString(prJsCallRealm(call), input, &value)))
        return false;
    prHtmlDocumentSetBodyAttribute(document, Attribute.view(), value);
    return true;
}

template <JsName Name, JsName Attribute>
constexpr PrJsMember bodyColorMember() {
    return jsAttribute(Name.view(), bodyColor<Attribute>, setBodyColor<Attribute>);
}

constexpr PrJsMember kDocumentMembers[] = {
    bodyColorMember<"fgColor", "text">(),
    bodyColorMember<"bgColor", "bgcolor">(),
    bodyColorMember<"linkColor", "link">(),
    bodyColorMember<"vlinkColor", "vlink">(),
    bodyColorMember<"alinkColor", "alink">(),
    jsAttribute("cookie", cookie, setCookie),
    jsAttribute("referrer", referrer),
    jsAttribute("currentScript", currentScript),
    jsAttribute("activeElement", activeElement),
    jsOperation("hasFocus", 0, hasFocus),
    jsAttribute("visibilityState", visibilityState),
    jsAttribute("hidden", hidden),
    jsAttribute("images", documentCollection<PrHtmlDocumentCollection_Images>),
    jsAttribute("embeds", documentCollection<PrHtmlDocumentCollection_Embeds>),
    jsAttribute("plugins", documentCollection<PrHtmlDocumentCollection_Embeds>),
    jsAttribute("links", documentCollection<PrHtmlDocumentCollection_Links>),
    jsAttribute("forms", documentCollection<PrHtmlDocumentCollection_Forms>),
    jsAttribute("scripts", documentCollection<PrHtmlDocumentCollection_Scripts>),
    jsAttribute("anchors", documentCollection<PrHtmlDocumentCollection_Anchors>),
    jsOperation("getElementsByName", 1, elementsByName),
    jsOperation("open", 0, open),
    jsAttribute("domain", domain, setDomain),
    jsOperation("write", 0, write<false>),
    jsOperation("writeln", 0, write<true>),
    jsOperation("close", 0, close),
};

constexpr PrJsMember kShadowRootMembers[] = {jsAttribute("activeElement", activeElement)};

} // namespace

void htmlJsDefineDocumentMembers(HtmlJsRealm* realm) {
    jsExtendClass(realm->realm, "Document", kDocumentMembers, realm);
    jsExtendClass(realm->realm, "ShadowRoot", kShadowRootMembers, realm);
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
