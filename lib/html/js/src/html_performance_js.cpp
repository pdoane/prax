// The performance timeline in lib/js (html_performance_js.h). An entry's wrapper holds a reference to it. A mark's or a
// measure's detail is the structured serialization of its value (pr/js_serialize.h), which each wrapper deserializes
// once. An observer's wrapper keeps its callback, and the observer is held for script while it observes. The obsolete
// PerformanceTiming and PerformanceNavigation are views of the Performance, each a handle of its own that holds a
// reference to it, which the Performance's wrapper keeps ([SameObject]).

#include "html/js/src/html_performance_js.h"

#include "pr/alloc.h"
#include "pr/count_of.h"
#include "pr/dom_js.h"
#include "pr/dom_js_binding.h"
#include "pr/float.h"
#include "pr/html_performance.h"
#include "pr/js_binding.h"
#include "pr/js_serialize.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/webidl_js.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace pr;

namespace {

// The internal values of an entry's wrapper, of a Performance's, and of an observer's.
constexpr uint32_t kInternalDetail = 0;         // a mark's or a measure's detail
constexpr uint32_t kInternalServerTiming = 1;   // a resource's serverTiming
constexpr uint32_t kInternalTiming = 0;         // Performance's timing
constexpr uint32_t kInternalNavigation = 1;     // and navigation
constexpr uint32_t kInternalCallback = 0;       // an observer's callback

HtmlJsRealm* realmOf(void* PR_NULLABLE context) {
    return static_cast<HtmlJsRealm*>(context);
}

bool typeError(PrJsRealm* realm, PrStringView message) {
    return prJsThrowError(realm, PrJsErrorKind_TypeError, message);
}

PrJsValue text(PrJsRealm* realm, PrStringView value) {
    return prJsString(prJsRealmHeap(realm), value);
}

// A plain object, as a toJSON's default steps make one (webidl/#default-tojson-steps).
PrJsObject* jsonObject(PrJsRealm* realm) {
    return prJsObjectCreateInheriting(prJsRealmHeap(realm), prJsRealmObjectPrototype(realm));
}

void jsonMember(PrJsRealm* realm, PrJsObject* object, PrStringView name, PrJsValue value) {
    prJsObjectDefine(prJsRealmHeap(realm), object, name, value, PrJsAttribute_All);
}

bool throwError(PrJsRealm* realm, PrHtmlPerformanceError error) {
    switch (error) {
        case PrHtmlPerformanceError_Syntax:
            return prWebIdlJsThrow(realm, "SyntaxError", "The name is not one that the timeline knows");
        case PrHtmlPerformanceError_InvalidAccess:
            return prWebIdlJsThrow(realm, "InvalidAccessError", "The moment has not happened");
        default:
            return typeError(realm, "Invalid performance timestamp");
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// PerformanceEntry and the interfaces that derive from it

PrHtmlPerformanceEntry* entryOf(void* handle) {
    return static_cast<PrHtmlPerformanceEntry*>(handle);
}

constexpr PrJsHostClass kEntryClass = {
    .name = "PerformanceEntry",
    .retainFn = [](void* handle) { prHtmlPerformanceEntryRetain(entryOf(handle)); },
    .releaseFn = [](void* handle) { prHtmlPerformanceEntryRelease(entryOf(handle)); },
};

constexpr PrJsHostClass entryClass(PrStringView name, const PrJsHostClass* parent = &kEntryClass) {
    return jsDerivedClass(kEntryClass, parent, name);
}

constexpr PrJsHostClass kMarkClass = entryClass("PerformanceMark");
constexpr PrJsHostClass kMeasureClass = entryClass("PerformanceMeasure");
constexpr PrJsHostClass kResourceClass = entryClass("PerformanceResourceTiming");
constexpr PrJsHostClass kNavigationTimingClass = entryClass("PerformanceNavigationTiming", &kResourceClass);

// The wrapper of an entry, of the class of its type.
PrJsValue entryValue(PrJsRealm* realm, PrHtmlPerformanceEntry* entry) {
    const PrJsHostClass* hostClass = &kEntryClass;
    switch (prHtmlPerformanceEntryType(entry)) {
        case PrHtmlPerformanceEntryType_Mark:
            hostClass = &kMarkClass;
            break;
        case PrHtmlPerformanceEntryType_Measure:
            hostClass = &kMeasureClass;
            break;
        case PrHtmlPerformanceEntryType_Navigation:
            hostClass = &kNavigationTimingClass;
            break;
        case PrHtmlPerformanceEntryType_Resource:
            hostClass = &kResourceClass;
            break;
        default:
            break;
    }
    return prJsObjectValue(prJsWrap(realm, hostClass, entry));
}

// An array of entries, which `write` writes with their total.
template <typename Write>
PrJsValue entriesArray(PrJsRealm* realm, Write write) {
    RawArray<PrHtmlPerformanceEntry*> entries = {};
    entries.resize(write(nullptr, 0));
    write(entries.data, entries.count);
    PrJsObject* array = prJsObjectCreateArray(realm);
    for (uint32_t i = 0; i < entries.count; ++i)
        prJsArrayPush(array, entryValue(realm, entries.data[i]));
    entries.reset();
    return prJsObjectValue(array);
}

PrHtmlPerformanceEntry* PR_NULLABLE thisEntry(PrJsCall* call, const PrJsHostClass* hostClass = &kEntryClass) {
    void* handle = prJsCallThisHandle(call, hostClass);
    return handle != nullptr ? entryOf(handle) : nullptr;
}

bool entryName(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlPerformanceEntry* entry = thisEntry(call);
    return entry != nullptr && prJsCallReturn(call, text(prJsCallRealm(call), prHtmlPerformanceEntryName(entry)));
}

bool entryType(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlPerformanceEntry* entry = thisEntry(call);
    return entry != nullptr && prJsCallReturn(call,
        text(prJsCallRealm(call), prHtmlPerformanceEntryTypeName(prHtmlPerformanceEntryType(entry))));
}

template <double (*Get)(const PrHtmlPerformanceEntry*)>
bool entryNumber(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlPerformanceEntry* entry = thisEntry(call);
    return entry != nullptr && prJsCallReturn(call, prJsNumber(Get(entry)));
}

// The detail of a mark or a measure, deserialized once for each wrapper, in its realm
// (user-timing/#dom-performancemark-detail).
bool entryDetail(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlPerformanceEntry* entry = thisEntry(call);
    if (entry == nullptr)
        return false;
    PrStringView detail = prHtmlPerformanceEntryDetail(entry);
    if (detail.data == nullptr)
        return prJsCallReturn(call, prJsNull());
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    PrJsValue value = prJsWrapperInternal(wrapper, kInternalDetail);
    if (prJsValueIsUndefined(value)) {
        if (!prJsDeserialize(prJsWrapperRealm(wrapper), detail, nullptr, 0, &value))
            return false;
        // A detail that is undefined is kept as null, which the getter gives for none, so that it is read once.
        prJsWrapperSetInternal(wrapper, kInternalDetail, prJsValueIsUndefined(value) ? prJsNull() : value);
    }
    return prJsCallReturn(call, value);
}

template <PrHtmlPerformanceMoment Moment>
bool entryMoment(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlPerformanceEntry* entry = thisEntry(call, &kResourceClass);
    return entry != nullptr && prJsCallReturn(call, prJsNumber(prHtmlPerformanceEntryMoment(entry, Moment)));
}

// The attributes of PerformanceResourceTiming that are not moments.
enum {
    ResourceAttribute_InitiatorType,
    ResourceAttribute_DeliveryType,
    ResourceAttribute_NextHopProtocol,
    ResourceAttribute_TransferSize,
    ResourceAttribute_EncodedBodySize,
    ResourceAttribute_DecodedBodySize,
    ResourceAttribute_ResponseStatus,
    ResourceAttribute_ContentType,
    ResourceAttribute_ContentEncoding,
    ResourceAttribute_Count,
};
typedef uint8_t ResourceAttribute;

constexpr PrStringView kResourceAttributeNames[] = {
    "initiatorType", "deliveryType", "nextHopProtocol", "transferSize", "encodedBodySize", "decodedBodySize",
    "responseStatus", "contentType", "contentEncoding",
};
static_assert(countOf(kResourceAttributeNames) == ResourceAttribute_Count);

PrJsValue resourceAttribute(PrJsRealm* realm, const PrHtmlPerformanceEntry* entry, ResourceAttribute attribute) {
    PrHtmlResourceInfo info = prHtmlPerformanceEntryResourceInfo(entry);
    switch (attribute) {
        case ResourceAttribute_InitiatorType:
            return text(realm, prFetchInitiatorName(info.initiator));
        case ResourceAttribute_DeliveryType:
            return text(realm, info.cacheState != PrFetchCacheState_None ? "cache" : "");
        case ResourceAttribute_NextHopProtocol:
            return text(realm, info.nextHopProtocol);
        case ResourceAttribute_TransferSize:
            return prJsNumber(double(info.transferSize));
        case ResourceAttribute_EncodedBodySize:
            return prJsNumber(double(info.encodedBodySize));
        case ResourceAttribute_DecodedBodySize:
            return prJsNumber(double(info.decodedBodySize));
        case ResourceAttribute_ResponseStatus:
            return prJsNumber(info.responseStatus);
        case ResourceAttribute_ContentType:
            return text(realm, info.contentType);
        default:
            return text(realm, info.contentEncoding);
    }
}

template <ResourceAttribute Attribute>
bool entryResourceAttribute(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlPerformanceEntry* entry = thisEntry(call, &kResourceClass);
    return entry != nullptr && prJsCallReturn(call, resourceAttribute(prJsCallRealm(call), entry, Attribute));
}

// A metric's handle, which holds a copy of the metric, since its entry may go first.
struct ServerTiming {
    PrRawString name;
    PrRawString description;
    double duration;
};

ServerTiming* serverTimingOf(void* handle) {
    return static_cast<ServerTiming*>(handle);
}

constexpr PrJsHostClass kServerTimingClass = {
    .name = "PerformanceServerTiming",
    .releaseFn = [](void* handle) {
        ServerTiming* metric = serverTimingOf(handle);
        prRawStringReset(&metric->name);
        prRawStringReset(&metric->description);
        prMemoryFree(metric);
    },
};

ServerTiming* PR_NULLABLE thisServerTiming(PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kServerTimingClass);
    return handle != nullptr ? serverTimingOf(handle) : nullptr;
}

bool serverTimingName(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    ServerTiming* metric = thisServerTiming(call);
    return metric != nullptr && prJsCallReturn(call, text(prJsCallRealm(call), prRawStringView(&metric->name)));
}

bool serverTimingDescription(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    ServerTiming* metric = thisServerTiming(call);
    return metric != nullptr && prJsCallReturn(call, text(prJsCallRealm(call), prRawStringView(&metric->description)));
}

bool serverTimingDuration(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    ServerTiming* metric = thisServerTiming(call);
    return metric != nullptr && prJsCallReturn(call, prJsNumber(metric->duration));
}

bool serverTimingToJson(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    ServerTiming* metric = thisServerTiming(call);
    if (metric == nullptr)
        return false;
    PrJsObject* object = jsonObject(realm);
    jsonMember(realm, object, "name", text(realm, prRawStringView(&metric->name)));
    jsonMember(realm, object, "duration", prJsNumber(metric->duration));
    jsonMember(realm, object, "description", text(realm, prRawStringView(&metric->description)));
    return prJsCallReturn(call, prJsObjectValue(object));
}

// serverTiming, one frozen array for each wrapper (server-timing/#the-servertiming-attribute), of its realm.
PrJsValue serverTimingArray(PrJsObject* wrapper, const PrHtmlPerformanceEntry* entry) {
    return jsSameObject(wrapper, kInternalServerTiming, [&](PrJsRealm* home) {
        PrJsObject* array = prJsObjectCreateArray(home);
        for (uint32_t i = 0; i < prHtmlPerformanceEntryServerTimingCount(entry); ++i) {
            PrHtmlServerTiming metric = prHtmlPerformanceEntryServerTiming(entry, i);
            ServerTiming* copy = allocZeroed<ServerTiming>();
            copy->name = prRawStringCopy(metric.name);
            copy->description = prRawStringCopy(metric.description);
            copy->duration = metric.duration;
            prJsArrayPush(array, prJsObjectValue(prJsWrap(home, &kServerTimingClass, copy)));
        }
        prJsObjectFreeze(home, array);
        return prJsObjectValue(array);
    });
}

bool entryServerTiming(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlPerformanceEntry* entry = thisEntry(call, &kResourceClass);
    if (entry == nullptr)
        return false;
    return prJsCallReturn(call, serverTimingArray(prJsCallThisWrapper(call), entry));
}

PrStringView navigationTypeName(PrHtmlNavigationType type) {
    switch (type) {
        case PrHtmlNavigationType_Reload:
            return "reload";
        case PrHtmlNavigationType_BackForward:
            return "back_forward";
        default:
            return "navigate";
    }
}

bool navigationType(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlPerformanceEntry* entry = thisEntry(call, &kNavigationTimingClass);
    return entry != nullptr && prJsCallReturn(call,
        text(prJsCallRealm(call), navigationTypeName(prHtmlPerformanceEntryNavigationType(entry))));
}

bool navigationRedirectCount(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlPerformanceEntry* entry = thisEntry(call, &kNavigationTimingClass);
    return entry != nullptr && prJsCallReturn(call, prJsNumber(prHtmlPerformanceEntryRedirectCount(entry)));
}

// The moments that PerformanceResourceTiming and PerformanceNavigationTiming add as attributes.
constexpr PrHtmlPerformanceMoment kFetchMoments[] = {
    PrHtmlPerformanceMoment_WorkerStart, PrHtmlPerformanceMoment_RedirectStart, PrHtmlPerformanceMoment_RedirectEnd,
    PrHtmlPerformanceMoment_FetchStart, PrHtmlPerformanceMoment_DomainLookupStart,
    PrHtmlPerformanceMoment_DomainLookupEnd, PrHtmlPerformanceMoment_ConnectStart, PrHtmlPerformanceMoment_ConnectEnd,
    PrHtmlPerformanceMoment_SecureConnectionStart, PrHtmlPerformanceMoment_RequestStart,
    PrHtmlPerformanceMoment_FinalResponseHeadersStart, PrHtmlPerformanceMoment_FirstInterimResponseStart,
    PrHtmlPerformanceMoment_ResponseStart, PrHtmlPerformanceMoment_ResponseEnd,
};

constexpr PrHtmlPerformanceMoment kLoadMoments[] = {
    PrHtmlPerformanceMoment_UnloadEventStart, PrHtmlPerformanceMoment_UnloadEventEnd,
    PrHtmlPerformanceMoment_DomInteractive, PrHtmlPerformanceMoment_DomContentLoadedEventStart,
    PrHtmlPerformanceMoment_DomContentLoadedEventEnd, PrHtmlPerformanceMoment_DomComplete,
    PrHtmlPerformanceMoment_LoadEventStart, PrHtmlPerformanceMoment_LoadEventEnd,
};

// toJSON (webidl/#default-tojson-steps): an object of the attributes of each interface of the entry.
bool entryToJson(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrHtmlPerformanceEntry* entry = thisEntry(call);
    if (entry == nullptr)
        return false;
    PrJsObject* object = jsonObject(realm);
    PrHtmlPerformanceEntryType type = prHtmlPerformanceEntryType(entry);
    jsonMember(realm, object, "name", text(realm, prHtmlPerformanceEntryName(entry)));
    jsonMember(realm, object, "entryType", text(realm, prHtmlPerformanceEntryTypeName(type)));
    jsonMember(realm, object, "startTime", prJsNumber(prHtmlPerformanceEntryStartTime(entry)));
    jsonMember(realm, object, "duration", prJsNumber(prHtmlPerformanceEntryDuration(entry)));
    bool navigation = type == PrHtmlPerformanceEntryType_Navigation;
    if (!navigation && type != PrHtmlPerformanceEntryType_Resource)
        return prJsCallReturn(call, prJsObjectValue(object));
    for (uint32_t i = 0; i < ResourceAttribute_Count; ++i)
        jsonMember(realm, object, kResourceAttributeNames[i], resourceAttribute(realm, entry, ResourceAttribute(i)));
    jsonMember(realm, object, "serverTiming", serverTimingArray(prJsCallThisWrapper(call), entry));
    uint32_t fetchCount = uint32_t(countOf(kFetchMoments));
    uint32_t count = fetchCount + (navigation ? uint32_t(countOf(kLoadMoments)) : 0);
    for (uint32_t i = 0; i < count; ++i) {
        PrHtmlPerformanceMoment moment = i < fetchCount ? kFetchMoments[i] : kLoadMoments[i - fetchCount];
        jsonMember(realm, object, prHtmlPerformanceMomentName(moment), prJsNumber(prHtmlPerformanceEntryMoment(entry, moment)));
    }
    if (navigation) {
        jsonMember(realm, object, "type", text(realm, navigationTypeName(prHtmlPerformanceEntryNavigationType(entry))));
        jsonMember(realm, object, "redirectCount", prJsNumber(prHtmlPerformanceEntryRedirectCount(entry)));
    }
    return prJsCallReturn(call, prJsObjectValue(object));
}

// ---------------------------------------------------------------------------------------------------------------------
// Performance (hr-time-3/#sec-performance) and its partial interfaces

PrHtmlPerformance* PR_NULLABLE thisPerformance(HtmlJsRealm* realm, PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &realm->engine->classes[HtmlJsClass_Performance]);
    return handle != nullptr ? prHtmlPerformanceQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
}

bool performanceNow(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlPerformance* performance = thisPerformance(realmOf(context), call);
    return performance != nullptr && prJsCallReturn(call, prJsNumber(prHtmlPerformanceNow(performance)));
}

bool performanceTimeOrigin(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlPerformance* performance = thisPerformance(realmOf(context), call);
    return performance != nullptr && prJsCallReturn(call, prJsNumber(prHtmlPerformanceTimeOrigin(performance)));
}

// The type argument of a call that filters by type. Writes Count for a type that the timeline does not know, which has
// no entries.
bool readType(PrJsRealm* realm, PrJsValue value, PrHtmlPerformanceEntryType* out, bool* known) {
    PrStringView name = {};
    if (!prJsValueToString(realm, value, &name))
        return false;
    *out = prHtmlPerformanceEntryTypeFromName(name);
    *known = *out != PrHtmlPerformanceEntryType_Count;
    return true;
}

// The filter of getEntries, getEntriesByType and getEntriesByName, by `Call`. `*known` is false for a type that the
// timeline does not know.
enum {
    EntriesCall_All,
    EntriesCall_ByType,
    EntriesCall_ByName,
};
typedef uint8_t EntriesCall;

bool readFilter(PrJsCall* call, EntriesCall kind, PrHtmlPerformanceEntryType* type, PrStringView* name, bool* known) {
    PrJsRealm* realm = prJsCallRealm(call);
    *type = PrHtmlPerformanceEntryType_Count;
    *name = {};
    *known = true;
    if (kind == EntriesCall_ByType)
        return readType(realm, prJsCallArg(call, 0), type, known);
    if (kind == EntriesCall_ByName) {
        if (!prJsValueToString(realm, prJsCallArg(call, 0), name))
            return false;
        PrJsValue given = prJsCallArg(call, 1);
        return prJsValueIsUndefined(given) || readType(realm, given, type, known);
    }
    return true;
}

template <EntriesCall Kind>
bool performanceEntries(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrHtmlPerformance* performance = thisPerformance(realmOf(context), call);
    PrHtmlPerformanceEntryType type = 0;
    PrStringView name = {};
    bool known = true;
    if (performance == nullptr || !readFilter(call, Kind, &type, &name, &known))
        return false;
    if (!known)
        return prJsCallReturn(call, prJsObjectValue(prJsObjectCreateArray(realm)));
    return prJsCallReturn(call,
        entriesArray(realm, [&](PrHtmlPerformanceEntry* PR_NONNULL* PR_NULLABLE out, uint32_t capacity) {
            return prHtmlPerformanceEntries(performance, type, name, out, capacity);
        }));
}

// Serializes the detail member of a mark's or a measure's options into `out` where it is given and not null: once the
// options' members are all converted, as the steps that take the options serialize it.
bool serializeDetail(PrJsRealm* realm, PrJsValue detail, PrRawString* out) {
    if (prJsValueIsUndefined(detail) || prJsValueIsNull(detail))
        return true;
    return htmlJsSerialize(realm, detail, nullptr, 0, out);
}

// A mark from the arguments of PerformanceMark's constructor (user-timing/#the-performancemark-constructor), with a
// reference that the caller holds, or null after throwing.
PrHtmlPerformanceEntry* PR_NULLABLE createMark(PrJsCall* call, PrHtmlPerformance* performance) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrStringView name = {};
    if (!prJsValueToString(realm, prJsCallArg(call, 0), &name))
        return nullptr;
    PrJsValue options = prJsCallArg(call, 1);
    double startTime = 0;
    bool hasStart = false;
    PrRawString detail = prRawStringNull();
    PrJsValue given = prJsUndefined();
    PrJsValue start = prJsUndefined();
    if (!prJsValueIsUndefined(options) && !prJsValueIsNull(options)) {
        if (prJsValueObject(options) == nullptr) {
            typeError(realm, "The options are not a dictionary");
            return nullptr;
        }
        // The members in order (webidl/#es-dictionary).
        bool ok = prJsValueProperty(realm, options, "detail", &given) && prJsValueProperty(realm, options, "startTime", &start);
        hasStart = ok && !prJsValueIsUndefined(start);
        ok = ok && (!hasStart || prJsValueToNumber(realm, start, &startTime));
        if (ok && hasStart && !prF64IsFinite(startTime))
            ok = typeError(realm, "startTime is not finite");
        if (!ok)
            return nullptr;
    }
    PrHtmlPerformanceEntry* mark = nullptr;
    PrHtmlPerformanceError error = prHtmlPerformanceEntryCreateMark(performance, name, hasStart ? &startTime : nullptr, &mark);
    if (error != PrHtmlPerformanceError_None) {
        throwError(realm, error);
        return nullptr;
    }
    // The detail serializes once the mark is made, last (user-timing/#the-performancemark-constructor).
    if (!serializeDetail(realm, given, &detail)) {
        prHtmlPerformanceEntryRelease(mark);
        return nullptr;
    }
    prHtmlPerformanceEntrySetDetail(mark, prRawStringView(&detail));
    prRawStringReset(&detail);
    return mark;
}

// The wrapper of an entry that the caller holds a reference to, which this releases.
PrJsValue takeEntry(PrJsRealm* realm, PrHtmlPerformanceEntry* entry) {
    PrJsValue value = entryValue(realm, entry);
    prHtmlPerformanceEntryRelease(entry);
    return value;
}

bool performanceMark(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlPerformance* performance = thisPerformance(realmOf(context), call);
    PrHtmlPerformanceEntry* entry = performance != nullptr ? createMark(call, performance) : nullptr;
    if (entry == nullptr)
        return false;
    prHtmlPerformanceEntryQueue(performance, entry);
    return prJsCallReturn(call, takeEntry(prJsCallRealm(call), entry));
}

// The window of the realm's global, whose timeline the constructors use.
PrHtmlPerformance* PR_NULLABLE globalPerformance(HtmlJsRealm* realm, PrJsCall* call, PrStringView interface) {
    if (!prJsCallIsConstruct(call)) {
        typeError(prJsCallRealm(call), "the constructor must be called with new");
        return nullptr;
    }
    PrHtmlWindow* window = htmlJsRealmWindow(realm);
    if (window == nullptr) {
        PrRawString message = prRawStringCopy(interface);
        prRawStringAppend(&message, " needs a window");
        typeError(prJsCallRealm(call), prRawStringView(&message));
        prRawStringReset(&message);
        return nullptr;
    }
    return prHtmlWindowPerformance(window);
}

bool markConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlPerformance* performance = globalPerformance(realmOf(context), call, "PerformanceMark");
    PrHtmlPerformanceEntry* entry = performance != nullptr ? createMark(call, performance) : nullptr;
    return entry != nullptr && prJsCallReturn(call, takeEntry(prJsCallRealm(call), entry));
}

// A member of a measure's options that is (DOMString or DOMHighResTimeStamp), whose string the current scope keeps.
bool readTimestamp(PrJsRealm* realm, PrJsValue options, PrStringView member, PrHtmlPerformanceTimestamp* out) {
    PrJsValue value = prJsUndefined();
    if (!prJsValueProperty(realm, options, member, &value))
        return false;
    if (prJsValueIsNumber(value)) {
        out->kind = PrHtmlPerformanceTimestampKind_Time;
        out->time = prJsValueNumber(value);
    } else if (!prJsValueIsUndefined(value)) {
        out->kind = PrHtmlPerformanceTimestampKind_Name;
        return prJsValueToString(realm, value, &out->name);
    }
    return true;
}

// measure(measureName, startOrMeasureOptions, endMark) (user-timing/#measure-method).
bool performanceMeasure(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrHtmlPerformance* performance = thisPerformance(realmOf(context), call);
    PrHtmlPerformanceMeasureDesc desc = {};
    if (performance == nullptr || !prJsValueToString(realm, prJsCallArg(call, 0), &desc.name))
        return false;
    PrRawString detail = prRawStringNull();
    PrJsValue first = prJsCallArg(call, 1);
    PrJsValue given = prJsUndefined();
    bool ok = true;
    if (prJsValueObject(first) != nullptr) {
        // The members in order (webidl/#es-dictionary): detail, duration, end and start, each converted as it is read.
        PrJsValue duration = prJsUndefined();
        ok = prJsValueProperty(realm, first, "detail", &given) &&
            prJsValueProperty(realm, first, "duration", &duration);
        desc.hasDuration = ok && !prJsValueIsUndefined(duration);
        ok = ok && (!desc.hasDuration || prJsValueToNumber(realm, duration, &desc.duration)) &&
            readTimestamp(realm, first, "end", &desc.end) && readTimestamp(realm, first, "start", &desc.start);
        bool hasDetail = !prJsValueIsUndefined(given);
        desc.hasOptions = hasDetail || desc.hasDuration || desc.start.kind != PrHtmlPerformanceTimestampKind_None ||
            desc.end.kind != PrHtmlPerformanceTimestampKind_None;
    } else if (!prJsValueIsUndefined(first) && !prJsValueIsNull(first)) {
        // Null, as undefined, is the union's dictionary, empty (webidl/#es-union).
        desc.start.kind = PrHtmlPerformanceTimestampKind_Name;
        ok = prJsValueToString(realm, first, &desc.start.name);
    }
    PrJsValue endMark = prJsCallArg(call, 2);
    if (ok && !prJsValueIsUndefined(endMark))
        ok = prJsValueToString(realm, endMark, &desc.endMark);
    PrHtmlPerformanceEntry* entry = nullptr;
    PrHtmlPerformanceError error =
        ok ? prHtmlPerformanceEntryCreateMeasure(performance, &desc, &entry) : PrHtmlPerformanceError_None;
    if (!ok)
        return false;
    if (error != PrHtmlPerformanceError_None)
        return throwError(realm, error);
    // The detail serializes once the measure is made, last (user-timing/#measure-method).
    if (!serializeDetail(realm, given, &detail)) {
        prHtmlPerformanceEntryRelease(entry);
        return false;
    }
    prHtmlPerformanceEntrySetDetail(entry, prRawStringView(&detail));
    prRawStringReset(&detail);
    prHtmlPerformanceEntryQueue(performance, entry);
    return prJsCallReturn(call, takeEntry(realm, entry));
}

// clearMarks and clearMeasures, by `Type`.
template <PrHtmlPerformanceEntryType Type>
bool performanceClear(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlPerformance* performance = thisPerformance(realmOf(context), call);
    PrJsValue given = prJsCallArg(call, 0);
    PrStringView name = {};
    if (performance == nullptr || (!prJsValueIsUndefined(given) && !prJsValueToString(prJsCallRealm(call), given, &name)))
        return false;
    prHtmlPerformanceClear(performance, Type, name);
    return true;
}

bool performanceClearResourceTimings(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlPerformance* performance = thisPerformance(realmOf(context), call);
    if (performance == nullptr)
        return false;
    prHtmlPerformanceClearResourceTimings(performance);
    return true;
}

bool performanceSetResourceTimingBufferSize(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlPerformance* performance = thisPerformance(realmOf(context), call);
    uint32_t size = 0;
    if (performance == nullptr || !prJsValueToUint32(prJsCallRealm(call), prJsCallArg(call, 0), &size))
        return false;
    prHtmlPerformanceSetResourceTimingBufferSize(performance, size);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// PerformanceTiming and PerformanceNavigation, the obsolete views of the window's navigation

// A view's handle, which holds a reference to its Performance.
struct LegacyView {
    PrHtmlPerformance* performance;
};

LegacyView* viewOf(void* handle) {
    return static_cast<LegacyView*>(handle);
}

void viewRelease(void* handle) {
    LegacyView* view = viewOf(handle);
    prDomEventTargetRelease(prHtmlPerformanceAsEventTarget(view->performance));
    prMemoryFree(view);
}

// A view lives by its Performance's root, which is its window's.
PrJsOpaqueRoot viewRoot(void* handle) {
    return prDomJsTargetRoot(prHtmlPerformanceAsEventTarget(viewOf(handle)->performance));
}

constexpr PrJsHostClass kTimingClass = {.name = "PerformanceTiming", .releaseFn = viewRelease, .rootFn = viewRoot};

constexpr PrJsHostClass kLegacyNavigationClass = {
    .name = "PerformanceNavigation",
    .releaseFn = viewRelease,
    .rootFn = viewRoot,
};

// timing and navigation, by `Class`: a view that the Performance's wrapper keeps at `Internal`.
template <const PrJsHostClass* Class, uint32_t Internal>
bool performanceView(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlPerformance* performance = thisPerformance(realmOf(context), call);
    if (performance == nullptr)
        return false;
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    PrJsValue value = jsSameObject(wrapper, Internal, [&](PrJsRealm* home) {
        LegacyView* view = allocZeroed<LegacyView>();
        view->performance = performance;
        prDomEventTargetRetain(prHtmlPerformanceAsEventTarget(performance));
        return prJsObjectValue(prJsWrap(home, Class, view));
    });
    return prJsCallReturn(call, value);
}

PrHtmlPerformance* PR_NULLABLE thisView(PrJsCall* call, const PrJsHostClass* hostClass) {
    void* handle = prJsCallThisHandle(call, hostClass);
    return handle != nullptr ? viewOf(handle)->performance : nullptr;
}

template <PrHtmlPerformanceMoment Moment>
bool timingMoment(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlPerformance* performance = thisView(call, &kTimingClass);
    return performance != nullptr && prJsCallReturn(call, prJsNumber(prHtmlPerformanceTimingMoment(performance, Moment)));
}

bool timingToJson(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrHtmlPerformance* performance = thisView(call, &kTimingClass);
    if (performance == nullptr)
        return false;
    PrJsObject* object = jsonObject(realm);
    for (uint32_t i = 0; i < PrHtmlPerformanceMoment_LegacyCount; ++i) {
        PrHtmlPerformanceMoment moment = PrHtmlPerformanceMoment(i);
        jsonMember(realm, object, prHtmlPerformanceMomentName(moment),
            prJsNumber(prHtmlPerformanceTimingMoment(performance, moment)));
    }
    return prJsCallReturn(call, prJsObjectValue(object));
}

bool legacyNavigationType(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlPerformance* performance = thisView(call, &kLegacyNavigationClass);
    return performance != nullptr && prJsCallReturn(call, prJsNumber(prHtmlPerformanceNavigationType(performance)));
}

bool legacyRedirectCount(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlPerformance* performance = thisView(call, &kLegacyNavigationClass);
    return performance != nullptr && prJsCallReturn(call, prJsNumber(prHtmlPerformanceRedirectCount(performance)));
}

bool legacyNavigationToJson(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrHtmlPerformance* performance = thisView(call, &kLegacyNavigationClass);
    if (performance == nullptr)
        return false;
    PrJsObject* object = jsonObject(realm);
    jsonMember(realm, object, "type", prJsNumber(prHtmlPerformanceNavigationType(performance)));
    jsonMember(realm, object, "redirectCount", prJsNumber(prHtmlPerformanceRedirectCount(performance)));
    return prJsCallReturn(call, prJsObjectValue(object));
}

// hr-time-3/#dom-performance-tojson: its timeOrigin, and the views' toJSON.
bool performanceToJson(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrHtmlPerformance* performance = thisPerformance(realmOf(context), call);
    if (performance == nullptr)
        return false;
    PrJsObject* object = jsonObject(realm);
    jsonMember(realm, object, "timeOrigin", prJsNumber(prHtmlPerformanceTimeOrigin(performance)));
    const PrStringView members[] = {"timing", "navigation"};
    for (PrStringView name : members) {
        PrJsValue view = prJsUndefined();
        PrJsValue toJson = prJsUndefined();
        PrJsValue value = prJsUndefined();
        if (!prJsValueProperty(realm, prJsCallThis(call), name, &view) ||
                !prJsValueProperty(realm, view, "toJSON", &toJson) || !prJsCall(realm, toJson, view, nullptr, 0, &value))
            return false;
        jsonMember(realm, object, name, value);
    }
    return prJsCallReturn(call, prJsObjectValue(object));
}

// ---------------------------------------------------------------------------------------------------------------------
// PerformanceObserver and PerformanceObserverEntryList (performance-timeline/#the-performanceobserver-interface)

PrHtmlPerformanceEntryList* listOf(void* handle) {
    return static_cast<PrHtmlPerformanceEntryList*>(handle);
}

constexpr PrJsHostClass kEntryListClass = {
    .name = "PerformanceObserverEntryList",
    .retainFn = [](void* handle) { prHtmlPerformanceEntryListRetain(listOf(handle)); },
    .releaseFn = [](void* handle) { prHtmlPerformanceEntryListRelease(listOf(handle)); },
};

template <EntriesCall Kind>
bool listEntries(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    void* handle = prJsCallThisHandle(call, &kEntryListClass);
    PrHtmlPerformanceEntryType type = 0;
    PrStringView name = {};
    bool known = true;
    if (handle == nullptr || !readFilter(call, Kind, &type, &name, &known))
        return false;
    if (!known)
        return prJsCallReturn(call, prJsObjectValue(prJsObjectCreateArray(realm)));
    PrHtmlPerformanceEntryList* list = listOf(handle);
    return prJsCallReturn(call,
        entriesArray(realm, [&](PrHtmlPerformanceEntry* PR_NONNULL* PR_NULLABLE out, uint32_t capacity) {
            return prHtmlPerformanceEntryListEntries(list, type, name, out, capacity);
        }));
}

PrHtmlPerformanceObserver* observerOf(void* handle) {
    return static_cast<PrHtmlPerformanceObserver*>(handle);
}

// An observer is held for script while it observes, so that its callback runs whoever else holds it.
bool observerHeld(const void* root, uint32_t wrappers, const PrJsHeap* heap) {
    (void)wrappers;
    (void)heap;
    return prHtmlPerformanceObserverRegistered(static_cast<const PrHtmlPerformanceObserver*>(root));
}

constexpr PrJsOpaqueRootKind kObserverRoot = {.heldFn = observerHeld};

constexpr PrJsHostClass kObserverClass = {
    .name = "PerformanceObserver",
    .retainFn = [](void* handle) { prHtmlPerformanceObserverRetain(observerOf(handle)); },
    .releaseFn = [](void* handle) { prHtmlPerformanceObserverRelease(observerOf(handle)); },
    .rootKind = &kObserverRoot,
};

// Calls the observer's callback with the entries, the observer, and an options object that has droppedEntriesCount for
// the first call after an observe. An exception that the callback throws is reported.
void observerInvoke(void* PR_NULLABLE context, PrHtmlPerformanceObserver* observer, PrHtmlPerformanceEntryList* entries,
        const uint64_t* PR_NULLABLE droppedEntries) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsRealm* jsRealm = realm->realm;
    PrJsHeap* heap = prJsRealmHeap(jsRealm);
    uint32_t scope = prJsScopeBegin(heap);
    PrJsObject* wrapper = prJsWrap(jsRealm, &kObserverClass, observer);
    PrJsObject* options = jsonObject(jsRealm);
    if (droppedEntries != nullptr)
        jsonMember(jsRealm, options, "droppedEntriesCount", prJsNumber(double(*droppedEntries)));
    PrJsValue args[] = {
        prJsObjectValue(prJsWrap(jsRealm, &kEntryListClass, entries)),
        prJsObjectValue(wrapper),
        prJsObjectValue(options),
    };
    if (!prJsCall(jsRealm, prJsWrapperInternal(wrapper, kInternalCallback), args[1], args, 3, nullptr))
        htmlJsReport(realm->engine, jsRealm);
    prJsScopeEnd(heap, scope);
}

bool observerConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrHtmlPerformance* performance = globalPerformance(realm, call, "PerformanceObserver");
    if (performance == nullptr)
        return false;
    PrJsValue callback = prJsCallArg(call, 0);
    if (!prJsValueIsCallable(callback))
        return typeError(jsRealm, "The callback is not a function");
    PrHtmlPerformanceObserverCallback hooks = {.invoke = observerInvoke, .context = realm};
    PrHtmlPerformanceObserver* observer = prHtmlPerformanceObserverCreate(performance, &hooks);
    PrJsObject* wrapper = prJsWrap(jsRealm, &kObserverClass, observer);
    prHtmlPerformanceObserverRelease(observer);
    prJsWrapperSetInternal(wrapper, kInternalCallback, callback);
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

PrHtmlPerformanceObserver* PR_NULLABLE thisObserver(PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kObserverClass);
    return handle != nullptr ? observerOf(handle) : nullptr;
}

// Adds the type that `value` names to `*types` if the timeline supports it.
bool addType(PrJsRealm* realm, PrJsValue value, uint32_t* types) {
    PrHtmlPerformanceEntryType type = 0;
    bool known = false;
    if (!readType(realm, value, &type, &known))
        return false;
    if (known)
        *types |= 1u << type;
    return true;
}

// observe(options) (performance-timeline/#observe-method): entryTypes, or type with buffered, but not both.
bool observerObserve(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrHtmlPerformanceObserver* observer = thisObserver(call);
    if (observer == nullptr)
        return false;
    PrJsValue options = prJsCallArg(call, 0);
    if (prJsValueObject(options) == nullptr && !prJsValueIsUndefined(options) && !prJsValueIsNull(options))
        return typeError(realm, "The options are not a dictionary");
    PrJsValue buffered = prJsUndefined();
    PrJsValue entryTypes = prJsUndefined();
    PrJsValue type = prJsUndefined();
    if (prJsValueObject(options) != nullptr && (!prJsValueProperty(realm, options, "buffered", &buffered) ||
            !prJsValueProperty(realm, options, "entryTypes", &entryTypes) || !prJsValueProperty(realm, options, "type", &type)))
        return false;
    bool hasEntryTypes = !prJsValueIsUndefined(entryTypes);
    bool hasType = !prJsValueIsUndefined(type);
    if (!hasEntryTypes && !hasType)
        return typeError(realm, "observe needs entryTypes or type");
    if (hasEntryTypes && hasType)
        return typeError(realm, "entryTypes takes no other member");
    PrHtmlPerformanceObserverInit init = {.mode = 0, .types = 0, .buffered = prJsValueToBoolean(buffered)};
    if (hasEntryTypes) {
        init.mode = PrHtmlPerformanceObserverMode_Multiple;
        init.buffered = false;
        struct Types {
            PrJsRealm* realm;
            uint32_t* types;
        } read = {.realm = realm, .types = &init.types};
        auto item = [](void* PR_NULLABLE data, PrJsValue value) {
            Types* at = static_cast<Types*>(data);
            return addType(at->realm, value, at->types);
        };
        if (!prJsValueSequence(realm, entryTypes, item, &read))
            return false;
    } else {
        init.mode = PrHtmlPerformanceObserverMode_Single;
        if (!addType(realm, type, &init.types))
            return false;
    }
    if (!prHtmlPerformanceObserverObserve(observer, &init))
        return prWebIdlJsThrow(realm, "InvalidModificationError", "The observer uses the other form of observe");
    return true;
}

bool observerDisconnect(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlPerformanceObserver* observer = thisObserver(call);
    if (observer == nullptr)
        return false;
    prHtmlPerformanceObserverDisconnect(observer);
    return true;
}

bool observerTakeRecords(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrHtmlPerformanceObserver* observer = thisObserver(call);
    if (observer == nullptr)
        return false;
    PrHtmlPerformanceEntryList* list = prHtmlPerformanceObserverTakeRecords(observer);
    PrJsValue array = entriesArray(realm, [&](PrHtmlPerformanceEntry* PR_NONNULL* PR_NULLABLE out, uint32_t capacity) {
        return prHtmlPerformanceEntryListEntries(list, PrHtmlPerformanceEntryType_Count, PrStringView{}, out, capacity);
    });
    prHtmlPerformanceEntryListRelease(list);
    return prJsCallReturn(call, array);
}

// supportedEntryTypes (performance-timeline/#supportedentrytypes-attribute): one frozen array for each realm, which the
// window's wrapper keeps.
bool observerSupportedEntryTypes(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrJsObject* global = prJsRealmGlobal(jsRealm);
    PrJsValue value = prJsWrapperInternal(global, kHtmlJsWindowEntryTypes);
    if (prJsValueIsUndefined(value) || htmlJsRealmWindow(realm) == nullptr) {
        PrJsObject* array = prJsObjectCreateArray(jsRealm);
        for (uint32_t i = 0; i < PrHtmlPerformanceEntryType_Count; ++i)
            prJsArrayPush(array, text(jsRealm, prHtmlPerformanceEntryTypeName(PrHtmlPerformanceEntryType(i))));
        prJsObjectFreeze(jsRealm, array);
        value = prJsObjectValue(array);
        if (htmlJsRealmWindow(realm) != nullptr)
            prJsWrapperSetInternal(global, kHtmlJsWindowEntryTypes, value);
    }
    return prJsCallReturn(call, value);
}

// The window's performance ([Replaceable]).
bool windowPerformance(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    void* handle = prJsCallThisHandle(call, &realm->engine->classes[HtmlJsClass_Window]);
    PrHtmlWindow* window = handle != nullptr ? prHtmlWindowQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
    if (window == nullptr)
        return false;
    PrHtmlPerformance* performance = prHtmlWindowPerformance(window);
    return prJsCallReturn(call, prJsObjectValue(prDomJsWrap(realm->dom, prHtmlPerformanceAsEventTarget(performance))));
}

// ---------------------------------------------------------------------------------------------------------------------
// Classes

constexpr PrJsMember kPerformanceMembers[] = {
    jsOperation("now", 0, performanceNow),
    jsAttribute("timeOrigin", performanceTimeOrigin),
    jsOperation("toJSON", 0, performanceToJson),
    jsOperation("getEntries", 0, performanceEntries<EntriesCall_All>),
    jsOperation("getEntriesByType", 1, performanceEntries<EntriesCall_ByType>),
    jsOperation("getEntriesByName", 1, performanceEntries<EntriesCall_ByName>),
    jsOperation("mark", 1, performanceMark),
    jsOperation("measure", 1, performanceMeasure),
    jsOperation("clearMarks", 0, performanceClear<PrHtmlPerformanceEntryType_Mark>),
    jsOperation("clearMeasures", 0, performanceClear<PrHtmlPerformanceEntryType_Measure>),
    jsOperation("clearResourceTimings", 0, performanceClearResourceTimings),
    jsOperation("setResourceTimingBufferSize", 1, performanceSetResourceTimingBufferSize),
    jsAttribute("timing", performanceView<&kTimingClass, kInternalTiming>),
    jsAttribute("navigation", performanceView<&kLegacyNavigationClass, kInternalNavigation>),
};

constexpr PrJsMember kEntryMembers[] = {
    jsAttribute("name", entryName),
    jsAttribute("entryType", entryType),
    jsAttribute("startTime", entryNumber<prHtmlPerformanceEntryStartTime>),
    jsAttribute("duration", entryNumber<prHtmlPerformanceEntryDuration>),
    jsOperation("toJSON", 0, entryToJson),
};

constexpr PrJsMember kDetailMembers[] = {jsAttribute("detail", entryDetail)};

template <PrHtmlPerformanceMoment Moment>
constexpr PrJsMember moment(PrStringView name) {
    return jsAttribute(name, entryMoment<Moment>);
}

template <ResourceAttribute Attribute>
constexpr PrJsMember resourceMember() {
    return jsAttribute(kResourceAttributeNames[Attribute], entryResourceAttribute<Attribute>);
}

constexpr PrJsMember kResourceMembers[] = {
    resourceMember<ResourceAttribute_InitiatorType>(),
    resourceMember<ResourceAttribute_DeliveryType>(),
    resourceMember<ResourceAttribute_NextHopProtocol>(),
    moment<PrHtmlPerformanceMoment_WorkerStart>("workerStart"),
    moment<PrHtmlPerformanceMoment_RedirectStart>("redirectStart"),
    moment<PrHtmlPerformanceMoment_RedirectEnd>("redirectEnd"),
    moment<PrHtmlPerformanceMoment_FetchStart>("fetchStart"),
    moment<PrHtmlPerformanceMoment_DomainLookupStart>("domainLookupStart"),
    moment<PrHtmlPerformanceMoment_DomainLookupEnd>("domainLookupEnd"),
    moment<PrHtmlPerformanceMoment_ConnectStart>("connectStart"),
    moment<PrHtmlPerformanceMoment_ConnectEnd>("connectEnd"),
    moment<PrHtmlPerformanceMoment_SecureConnectionStart>("secureConnectionStart"),
    moment<PrHtmlPerformanceMoment_RequestStart>("requestStart"),
    moment<PrHtmlPerformanceMoment_FinalResponseHeadersStart>("finalResponseHeadersStart"),
    moment<PrHtmlPerformanceMoment_FirstInterimResponseStart>("firstInterimResponseStart"),
    moment<PrHtmlPerformanceMoment_ResponseStart>("responseStart"),
    moment<PrHtmlPerformanceMoment_ResponseEnd>("responseEnd"),
    resourceMember<ResourceAttribute_TransferSize>(),
    resourceMember<ResourceAttribute_EncodedBodySize>(),
    resourceMember<ResourceAttribute_DecodedBodySize>(),
    resourceMember<ResourceAttribute_ResponseStatus>(),
    resourceMember<ResourceAttribute_ContentType>(),
    resourceMember<ResourceAttribute_ContentEncoding>(),
    jsAttribute("serverTiming", entryServerTiming),
    jsOperation("toJSON", 0, entryToJson),
};

constexpr PrJsMember kNavigationTimingMembers[] = {
    moment<PrHtmlPerformanceMoment_UnloadEventStart>("unloadEventStart"),
    moment<PrHtmlPerformanceMoment_UnloadEventEnd>("unloadEventEnd"),
    moment<PrHtmlPerformanceMoment_DomInteractive>("domInteractive"),
    moment<PrHtmlPerformanceMoment_DomContentLoadedEventStart>("domContentLoadedEventStart"),
    moment<PrHtmlPerformanceMoment_DomContentLoadedEventEnd>("domContentLoadedEventEnd"),
    moment<PrHtmlPerformanceMoment_DomComplete>("domComplete"),
    moment<PrHtmlPerformanceMoment_LoadEventStart>("loadEventStart"),
    moment<PrHtmlPerformanceMoment_LoadEventEnd>("loadEventEnd"),
    jsAttribute("type", navigationType),
    jsAttribute("redirectCount", navigationRedirectCount),
    jsOperation("toJSON", 0, entryToJson),
};

constexpr PrJsMember kServerTimingMembers[] = {
    jsAttribute("name", serverTimingName),
    jsAttribute("duration", serverTimingDuration),
    jsAttribute("description", serverTimingDescription),
    jsOperation("toJSON", 0, serverTimingToJson),
};

constexpr PrJsMember kObserverMembers[] = {
    jsOperation("observe", 0, observerObserve),
    jsOperation("disconnect", 0, observerDisconnect),
    jsOperation("takeRecords", 0, observerTakeRecords),
    jsStaticAttribute("supportedEntryTypes", observerSupportedEntryTypes),
};

constexpr PrJsMember kEntryListMembers[] = {
    jsOperation("getEntries", 0, listEntries<EntriesCall_All>),
    jsOperation("getEntriesByType", 1, listEntries<EntriesCall_ByType>),
    jsOperation("getEntriesByName", 1, listEntries<EntriesCall_ByName>),
};

template <PrHtmlPerformanceMoment Moment>
constexpr PrJsMember timing(PrStringView name) {
    return jsAttribute(name, timingMoment<Moment>);
}

constexpr PrJsMember kTimingMembers[] = {
    timing<PrHtmlPerformanceMoment_NavigationStart>("navigationStart"),
    timing<PrHtmlPerformanceMoment_UnloadEventStart>("unloadEventStart"),
    timing<PrHtmlPerformanceMoment_UnloadEventEnd>("unloadEventEnd"),
    timing<PrHtmlPerformanceMoment_RedirectStart>("redirectStart"),
    timing<PrHtmlPerformanceMoment_RedirectEnd>("redirectEnd"),
    timing<PrHtmlPerformanceMoment_FetchStart>("fetchStart"),
    timing<PrHtmlPerformanceMoment_DomainLookupStart>("domainLookupStart"),
    timing<PrHtmlPerformanceMoment_DomainLookupEnd>("domainLookupEnd"),
    timing<PrHtmlPerformanceMoment_ConnectStart>("connectStart"),
    timing<PrHtmlPerformanceMoment_ConnectEnd>("connectEnd"),
    timing<PrHtmlPerformanceMoment_SecureConnectionStart>("secureConnectionStart"),
    timing<PrHtmlPerformanceMoment_RequestStart>("requestStart"),
    timing<PrHtmlPerformanceMoment_ResponseStart>("responseStart"),
    timing<PrHtmlPerformanceMoment_ResponseEnd>("responseEnd"),
    timing<PrHtmlPerformanceMoment_DomLoading>("domLoading"),
    timing<PrHtmlPerformanceMoment_DomInteractive>("domInteractive"),
    timing<PrHtmlPerformanceMoment_DomContentLoadedEventStart>("domContentLoadedEventStart"),
    timing<PrHtmlPerformanceMoment_DomContentLoadedEventEnd>("domContentLoadedEventEnd"),
    timing<PrHtmlPerformanceMoment_DomComplete>("domComplete"),
    timing<PrHtmlPerformanceMoment_LoadEventStart>("loadEventStart"),
    timing<PrHtmlPerformanceMoment_LoadEventEnd>("loadEventEnd"),
    jsOperation("toJSON", 0, timingToJson),
};

constexpr PrJsMember kLegacyNavigationMembers[] = {
    jsConstant("TYPE_NAVIGATE", PrHtmlNavigationType_Navigate),
    jsConstant("TYPE_RELOAD", PrHtmlNavigationType_Reload),
    jsConstant("TYPE_BACK_FORWARD", PrHtmlNavigationType_BackForward),
    jsConstant("TYPE_RESERVED", 255),
    jsAttribute("type", legacyNavigationType),
    jsAttribute("redirectCount", legacyRedirectCount),
    jsOperation("toJSON", 0, legacyNavigationToJson),
};

constexpr PrJsMember kWindowMembers[] = {
    jsAttribute("performance", windowPerformance, htmlJsReplaceable<"performance">),
};

template <size_t Count>
constexpr PrJsClassDesc classDesc(const PrJsHostClass* hostClass, const PrJsMember (&members)[Count],
        PrJsNativeFn PR_NULLABLE constructor = nullptr, uint32_t length = 0) {
    return {
        .name = hostClass->name,
        .parent = hostClass->parent != nullptr ? hostClass->parent->name : PrStringView{},
        .hostClass = hostClass,
        .constructor = constructor,
        .length = length,
        .members = members,
        .memberCount = uint32_t(Count),
    };
}

constexpr PrJsClassDesc kInterfaces[] = {
    classDesc(&kServerTimingClass, kServerTimingMembers),
    classDesc(&kEntryClass, kEntryMembers),
    classDesc(&kMarkClass, kDetailMembers, markConstruct, 1),
    classDesc(&kMeasureClass, kDetailMembers),
    classDesc(&kResourceClass, kResourceMembers),
    classDesc(&kNavigationTimingClass, kNavigationTimingMembers),
    classDesc(&kObserverClass, kObserverMembers, observerConstruct, 1),
    classDesc(&kEntryListClass, kEntryListMembers),
    classDesc(&kTimingClass, kTimingMembers),
    classDesc(&kLegacyNavigationClass, kLegacyNavigationMembers),
};

} // namespace

void htmlJsDefinePerformance(HtmlJsRealm* realm) {
    PrJsRealm* jsRealm = realm->realm;
    const PrJsClassDesc performance = {
        .name = "Performance",
        .parent = "EventTarget",
        .hostClass = &realm->engine->classes[HtmlJsClass_Performance],
        .members = kPerformanceMembers,
        .memberCount = countOf(kPerformanceMembers),
    };
    prJsRealmDefineClass(jsRealm, &performance, realm);
    const PrDomEventHandler handlers[] = {PrDomEventHandler_onresourcetimingbufferfull};
    prDomJsDefineEventHandlers(realm->dom, "Performance", handlers, countOf(handlers));
    for (const PrJsClassDesc& interface : kInterfaces)
        prJsRealmDefineClass(jsRealm, &interface, realm);
    jsExtendClass(jsRealm, "Window", kWindowMembers, realm);
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
