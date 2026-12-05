// XMLHttpRequest, ProgressEvent and FileReader in lib/js (pr/xhr_js.h). Requests and readers are event targets, whose
// wrappers the DOM's binding makes in classes that this binding derives from the DOM's. A request or a reader holds
// itself while its events wait (prDomEventTargetHeld), which keeps its wrapper and listeners alive for that time
// (xhr/#garbage-collection). A request's response object for arraybuffer, blob and json is the same object each time
// that it is read, until open(), send() or abort() starts over, and a reader's ArrayBuffer result is the same object
// until the result changes.

#include "pr/xhr_js.h"

#include "pr/alloc.h"
#include "pr/count_of.h"
#include "pr/dom_js_binding.h"
#include "pr/fetch_blob.h"
#include "pr/fetch_blob_js.h"
#include "pr/fetch_js.h"
#include "pr/js_binding.h"
#include "pr/js_class.h"
#include "pr/memory.h"
#include "pr/raw_string.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/url.h"
#include "pr/url_js.h"
#include "pr/webidl_js.h"
#include "pr/webidl_js_binding.h"
#include "pr/xhr_file_reader.h"

PR_ASSUME_NONNULL_BEGIN

struct PrXhrJs {
    PrDomJs* dom;
    PrJsRealm* realm;
    PrXhrClient client;
    bool hasClient;
};

namespace pr_impl {

using namespace pr;

namespace {

// The internal value of a request's wrapper that holds its response object (xhr/#response-object).
constexpr uint32_t kInternalResponse = kPrDomJsInternalCount;

// The internal values of a reader's wrapper that hold its ArrayBuffer result and the result's version.
constexpr uint32_t kInternalBuffer = kPrDomJsInternalCount;
constexpr uint32_t kInternalVersion = kPrDomJsInternalCount + 1;

// The binding's classes, which derive from the DOM's (jsDerivedClass).
constexpr PrJsHostClass kEventTargetClass =
    jsDerivedClass(kDomJsEventTargetClass, &kDomJsEventTargetClass, "XMLHttpRequestEventTarget");
constexpr PrJsHostClass kRequestClass = jsDerivedClass(kEventTargetClass, &kEventTargetClass, "XMLHttpRequest");
constexpr PrJsHostClass kUploadClass = jsDerivedClass(kEventTargetClass, &kEventTargetClass, "XMLHttpRequestUpload");
constexpr PrJsHostClass kProgressEventClass = jsDerivedClass(kDomJsEventClass, &kDomJsEventClass, "ProgressEvent");
constexpr PrJsHostClass kReaderClass = jsDerivedClass(kDomJsEventTargetClass, &kDomJsEventTargetClass, "FileReader");

PrXhrJs* bindingOf(void* PR_NULLABLE context) {
    return static_cast<PrXhrJs*>(context);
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

// A ByteString of bytes that the caller owns, which this frees: each byte a code unit (webidl/#es-ByteString).
PrJsValue takeBytes(PrJsRealm* realm, PrRawString value) {
    PrJsValue string = webIdlJsByteString(realm, prRawStringView(&value));
    prRawStringReset(&value);
    return string;
}

bool typeError(PrJsRealm* realm, PrStringView message) {
    return prJsThrowError(realm, PrJsErrorKind_TypeError, message);
}

// Throws the DOMException that a status of a request stands for (xhr/#dom-xmlhttprequest-open), or returns true for Ok.
bool statusResult(PrJsCall* call, PrStatus status) {
    PrJsRealm* realm = prJsCallRealm(call);
    switch (status) {
        case PrStatus_Ok: return true;
        case PrStatus_Syntax: return prWebIdlJsThrow(realm, "SyntaxError", "The argument is not valid");
        case PrStatus_NotAllowed: return prWebIdlJsThrow(realm, "SecurityError", "The method is forbidden");
        case PrStatus_InvalidState: return prWebIdlJsThrow(realm, "InvalidStateError", "The request is in another state");
        default: return prWebIdlJsThrow(realm, "NotSupportedError", "The request is not supported");
    }
}

// UTF-8 decode (encoding/#utf-8-decode): without a byte order mark, and with U+FFFD for each ill-formed subpart.
PrRawString utf8Decode(PrByteView bytes) {
    PrStringView view = prStringFromBytes(bytes);
    if (prStringStartsWith(view, "\xEF\xBB\xBF"))
        view = {view.data + 3, view.size - 3};
    PrTextBuffer decoded = {};
    prTextBufferAppendUtf8(&decoded, view);
    PrRawString out = prRawStringCopy(prTextBufferView(&decoded));
    prTextBufferReset(&decoded);
    return out;
}

// ---------------------------------------------------------------------------------------------------------------------
// ProgressEvent (xhr/#progressevent)

// ProgressEvent(type, eventInitDict), whose ProgressEventInit members are read after EventInit's, in the order of their
// names.
bool progressConstruct(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "an event's constructor must be called with new");
    PrStringView type = {};
    PrXhrProgressEventInit init = prXhrProgressEventInitDefault();
    PrJsValue dictionary = prJsCallArg(call, 1);
    if (!prJsValueToString(realm, prJsCallArg(call, 0), &type) || !prDomJsEventInitRead(realm, dictionary, &init.event))
        return false;
    if (prJsValueObject(dictionary) != nullptr) {
        PrJsValue computable = prJsUndefined();
        PrJsValue loaded = prJsUndefined();
        PrJsValue total = prJsUndefined();
        double value = 0;
        if (!prJsValueProperty(realm, dictionary, "lengthComputable", &computable))
            return false;
        init.lengthComputable = prJsValueToBoolean(computable);
        if (!prJsValueProperty(realm, dictionary, "loaded", &loaded) ||
                (!prJsValueIsUndefined(loaded) && !webIdlJsToDouble(realm, loaded, true, &value)))
            return false;
        init.loaded = prJsValueIsUndefined(loaded) ? 0 : value;
        if (!prJsValueProperty(realm, dictionary, "total", &total) ||
                (!prJsValueIsUndefined(total) && !webIdlJsToDouble(realm, total, true, &value)))
            return false;
        init.total = prJsValueIsUndefined(total) ? 0 : value;
    }
    PrDomEvent* event = prXhrProgressEventAsEvent(prXhrProgressEventCreate(type, &init));
    PrJsObject* wrapper = prJsWrap(realm, &kProgressEventClass, event);
    prDomEventRelease(event);
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

PrXhrProgressEvent* PR_NULLABLE thisProgress(PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kProgressEventClass);
    return handle != nullptr ? prXhrProgressEventQuery(static_cast<PrDomEvent*>(handle)) : nullptr;
}

bool progressLengthComputable(void* PR_NULLABLE, PrJsCall* call) {
    PrXhrProgressEvent* event = thisProgress(call);
    return event != nullptr && prJsCallReturn(call, prJsBool(prXhrProgressEventLengthComputable(event)));
}

bool progressLoaded(void* PR_NULLABLE, PrJsCall* call) {
    PrXhrProgressEvent* event = thisProgress(call);
    return event != nullptr && prJsCallReturn(call, prJsNumber(prXhrProgressEventLoaded(event)));
}

bool progressTotal(void* PR_NULLABLE, PrJsCall* call) {
    PrXhrProgressEvent* event = thisProgress(call);
    return event != nullptr && prJsCallReturn(call, prJsNumber(prXhrProgressEventTotal(event)));
}

constexpr PrJsMember kProgressEventMembers[] = {
    jsAttribute("lengthComputable", progressLengthComputable),
    jsAttribute("loaded", progressLoaded),
    jsAttribute("total", progressTotal),
};

// ---------------------------------------------------------------------------------------------------------------------
// XMLHttpRequest (xhr/#interface-xmlhttprequest)

PrXhr* PR_NULLABLE thisRequest(PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kRequestClass);
    return handle != nullptr ? prXhrQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
}

// Drops the response object, which the next read of response makes again.
void forgetResponse(PrJsCall* call) {
    prJsWrapperSetInternal(prJsCallThisWrapper(call), kInternalResponse, prJsUndefined());
}

// XMLHttpRequest(): a request of the realm's window.
bool requestConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrXhrJs* binding = bindingOf(context);
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "XMLHttpRequest must be called with new");
    if (!binding->hasClient)
        return typeError(realm, "XMLHttpRequest needs a window");
    PrXhrDesc desc = {.client = binding->client};
    PrXhr* request = prXhrCreate(&desc);
    PrJsObject* wrapper = prDomJsWrap(binding->dom, prXhrAsEventTarget(request));
    prXhrRelease(request);
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

bool requestReadyState(void* PR_NULLABLE, PrJsCall* call) {
    PrXhr* request = thisRequest(call);
    return request != nullptr && prJsCallReturn(call, prJsNumber(prXhrReadyState(request)));
}

// A nullable USVString argument (webidl/#es-nullable-type), the null string for undefined or null.
bool nullableUsvString(PrJsRealm* realm, PrJsValue value, PrStringView* out) {
    if (prJsValueIsUndefined(value) || prJsValueIsNull(value)) {
        *out = {};
        return true;
    }
    return webIdlJsToUsvString(realm, value, out);
}

// open(method, url, async, username, password): a ByteString method, and USVString url and credentials.
bool requestOpen(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrXhr* request = thisRequest(call);
    WebIdlJsByteString method = {};
    PrStringView url = {};
    PrStringView username = {};
    PrStringView password = {};
    bool ok = request != nullptr && method.read(realm, prJsCallArg(call, 0)) &&
        webIdlJsToUsvString(realm, prJsCallArg(call, 1), &url);
    bool async = prJsCallArgCount(call) < 3 || prJsValueToBoolean(prJsCallArg(call, 2));
    ok = ok && nullableUsvString(realm, prJsCallArg(call, 3), &username) &&
        nullableUsvString(realm, prJsCallArg(call, 4), &password);
    PrStatus status = ok ? prXhrOpen(request, method.view, url, async, username, password) : PrStatus_Ok;
    method.reset();
    if (!ok)
        return false;
    // The response that a failed open leaves stays the same object.
    if (status == PrStatus_Ok)
        forgetResponse(call);
    return statusResult(call, status);
}

bool requestSetRequestHeader(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrXhr* request = thisRequest(call);
    WebIdlJsByteString name = {};
    WebIdlJsByteString value = {};
    bool ok = request != nullptr && name.read(realm, prJsCallArg(call, 0)) && value.read(realm, prJsCallArg(call, 1));
    PrStatus status = ok ? prXhrSetRequestHeader(request, name.view, value.view) : PrStatus_Ok;
    name.reset();
    value.reset();
    return ok && statusResult(call, status);
}

bool requestTimeout(void* PR_NULLABLE, PrJsCall* call) {
    PrXhr* request = thisRequest(call);
    return request != nullptr && prJsCallReturn(call, prJsNumber(prXhrTimeout(request)));
}

bool requestSetTimeout(void* PR_NULLABLE, PrJsCall* call) {
    PrXhr* request = thisRequest(call);
    double milliseconds = 0;
    if (request == nullptr || !webIdlJsToInteger(prJsCallRealm(call), prJsCallArg(call, 0), 32, false, &milliseconds))
        return false;
    prXhrSetTimeout(request, uint32_t(milliseconds));
    return true;
}

bool requestWithCredentials(void* PR_NULLABLE, PrJsCall* call) {
    PrXhr* request = thisRequest(call);
    return request != nullptr && prJsCallReturn(call, prJsBool(prXhrWithCredentials(request)));
}

bool requestSetWithCredentials(void* PR_NULLABLE, PrJsCall* call) {
    PrXhr* request = thisRequest(call);
    return request != nullptr &&
        statusResult(call, prXhrSetWithCredentials(request, prJsValueToBoolean(prJsCallArg(call, 0))));
}

// [SameObject] upload, which lives by its request's root, so that its wrapper is the same while the request's is, and
// is of the request's realm.
bool requestUpload(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrXhr* request = thisRequest(call);
    if (request == nullptr)
        return false;
    PrDomEventTarget* upload = prXhrUploadAsEventTarget(prXhrUpload(request));
    PrDomJs* dom = prDomJsFromRealm(prJsWrapperRealm(prJsCallThisWrapper(call)));
    return prJsCallReturn(call, prJsObjectValue(prDomJsWrap(dom, upload)));
}

// send(body), with a document serialized, as UTF-8 of an HTML or an XML MIME type, and any other body extracted as
// fetch/#concept-bodyinit-extract does.
bool requestSend(void* PR_NULLABLE context, PrJsCall* call) {
    PrXhr* request = thisRequest(call);
    if (request == nullptr)
        return false;
    PrJsValue value = prJsCallArg(call, 0);
    PrDomNode* node = prDomJsNodeFromValue(value);
    PrDomDocument* document = node != nullptr ? prDomDocumentQuery(prDomNodeAsEventTarget(node)) : nullptr;
    const PrXhrClient& client = bindingOf(context)->client;
    PrStatus status = PrStatus_Ok;
    if (document != nullptr && client.serializeDocument != nullptr) {
        PrRawString serialized = client.serializeDocument(client.context, document);
        bool html = prDomDocumentContentType(document) == "text/html";
        status = prXhrSend(request, prStringBytes(prRawStringView(&serialized)),
            html ? "text/html;charset=UTF-8" : "application/xml;charset=UTF-8");
        prRawStringReset(&serialized);
    } else {
        PrFetchJsBody body = {};
        bool hasBody = !prJsValueIsUndefined(value) && !prJsValueIsNull(value);
        if (hasBody && !prFetchJsBodyRead(prJsCallRealm(call), value, &body))
            return false;
        PrByteView bytes = hasBody ? prFetchBodyInitBytes(&body.init) : PrByteView{nullptr, 0};
        status = prXhrSend(request, bytes, hasBody ? prFetchBodyInitType(&body.init) : PrStringView{nullptr, 0});
        prFetchJsBodyReset(&body);
    }
    // The response that a failed send leaves stays the same object.
    if (status == PrStatus_Ok)
        forgetResponse(call);
    return statusResult(call, status);
}

bool requestAbort(void* PR_NULLABLE, PrJsCall* call) {
    PrXhr* request = thisRequest(call);
    if (request == nullptr)
        return false;
    forgetResponse(call);
    prXhrAbort(request);
    return true;
}

bool requestResponseUrl(void* PR_NULLABLE, PrJsCall* call) {
    PrXhr* request = thisRequest(call);
    return request != nullptr && prJsCallReturn(call, text(prJsCallRealm(call), prXhrResponseUrl(request)));
}

bool requestStatus(void* PR_NULLABLE, PrJsCall* call) {
    PrXhr* request = thisRequest(call);
    return request != nullptr && prJsCallReturn(call, prJsNumber(prXhrStatus(request)));
}

// statusText: the response's status message, which the fetch does not report, so it is empty.
bool requestStatusText(void* PR_NULLABLE, PrJsCall* call) {
    return thisRequest(call) != nullptr && prJsCallReturn(call, text(prJsCallRealm(call), ""));
}

// getResponseHeader(name): the header's values, or null if the response has none.
bool requestGetResponseHeader(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrXhr* request = thisRequest(call);
    WebIdlJsByteString name = {};
    if (request == nullptr || !name.read(realm, prJsCallArg(call, 0)))
        return false;
    PrRawString value = prXhrResponseHeader(request, name.view);
    name.reset();
    if (prRawStringIsNull(&value))
        return prJsCallReturn(call, prJsNull());
    return prJsCallReturn(call, takeBytes(realm, value));
}

bool requestGetAllResponseHeaders(void* PR_NULLABLE, PrJsCall* call) {
    PrXhr* request = thisRequest(call);
    return request != nullptr && prJsCallReturn(call, takeBytes(prJsCallRealm(call), prXhrResponseHeaders(request)));
}

bool requestOverrideMimeType(void* PR_NULLABLE, PrJsCall* call) {
    PrXhr* request = thisRequest(call);
    PrStringView mime = {};
    if (request == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &mime))
        return false;
    return statusResult(call, prXhrOverrideMimeType(request, mime));
}

// The names of XMLHttpRequestResponseType, by PrXhrResponseType.
constexpr PrStringView kResponseTypes[] = {"", "arraybuffer", "blob", "document", "json", "text"};

bool requestResponseType(void* PR_NULLABLE, PrJsCall* call) {
    PrXhr* request = thisRequest(call);
    return request != nullptr &&
        prJsCallReturn(call, text(prJsCallRealm(call), kResponseTypes[prXhrResponseType(request)]));
}

// A value that names no response type is ignored, as an enumeration attribute ignores it (webidl/#es-enumeration).
bool requestSetResponseType(void* PR_NULLABLE, PrJsCall* call) {
    PrXhr* request = thisRequest(call);
    PrStringView name = {};
    if (request == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &name))
        return false;
    for (uint32_t i = 0; i < countOf(kResponseTypes); ++i) {
        if (name == kResponseTypes[i])
            return statusResult(call, prXhrSetResponseType(request, PrXhrResponseType(i)));
    }
    return true;
}

// responseText (xhr/#dom-xmlhttprequest-responsetext): the text that has arrived, or the empty string before it loads.
bool requestResponseText(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrXhr* request = thisRequest(call);
    if (request == nullptr)
        return false;
    PrXhrResponseType type = prXhrResponseType(request);
    if (type != PrXhrResponseType_Empty && type != PrXhrResponseType_Text)
        return prWebIdlJsThrow(realm, "InvalidStateError", "The response is not text");
    PrXhrState state = prXhrReadyState(request);
    if (state != PrXhrState_Loading && state != PrXhrState_Done)
        return prJsCallReturn(call, text(realm, ""));
    return prJsCallReturn(call, takeText(realm, prXhrResponseText(request)));
}

// The response as an object of the request's response type, once the request is done (xhr/#response-object). A JSON
// response is UTF-8 whatever its charset, and null if it does not parse. A document response is null, since no document
// is made of it.
PrJsValue responseObject(PrJsRealm* realm, PrXhr* request) {
    PrByteView body = prXhrResponseBody(request);
    switch (prXhrResponseType(request)) {
        case PrXhrResponseType_ArrayBuffer:
            return prJsObjectValue(prJsObjectCreateArrayBuffer(realm, body));
        case PrXhrResponseType_Blob: {
            PrStringView type = prXhrFinalMimeType(request);
            const PrFetchBlob* blob = prFetchBlobCreate(body, type.data != nullptr ? type : PrStringView{""});
            return prJsObjectValue(prFetchJsBlob(realm, blob));
        }
        case PrXhrResponseType_Json: {
            if (body.size == 0)
                return prJsNull();
            PrRawString decoded = utf8Decode(body);
            PrJsValue parsed = prJsUndefined();
            bool ok = prJsJsonParse(realm, prRawStringView(&decoded), &parsed);
            prRawStringReset(&decoded);
            if (ok)
                return parsed;
            prJsExceptionTake(prJsRealmHeap(realm));
            return prJsNull();
        }
        default:
            return prJsNull();
    }
}

// response (xhr/#dom-xmlhttprequest-response).
bool requestResponse(void* PR_NULLABLE context, PrJsCall* call) {
    PrXhr* request = thisRequest(call);
    if (request == nullptr)
        return false;
    PrXhrResponseType type = prXhrResponseType(request);
    if (type == PrXhrResponseType_Empty || type == PrXhrResponseType_Text)
        return requestResponseText(context, call);
    if (prXhrReadyState(request) != PrXhrState_Done)
        return prJsCallReturn(call, prJsNull());
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    return prJsCallReturn(call,
        jsSameObject(wrapper, kInternalResponse, [&](PrJsRealm* home) { return responseObject(home, request); }));
}

constexpr PrJsMember kRequestMembers[] = {
    jsAttribute("readyState", requestReadyState),
    jsOperation("open", 2, requestOpen),
    jsOperation("setRequestHeader", 2, requestSetRequestHeader),
    jsAttribute("timeout", requestTimeout, requestSetTimeout),
    jsAttribute("withCredentials", requestWithCredentials, requestSetWithCredentials),
    jsAttribute("upload", requestUpload),
    jsOperation("send", 0, requestSend),
    jsOperation("abort", 0, requestAbort),
    jsAttribute("responseURL", requestResponseUrl),
    jsAttribute("status", requestStatus),
    jsAttribute("statusText", requestStatusText),
    jsOperation("getResponseHeader", 1, requestGetResponseHeader),
    jsOperation("getAllResponseHeaders", 0, requestGetAllResponseHeaders),
    jsOperation("overrideMimeType", 1, requestOverrideMimeType),
    jsAttribute("responseType", requestResponseType, requestSetResponseType),
    jsAttribute("response", requestResponse),
    jsAttribute("responseText", requestResponseText),
    jsConstant("UNSENT", PrXhrState_Unsent),
    jsConstant("OPENED", PrXhrState_Opened),
    jsConstant("HEADERS_RECEIVED", PrXhrState_HeadersReceived),
    jsConstant("LOADING", PrXhrState_Loading),
    jsConstant("DONE", PrXhrState_Done),
};

// ---------------------------------------------------------------------------------------------------------------------
// FileReader (FileAPI/#APIASynch)

PrXhrFileReader* PR_NULLABLE thisReader(PrJsCall* call) {
    return static_cast<PrXhrFileReader*>(prJsCallThisHandle(call, &kReaderClass));
}

// FileReader(): a reader whose tasks run on the realm's window's event loop.
bool readerConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrXhrJs* binding = bindingOf(context);
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "FileReader must be called with new");
    if (!binding->hasClient)
        return typeError(realm, "FileReader needs a window");
    PrXhrFileReader* reader = prXhrFileReaderCreate(&binding->client, nullptr, nullptr);
    PrDomEventTarget* target = prXhrFileReaderAsEventTarget(reader);
    PrJsObject* wrapper = prDomJsWrap(binding->dom, target);
    prDomEventTargetRelease(target);
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

// readAsArrayBuffer, readAsBinaryString, readAsText and readAsDataURL, by their format.
template <PrXhrFileReaderFormat Format>
bool readerRead(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrXhrFileReader* reader = thisReader(call);
    if (reader == nullptr)
        return false;
    const PrFetchBlob* blob = prFetchJsBlobFromValue(prJsCallArg(call, 0));
    if (blob == nullptr)
        return typeError(realm, "the argument is not a Blob");
    PrStringView encoding = {nullptr, 0};
    PrJsValue label = prJsCallArg(call, 1);
    if (Format == PrXhrFileReaderFormat_Text && !prJsValueIsUndefined(label) &&
            !prJsValueToString(realm, label, &encoding))
        return false;
    if (!prXhrFileReaderRead(reader, blob, Format, encoding))
        return prWebIdlJsThrow(realm, "InvalidStateError", "The reader is reading");
    return true;
}

bool readerAbort(void* PR_NULLABLE, PrJsCall* call) {
    PrXhrFileReader* reader = thisReader(call);
    if (reader == nullptr)
        return false;
    prXhrFileReaderAbort(reader);
    return true;
}

bool readerReadyState(void* PR_NULLABLE, PrJsCall* call) {
    PrXhrFileReader* reader = thisReader(call);
    return reader != nullptr && prJsCallReturn(call, prJsNumber(prXhrFileReaderReadyState(reader)));
}

// result, of which an ArrayBuffer is the same object until the result changes.
bool readerResult(void* PR_NULLABLE, PrJsCall* call) {
    PrXhrFileReader* reader = thisReader(call);
    if (reader == nullptr)
        return false;
    // The result is of the reader's relevant realm (FileAPI/#dom-filereader-result).
    PrJsRealm* realm = prJsWrapperRealm(prJsCallThisWrapper(call));
    PrXhrFileReaderFormat format = 0;
    if (!prXhrFileReaderResultFormat(reader, &format))
        return prJsCallReturn(call, prJsNull());
    if (format != PrXhrFileReaderFormat_ArrayBuffer)
        return prJsCallReturn(call, text(realm, prXhrFileReaderResultText(reader)));
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    double version = double(prXhrFileReaderResultVersion(reader));
    PrJsValue held = prJsWrapperInternal(wrapper, kInternalVersion);
    if (prJsValueIsNumber(held) && prJsValueNumber(held) == version)
        return prJsCallReturn(call, prJsWrapperInternal(wrapper, kInternalBuffer));
    PrJsValue buffer = prJsObjectValue(prJsObjectCreateArrayBuffer(realm, prXhrFileReaderResultBytes(reader)));
    prJsWrapperSetInternal(wrapper, kInternalBuffer, buffer);
    prJsWrapperSetInternal(wrapper, kInternalVersion, prJsNumber(version));
    return prJsCallReturn(call, buffer);
}

// error, which stays null: a blob's bytes are in memory, so no read fails.
bool readerError(void* PR_NULLABLE, PrJsCall* call) {
    return thisReader(call) != nullptr && prJsCallReturn(call, prJsNull());
}

constexpr PrJsMember kReaderMembers[] = {
    jsOperation("readAsArrayBuffer", 1, readerRead<PrXhrFileReaderFormat_ArrayBuffer>),
    jsOperation("readAsBinaryString", 1, readerRead<PrXhrFileReaderFormat_BinaryString>),
    jsOperation("readAsText", 1, readerRead<PrXhrFileReaderFormat_Text>),
    jsOperation("readAsDataURL", 1, readerRead<PrXhrFileReaderFormat_DataUrl>),
    jsOperation("abort", 0, readerAbort),
    jsAttribute("readyState", readerReadyState),
    jsAttribute("result", readerResult),
    jsAttribute("error", readerError),
    jsConstant("EMPTY", PrXhrFileReaderState_Empty),
    jsConstant("LOADING", PrXhrFileReaderState_Loading),
    jsConstant("DONE", PrXhrFileReaderState_Done),
};

// ---------------------------------------------------------------------------------------------------------------------
// Classes

const PrJsHostClass* PR_NULLABLE targetClassOf(void* PR_NULLABLE, PrDomEventTarget* target, const PrJsHostClass*) {
    if (prXhrQuery(target) != nullptr)
        return &kRequestClass;
    if (prXhrUploadQuery(target) != nullptr)
        return &kUploadClass;
    if (prXhrFileReaderQuery(target) != nullptr)
        return &kReaderClass;
    return nullptr;
}

const PrJsHostClass* PR_NULLABLE eventClassOf(void* PR_NULLABLE, PrDomEvent* event, const PrJsHostClass*) {
    return prXhrProgressEventQuery(event) != nullptr ? &kProgressEventClass : nullptr;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrXhrJs* prXhrJsCreate(PrDomJs* dom, const PrXhrClient* PR_NULLABLE client) {
    PrXhrJs* binding = allocZeroed<PrXhrJs>();
    binding->dom = dom;
    binding->realm = prDomJsRealm(dom);
    binding->hasClient = client != nullptr;
    if (client != nullptr)
        binding->client = *client;

    PrJsRealm* realm = binding->realm;
    const PrJsClassDesc classes[] = {
        {
            .name = "ProgressEvent",
            .parent = "Event",
            .hostClass = &kProgressEventClass,
            .constructor = progressConstruct,
            .length = 1,
            .members = kProgressEventMembers,
            .memberCount = countOf(kProgressEventMembers),
        },
        {.name = "XMLHttpRequestEventTarget", .parent = "EventTarget", .hostClass = &kEventTargetClass},
        {.name = "XMLHttpRequestUpload", .parent = "XMLHttpRequestEventTarget", .hostClass = &kUploadClass},
        {
            .name = "XMLHttpRequest",
            .parent = "XMLHttpRequestEventTarget",
            .hostClass = &kRequestClass,
            .constructor = requestConstruct,
            .members = kRequestMembers,
            .memberCount = countOf(kRequestMembers),
        },
        {
            .name = "FileReader",
            .parent = "EventTarget",
            .hostClass = &kReaderClass,
            .constructor = readerConstruct,
            .members = kReaderMembers,
            .memberCount = countOf(kReaderMembers),
        },
    };
    for (const PrJsClassDesc& desc : classes)
        prJsRealmDefineClass(realm, &desc, binding);
    const PrDomEventHandler progress[] = {
        PrDomEventHandler_onloadstart, PrDomEventHandler_onprogress, PrDomEventHandler_onabort,
        PrDomEventHandler_onerror, PrDomEventHandler_onload, PrDomEventHandler_ontimeout,
        PrDomEventHandler_onloadend,
    };
    prDomJsDefineEventHandlers(dom, "XMLHttpRequestEventTarget", progress, countOf(progress));
    const PrDomEventHandler readyState[] = {PrDomEventHandler_onreadystatechange};
    prDomJsDefineEventHandlers(dom, "XMLHttpRequest", readyState, countOf(readyState));
    const PrDomEventHandler reading[] = {
        PrDomEventHandler_onloadstart, PrDomEventHandler_onprogress, PrDomEventHandler_onload,
        PrDomEventHandler_onabort, PrDomEventHandler_onerror, PrDomEventHandler_onloadend,
    };
    prDomJsDefineEventHandlers(dom, "FileReader", reading, countOf(reading));
    prDomJsAddTargetClassifier(dom, targetClassOf, nullptr);
    prDomJsAddEventClassifier(dom, eventClassOf, nullptr);
    return binding;
}

void prXhrJsDestroy(PrXhrJs* PR_NULLABLE binding) {
    prMemoryFree(binding);
}

PR_ASSUME_NONNULL_END
