// The observers of CSS in lib/js (css_observers_js.h). An observer's wrapper holds a reference to it and keeps its
// callback as an internal value. The observer is the root of its wrapper, which lives while the observer observes an
// element, even if script cannot reach it. An entry's wrapper owns a copy of the entry, which holds a reference to its
// target.

#include "css/js/src/css_observers_js.h"

#include "pr/alloc.h"
#include "pr/count_of.h"
#include "pr/css_intersection_observer.h"
#include "pr/css_resize_observer.h"
#include "pr/dom_js.h"
#include "pr/float.h"
#include "pr/js_binding.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/webidl_js.h"
#include "pr/webidl_js_binding.h"

#include "css/js/src/css_js_lifetime.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace pr;

namespace {

// The internal values of the wrappers: an observer's callback, and an entry's [SameObject] rectangles and sizes.
constexpr uint32_t kInternalCallback = 0;
constexpr uint32_t kInternalContentRect = 0;    // ResizeObserverEntry.contentRect
constexpr uint32_t kInternalSizes = 1;          // its borderBoxSize, contentBoxSize and devicePixelContentBoxSize
constexpr uint32_t kInternalRects = 0;          // IntersectionObserverEntry's rootBounds, boundingClientRect and
                                                // intersectionRect

PrCssJs* bindingOf(void* PR_NULLABLE context) {
    return static_cast<PrCssJs*>(context);
}

bool typeError(PrJsCall* call, PrStringView message) {
    return prJsThrowError(prJsCallRealm(call), PrJsErrorKind_TypeError, message);
}

// An element argument. Throws a TypeError for anything else.
PrDomElement* PR_NULLABLE elementArgument(PrJsCall* call, uint32_t index) {
    PrDomNode* node = prDomJsNodeFromValue(prJsCallArg(call, index));
    PrDomElement* element = node != nullptr ? prDomElementQuery(prDomNodeAsEventTarget(node)) : nullptr;
    if (element == nullptr)
        typeError(call, "Expected an Element");
    return element;
}

PrJsValue elementValue(PrCssJs* binding, PrDomElement* element) {
    return prJsObjectValue(prDomJsWrap(binding->dom, prDomElementAsEventTarget(element)));
}

// The [SameObject] DOMRectReadOnly that `wrapper` keeps at `internal`, of its realm.
PrJsValue sameRect(PrJsObject* wrapper, uint32_t internal, PrDomRect rect) {
    return jsSameObject(wrapper, internal,
        [&](PrJsRealm* home) { return prJsObjectValue(prDomJsRectReadOnly(cssJsRealmBinding(home)->dom, rect)); });
}

// Calls an observer's callback with its entries and the observer, which is also the receiver. An exception that the
// callback throws is reported for the callback's realm (html/#report-an-exception), and the delivery goes on.
void callObserver(PrCssJs* binding, PrJsObject* observer, PrJsObject* entries) {
    PrJsValue args[] = {prJsObjectValue(entries), prJsObjectValue(observer)};
    PrJsValue callback = prJsWrapperInternal(observer, kInternalCallback);
    if (!prJsCall(binding->realm, callback, args[1], args, 2, nullptr))
        prDomJsReportCallbackException(binding->dom, callback);
}

// The callback argument of an observer's constructor, which must be called with new.
bool callbackArgument(PrJsCall* call, PrJsValue* out) {
    if (!prJsCallIsConstruct(call))
        return typeError(call, "an observer's constructor must be called with new");
    *out = prJsCallArg(call, 0);
    return prJsValueIsCallable(*out) || typeError(call, "The callback is not a function");
}

// ---------------------------------------------------------------------------------------------------------------------
// ResizeObserver, ResizeObserverEntry and ResizeObserverSize (resize-observer-1)

PrCssResizeObserver* resizeObserverOf(void* handle) {
    return static_cast<PrCssResizeObserver*>(handle);
}

bool resizeObserverHeld(const void* root, uint32_t wrappers, const PrJsHeap* heap) {
    (void)wrappers;
    (void)heap;
    return prCssResizeObserverIsObserving(static_cast<const PrCssResizeObserver*>(root));
}

constexpr PrJsOpaqueRootKind kResizeObserverRoot = {.heldFn = resizeObserverHeld};

constexpr PrJsHostClass kResizeObserverClass = {
    .name = "ResizeObserver",
    .retainFn = [](void* handle) { prCssResizeObserverRetain(resizeObserverOf(handle)); },
    .releaseFn = [](void* handle) { prCssResizeObserverRelease(resizeObserverOf(handle)); },
    .rootKind = &kResizeObserverRoot,
};

PrCssResizeObserverEntry* resizeEntryOf(void* handle) {
    return static_cast<PrCssResizeObserverEntry*>(handle);
}

constexpr PrJsHostClass kResizeEntryClass = {
    .name = "ResizeObserverEntry",
    .releaseFn = [](void* handle) {
        PrCssResizeObserverEntry* entry = resizeEntryOf(handle);
        prDomNodeRelease(prDomElementAsNode(entry->target));
        prMemoryFree(entry);
    },
};

constexpr PrJsHostClass kResizeSizeClass = {
    .name = "ResizeObserverSize",
    .releaseFn = [](void* handle) { prMemoryFree(handle); },
};

// Calls the observer's callback with the entries of its observations that changed
// (resize-observer-1/#broadcast-active-resize-observations).
void resizeObserverInvoke(void* PR_NULLABLE context, PrCssResizeObserver* observer,
        const PrCssResizeObserverEntry* entries, uint32_t count) {
    PrCssJs* binding = bindingOf(context);
    uint32_t scope = prJsScopeBegin(binding->heap);
    PrJsObject* array = prJsObjectCreateArray(binding->realm);
    for (uint32_t i = 0; i < count; ++i) {
        PrCssResizeObserverEntry* entry = alloc<PrCssResizeObserverEntry>();
        *entry = entries[i];
        prDomNodeRetain(prDomElementAsNode(entry->target));
        prJsArrayPush(array, prJsObjectValue(prJsWrap(binding->realm, &kResizeEntryClass, entry)));
    }
    callObserver(binding, prJsWrap(binding->realm, &kResizeObserverClass, observer), array);
    prJsScopeEnd(binding->heap, scope);
}

// resize-observer-1/#dom-resizeobserver-resizeobserver. The observer belongs to the global's document.
bool resizeObserverConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrJsValue callback = prJsUndefined();
    if (!callbackArgument(call, &callback))
        return false;
    PrDomDocument* document = prDomJsGlobalDocument(binding->dom);
    if (document == nullptr)
        return typeError(call, "The global has no document");
    PrCssResizeCallback hooks = {.invoke = resizeObserverInvoke, .context = binding};
    PrCssResizeObserver* observer = prCssResizeObserverCreate(document, &hooks);
    PrJsObject* wrapper = prJsWrap(binding->realm, &kResizeObserverClass, observer);
    prCssResizeObserverRelease(observer);
    prJsWrapperSetInternal(wrapper, kInternalCallback, callback);
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

PrCssResizeObserver* PR_NULLABLE thisResizeObserver(PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kResizeObserverClass);
    return handle != nullptr ? resizeObserverOf(handle) : nullptr;
}

// resize-observer-1/#enumdef-resizeobserverboxoptions, by PrCssResizeObserverBox.
constexpr PrStringView kResizeObserverBoxes[] = {"content-box", "border-box", "device-pixel-content-box"};

// resize-observer-1/#dom-resizeobserver-observe. ResizeObserverOptions has one member, box, which is content-box where
// it is not given.
bool resizeObserverObserve(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrCssResizeObserver* observer = thisResizeObserver(call);
    if (observer == nullptr)
        return false;
    PrDomElement* target = elementArgument(call, 0);
    if (target == nullptr)
        return false;
    PrCssResizeObserverBox box = PrCssResizeObserverBox_ContentBox;
    PrJsValue options = prJsCallArg(call, 1);
    if (!prJsValueIsUndefined(options) && !prJsValueIsNull(options)) {
        if (prJsValueObject(options) == nullptr)
            return typeError(call, "The options are not a dictionary");
        PrJsValue value = prJsUndefined();
        PrStringView text = {};
        if (!prJsValueProperty(realm, options, "box", &value))
            return false;
        if (!prJsValueIsUndefined(value)) {
            if (!prJsValueToString(realm, value, &text))
                return false;
            uint32_t index = 0;
            while (index < countOf(kResizeObserverBoxes) && kResizeObserverBoxes[index] != text)
                ++index;
            if (index == countOf(kResizeObserverBoxes))
                return typeError(call, "The box is not a ResizeObserverBoxOptions value");
            box = PrCssResizeObserverBox(index);
        }
    }
    prCssResizeObserverObserve(observer, target, box);
    return true;
}

bool resizeObserverUnobserve(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssResizeObserver* observer = thisResizeObserver(call);
    if (observer == nullptr)
        return false;
    PrDomElement* target = elementArgument(call, 0);
    if (target == nullptr)
        return false;
    prCssResizeObserverUnobserve(observer, target);
    return true;
}

bool resizeObserverDisconnect(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssResizeObserver* observer = thisResizeObserver(call);
    if (observer == nullptr)
        return false;
    prCssResizeObserverDisconnect(observer);
    return true;
}

PrCssResizeObserverEntry* PR_NULLABLE thisResizeEntry(PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kResizeEntryClass);
    return handle != nullptr ? resizeEntryOf(handle) : nullptr;
}

bool resizeEntryTarget(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssResizeObserverEntry* entry = thisResizeEntry(call);
    return entry != nullptr && prJsCallReturn(call, elementValue(bindingOf(context), entry->target));
}

bool resizeEntryContentRect(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssResizeObserverEntry* entry = thisResizeEntry(call);
    if (entry == nullptr)
        return false;
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    return prJsCallReturn(call, sameRect(wrapper, kInternalContentRect, entry->contentRect));
}

// borderBoxSize, contentBoxSize and devicePixelContentBoxSize, by `Field`: a [SameObject] FrozenArray of one size, as a
// box of this level has one fragment.
template <PrCssResizeObserverSize PrCssResizeObserverEntry::* Field, uint32_t Index>
bool resizeEntrySizes(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssResizeObserverEntry* entry = thisResizeEntry(call);
    if (entry == nullptr)
        return false;
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    PrJsValue value = jsSameObject(wrapper, kInternalSizes + Index, [&](PrJsRealm* home) {
        PrCssResizeObserverSize* size = alloc<PrCssResizeObserverSize>();
        *size = entry->*Field;
        PrJsObject* array = prJsObjectCreateArray(home);
        prJsArrayPush(array, prJsObjectValue(prJsWrap(home, &kResizeSizeClass, size)));
        prJsObjectFreeze(home, array);
        return prJsObjectValue(array);
    });
    return prJsCallReturn(call, value);
}

// inlineSize and blockSize, by `Field`.
template <double PrCssResizeObserverSize::* Field>
bool resizeSizeGet(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    void* handle = prJsCallThisHandle(call, &kResizeSizeClass);
    return handle != nullptr && prJsCallReturn(call, prJsNumber(static_cast<PrCssResizeObserverSize*>(handle)->*Field));
}

// ---------------------------------------------------------------------------------------------------------------------
// IntersectionObserver and IntersectionObserverEntry (intersection-observer)

PrCssIntersectionObserver* intersectionObserverOf(void* handle) {
    return static_cast<PrCssIntersectionObserver*>(handle);
}

bool intersectionObserverHeld(const void* root, uint32_t wrappers, const PrJsHeap* heap) {
    (void)wrappers;
    (void)heap;
    return prCssIntersectionObserverIsObserving(static_cast<const PrCssIntersectionObserver*>(root));
}

constexpr PrJsOpaqueRootKind kIntersectionObserverRoot = {.heldFn = intersectionObserverHeld};

constexpr PrJsHostClass kIntersectionObserverClass = {
    .name = "IntersectionObserver",
    .retainFn = [](void* handle) { prCssIntersectionObserverRetain(intersectionObserverOf(handle)); },
    .releaseFn = [](void* handle) { prCssIntersectionObserverRelease(intersectionObserverOf(handle)); },
    .rootKind = &kIntersectionObserverRoot,
};

PrCssIntersectionObserverEntry* intersectionEntryOf(void* handle) {
    return static_cast<PrCssIntersectionObserverEntry*>(handle);
}

constexpr PrJsHostClass kIntersectionEntryClass = {
    .name = "IntersectionObserverEntry",
    .releaseFn = [](void* handle) {
        PrCssIntersectionObserverEntry* entry = intersectionEntryOf(handle);
        prDomNodeRelease(prDomElementAsNode(entry->target));
        prMemoryFree(entry);
    },
};

// Takes the observer's queued entries, as an array of IntersectionObserverEntry objects. Each object owns its entry,
// and the reference to the target that the entry holds.
PrJsObject* takeIntersectionRecords(PrCssJs* binding, PrCssIntersectionObserver* observer) {
    PrJsObject* array = prJsObjectCreateArray(binding->realm);
    PrCssIntersectionObserverEntry taken = {};
    while (prCssIntersectionObserverTakeRecords(observer, &taken, 1) != 0) {
        PrCssIntersectionObserverEntry* entry = alloc<PrCssIntersectionObserverEntry>();
        *entry = taken;
        prJsArrayPush(array, prJsObjectValue(prJsWrap(binding->realm, &kIntersectionEntryClass, entry)));
    }
    return array;
}

// Calls the observer's callback with its queued entries (intersection-observer/#notify-intersection-observers-algo).
void intersectionObserverInvoke(void* PR_NULLABLE context, PrCssIntersectionObserver* observer) {
    PrCssJs* binding = bindingOf(context);
    uint32_t scope = prJsScopeBegin(binding->heap);
    PrJsObject* wrapper = prJsWrap(binding->realm, &kIntersectionObserverClass, observer);
    callObserver(binding, wrapper, takeIntersectionRecords(binding, observer));
    prJsScopeEnd(binding->heap, scope);
}

// A threshold, a restricted double (webidl/#js-double). Throws a TypeError for a value that is not finite.
bool readThreshold(PrJsRealm* realm, PrJsValue value, RawArray<double>* out) {
    double number = 0;
    if (!prJsValueToNumber(realm, value, &number))
        return false;
    if (!prF64IsFinite(number))
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "The threshold is not a finite number");
    out->push(number);
    return true;
}

// The thresholds that a sequence reads, with the realm that converts them.
struct Thresholds {
    PrJsRealm* realm;
    RawArray<double> values;
};

// The members of an IntersectionObserverInit (intersection-observer/#dictdef-intersectionobserverinit), in
// lexicographic order. The init's strings stay valid for the call, and its thresholds while `thresholds` lives.
bool readIntersectionInit(PrJsRealm* realm, PrJsValue dictionary, PrCssIntersectionObserverInit* init,
        Thresholds* thresholds) {
    if (prJsValueIsUndefined(dictionary) || prJsValueIsNull(dictionary))
        return true;
    if (prJsValueObject(dictionary) == nullptr)
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "The options are not a dictionary");
    PrJsValue delay = prJsUndefined();
    PrJsValue root = prJsUndefined();
    PrJsValue rootMargin = prJsUndefined();
    PrJsValue scrollMargin = prJsUndefined();
    PrJsValue threshold = prJsUndefined();
    PrJsValue trackVisibility = prJsUndefined();
    double number = 0;
    if (!prJsValueProperty(realm, dictionary, "delay", &delay) ||
            (!prJsValueIsUndefined(delay) && !webIdlJsToInteger(realm, delay, 32, true, &number)))
        return false;
    init->delay = int32_t(number);
    // root: (Element or Document)?, where undefined and null are no root.
    if (!prJsValueProperty(realm, dictionary, "root", &root))
        return false;
    if (!prJsValueIsUndefined(root) && !prJsValueIsNull(root)) {
        PrDomNode* node = prDomJsNodeFromValue(root);
        PrDomEventTarget* target = node != nullptr ? prDomNodeAsEventTarget(node) : nullptr;
        if (prDomElementQuery(target) == nullptr && prDomDocumentQuery(target) == nullptr)
            return prJsThrowError(realm, PrJsErrorKind_TypeError, "The root is not an Element or a Document");
        init->root = node;
    }
    if (!prJsValueProperty(realm, dictionary, "rootMargin", &rootMargin) ||
            (!prJsValueIsUndefined(rootMargin) && !prJsValueToString(realm, rootMargin, &init->rootMargin)) ||
            !prJsValueProperty(realm, dictionary, "scrollMargin", &scrollMargin) ||
            (!prJsValueIsUndefined(scrollMargin) && !prJsValueToString(realm, scrollMargin, &init->scrollMargin)) ||
            !prJsValueProperty(realm, dictionary, "threshold", &threshold))
        return false;
    // threshold: (double or sequence<double>).
    auto each = [](void* PR_NULLABLE data, PrJsValue value) {
        Thresholds* at = static_cast<Thresholds*>(data);
        return readThreshold(at->realm, value, &at->values);
    };
    bool sequence = false;
    if (!webIdlJsUnionSequence(realm, threshold, each, thresholds, &sequence))
        return false;
    if (!sequence && !prJsValueIsUndefined(threshold) && !readThreshold(realm, threshold, &thresholds->values))
        return false;
    if (thresholds->values.count != 0) {
        init->thresholds = thresholds->values.data;
        init->thresholdCount = thresholds->values.count;
    }
    if (!prJsValueProperty(realm, dictionary, "trackVisibility", &trackVisibility))
        return false;
    init->trackVisibility = prJsValueToBoolean(trackVisibility);
    return true;
}

// intersection-observer/#dom-intersectionobserver-intersectionobserver. The observer belongs to the global's document.
bool intersectionObserverConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsValue callback = prJsUndefined();
    if (!callbackArgument(call, &callback))
        return false;
    PrCssIntersectionObserverInit init = prCssIntersectionObserverInitDefault();
    Thresholds thresholds = {.realm = realm, .values = {}};
    bool ok = readIntersectionInit(realm, prJsCallArg(call, 1), &init, &thresholds);
    PrDomDocument* document = prDomJsGlobalDocument(binding->dom);
    if (ok && document == nullptr)
        ok = typeError(call, "The global has no document");
    PrCssIntersectionObserver* observer = nullptr;
    if (ok) {
        PrCssIntersectionCallback hooks = {.invoke = intersectionObserverInvoke, .context = binding};
        PrStatus status = prCssIntersectionObserverCreate(document, &init, &hooks, &observer);
        if (status == PrStatus_Syntax)
            ok = prWebIdlJsThrow(realm, "SyntaxError", "");
        else if (status != PrStatus_Ok)
            ok = prJsThrowError(realm, PrJsErrorKind_RangeError, "A threshold is outside the range from 0 to 1");
    }
    thresholds.values.reset();
    if (!ok)
        return false;
    PrJsObject* wrapper = prJsWrap(binding->realm, &kIntersectionObserverClass, observer);
    prCssIntersectionObserverRelease(observer);
    prJsWrapperSetInternal(wrapper, kInternalCallback, callback);
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

PrCssIntersectionObserver* PR_NULLABLE thisIntersectionObserver(PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kIntersectionObserverClass);
    return handle != nullptr ? intersectionObserverOf(handle) : nullptr;
}

// observe and unobserve, by `Observe`.
template <bool Observe>
bool intersectionObserverTarget(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssIntersectionObserver* observer = thisIntersectionObserver(call);
    if (observer == nullptr)
        return false;
    PrDomElement* target = elementArgument(call, 0);
    if (target == nullptr)
        return false;
    if (Observe)
        prCssIntersectionObserverObserve(observer, target);
    else
        prCssIntersectionObserverUnobserve(observer, target);
    return true;
}

bool intersectionObserverDisconnect(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssIntersectionObserver* observer = thisIntersectionObserver(call);
    if (observer == nullptr)
        return false;
    prCssIntersectionObserverDisconnect(observer);
    return true;
}

bool intersectionObserverTakeRecords(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssIntersectionObserver* observer = thisIntersectionObserver(call);
    return observer != nullptr &&
        prJsCallReturn(call, prJsObjectValue(takeIntersectionRecords(bindingOf(context), observer)));
}

bool intersectionObserverRoot(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssIntersectionObserver* observer = thisIntersectionObserver(call);
    if (observer == nullptr)
        return false;
    PrDomNode* root = prCssIntersectionObserverRoot(observer);
    if (root == nullptr)
        return prJsCallReturn(call, prJsNull());
    return prJsCallReturn(call, prJsObjectValue(prDomJsWrap(bindingOf(context)->dom, prDomNodeAsEventTarget(root))));
}

// rootMargin and scrollMargin, by `Margin`.
template <PrRawString (*Margin)(const PrCssIntersectionObserver*)>
bool intersectionObserverMargin(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssIntersectionObserver* observer = thisIntersectionObserver(call);
    if (observer == nullptr)
        return false;
    PrRawString text = Margin(observer);
    PrJsValue value = prJsString(prJsRealmHeap(prJsCallRealm(call)), prRawStringView(&text));
    prRawStringReset(&text);
    return prJsCallReturn(call, value);
}

// The FrozenArray of the thresholds, which never change, as the same object each time.
bool intersectionObserverThresholds(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssIntersectionObserver* observer = thisIntersectionObserver(call);
    if (observer == nullptr)
        return false;
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    constexpr uint32_t kInternalThresholds = kInternalCallback + 1;
    PrJsValue value = jsSameObject(wrapper, kInternalThresholds, [&](PrJsRealm* home) {
        uint32_t count = 0;
        const double* thresholds = prCssIntersectionObserverThresholds(observer, &count);
        PrJsObject* array = prJsObjectCreateArray(home);
        for (uint32_t i = 0; i < count; ++i)
            prJsArrayPush(array, prJsNumber(thresholds[i]));
        prJsObjectFreeze(home, array);
        return prJsObjectValue(array);
    });
    return prJsCallReturn(call, value);
}

bool intersectionObserverDelay(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssIntersectionObserver* observer = thisIntersectionObserver(call);
    return observer != nullptr && prJsCallReturn(call, prJsNumber(prCssIntersectionObserverDelay(observer)));
}

bool intersectionObserverTrackVisibility(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssIntersectionObserver* observer = thisIntersectionObserver(call);
    return observer != nullptr && prJsCallReturn(call, prJsBool(prCssIntersectionObserverTrackVisibility(observer)));
}

PrCssIntersectionObserverEntry* PR_NULLABLE thisIntersectionEntry(PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kIntersectionEntryClass);
    return handle != nullptr ? intersectionEntryOf(handle) : nullptr;
}

// The entry's numbers and booleans, by `Field`.
template <typename T, T PrCssIntersectionObserverEntry::* Field>
bool intersectionEntryNumber(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssIntersectionObserverEntry* entry = thisIntersectionEntry(call);
    return entry != nullptr && prJsCallReturn(call, prJsNumber(double(entry->*Field)));
}

template <bool PrCssIntersectionObserverEntry::* Field>
bool intersectionEntryFlag(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssIntersectionObserverEntry* entry = thisIntersectionEntry(call);
    return entry != nullptr && prJsCallReturn(call, prJsBool(entry->*Field));
}

// The entry's rectangles, by `Field`, each the same object each time it is read, at `Index` of the entry's internal
// values.
template <PrDomRect PrCssIntersectionObserverEntry::* Field, uint32_t Index>
bool intersectionEntryRect(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssIntersectionObserverEntry* entry = thisIntersectionEntry(call);
    if (entry == nullptr)
        return false;
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    return prJsCallReturn(call, sameRect(wrapper, kInternalRects + Index, entry->*Field));
}

bool intersectionEntryTarget(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssIntersectionObserverEntry* entry = thisIntersectionEntry(call);
    return entry != nullptr && prJsCallReturn(call, elementValue(bindingOf(context), entry->target));
}

// ---------------------------------------------------------------------------------------------------------------------
// Classes

constexpr PrJsMember kResizeObserverMembers[] = {
    jsOperation("observe", 1, resizeObserverObserve),
    jsOperation("unobserve", 1, resizeObserverUnobserve),
    jsOperation("disconnect", 0, resizeObserverDisconnect),
};

constexpr PrJsMember kResizeEntryMembers[] = {
    jsAttribute("target", resizeEntryTarget),
    jsAttribute("contentRect", resizeEntryContentRect),
    jsAttribute("borderBoxSize", resizeEntrySizes<&PrCssResizeObserverEntry::borderBoxSize, 0>),
    jsAttribute("contentBoxSize", resizeEntrySizes<&PrCssResizeObserverEntry::contentBoxSize, 1>),
    jsAttribute("devicePixelContentBoxSize", resizeEntrySizes<&PrCssResizeObserverEntry::devicePixelContentBoxSize, 2>),
};

constexpr PrJsMember kResizeSizeMembers[] = {
    jsAttribute("inlineSize", resizeSizeGet<&PrCssResizeObserverSize::inlineSize>),
    jsAttribute("blockSize", resizeSizeGet<&PrCssResizeObserverSize::blockSize>),
};

constexpr PrJsMember kIntersectionObserverMembers[] = {
    jsAttribute("root", intersectionObserverRoot),
    jsAttribute("rootMargin", intersectionObserverMargin<prCssIntersectionObserverRootMargin>),
    jsAttribute("scrollMargin", intersectionObserverMargin<prCssIntersectionObserverScrollMargin>),
    jsAttribute("thresholds", intersectionObserverThresholds),
    jsAttribute("delay", intersectionObserverDelay),
    jsAttribute("trackVisibility", intersectionObserverTrackVisibility),
    jsOperation("observe", 1, intersectionObserverTarget<true>),
    jsOperation("unobserve", 1, intersectionObserverTarget<false>),
    jsOperation("disconnect", 0, intersectionObserverDisconnect),
    jsOperation("takeRecords", 0, intersectionObserverTakeRecords),
};

constexpr PrJsMember kIntersectionEntryMembers[] = {
    jsAttribute("time", intersectionEntryNumber<double, &PrCssIntersectionObserverEntry::time>),
    jsAttribute("rootBounds", intersectionEntryRect<&PrCssIntersectionObserverEntry::rootBounds, 0>),
    jsAttribute("boundingClientRect", intersectionEntryRect<&PrCssIntersectionObserverEntry::boundingClientRect, 1>),
    jsAttribute("intersectionRect", intersectionEntryRect<&PrCssIntersectionObserverEntry::intersectionRect, 2>),
    jsAttribute("isIntersecting", intersectionEntryFlag<&PrCssIntersectionObserverEntry::isIntersecting>),
    jsAttribute("isVisible", intersectionEntryFlag<&PrCssIntersectionObserverEntry::isVisible>),
    jsAttribute("intersectionRatio",
        intersectionEntryNumber<double, &PrCssIntersectionObserverEntry::intersectionRatio>),
    jsAttribute("target", intersectionEntryTarget),
};

template <size_t Count>
constexpr PrJsClassDesc classDesc(const PrJsHostClass* hostClass, PrJsNativeFn PR_NULLABLE constructor,
        const PrJsMember (&members)[Count]) {
    return {
        .name = hostClass->name,
        .hostClass = hostClass,
        .constructor = constructor,
        .length = constructor != nullptr ? 1u : 0u,
        .members = members,
        .memberCount = uint32_t(Count),
    };
}

constexpr PrJsClassDesc kInterfaces[] = {
    classDesc(&kResizeObserverClass, resizeObserverConstruct, kResizeObserverMembers),
    classDesc(&kResizeEntryClass, nullptr, kResizeEntryMembers),
    classDesc(&kResizeSizeClass, nullptr, kResizeSizeMembers),
    classDesc(&kIntersectionObserverClass, intersectionObserverConstruct, kIntersectionObserverMembers),
    classDesc(&kIntersectionEntryClass, nullptr, kIntersectionEntryMembers),
};

} // namespace

void cssJsDefineObservers(PrCssJs* binding) {
    for (const PrJsClassDesc& interface : kInterfaces)
        prJsRealmDefineClass(binding->realm, &interface, binding);
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
