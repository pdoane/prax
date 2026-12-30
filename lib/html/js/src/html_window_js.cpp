// The window's members in lib/js that are objects of their own (html_window_js.h). Location, History, Navigator,
// Screen, Crypto, UserActivation and PreferenceManager are views of a window: each is a handle of its own that holds a
// reference to the window, lives by the window's root, and is the same object each time ([SameObject]), as the window's
// wrapper, or the Navigator's, keeps it. A Storage is a view of the window's storage of its kind. ScreenOrientation and
// the preferences are event targets that the window owns, which the DOM's binding wraps.

#include "html/js/src/html_window_js.h"

#include "pr/alloc.h"
#include "pr/count_of.h"
#include "pr/dom_js_binding.h"
#include "pr/fetch_js.h"
#include "pr/html_history.h"
#include "pr/html_storage.h"
#include "pr/js_binding.h"
#include "pr/js_serialize.h"
#include "pr/random.h"
#include "pr/raw_string.h"
#include "pr/string_ops.h"
#include "pr/thread.h"
#include "pr/webidl_js.h"
#include "pr/webidl_js_binding.h"

#include "html/js/src/html_cross_origin_js.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace pr;

namespace {

// The internal values of a History's wrapper: the state that it deserialized, and the generation of the window's state
// that it holds (prHtmlHistoryState).
constexpr uint32_t kInternalHistoryState = 0;
constexpr uint32_t kInternalHistoryGeneration = 1;

// The internal values of a Navigator's wrapper: its [SameObject] members, and its languages, with the text of the
// user's languages that they hold (prHtmlNavigatorLanguages).
constexpr uint32_t kInternalUserActivation = 0;
constexpr uint32_t kInternalPreferences = 1;
constexpr uint32_t kInternalLanguages = 2;
constexpr uint32_t kInternalLanguagesText = 3;
constexpr uint32_t kInternalPlugins = 4;
constexpr uint32_t kInternalMimeTypes = 5;

// The internal value of a PopStateEvent's wrapper: its state.
constexpr uint32_t kInternalPopState = kPrDomJsInternalCount;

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

// A promise of the realm that is already settled with `value`.
PrJsValue settledPromise(PrJsRealm* realm, PrJsValue value, bool rejected) {
    PrJsObject* promise = prJsObjectCreatePromise(realm);
    if (rejected)
        prJsPromiseReject(realm, promise, value);
    else
        prJsPromiseResolve(realm, promise, value);
    return prJsObjectValue(promise);
}

// The window whose wrapper is the call's `this`, the realm's global for undefined. The wrapper of a window, its own
// realm's global, which keeps the window's views, whether script reaches it through its WindowProxy or as the global.
PrJsObject* windowWrapper(HtmlJsRealm* realm, PrHtmlWindow* window) {
    return prDomJsWrap(realm->dom, prHtmlWindowAsEventTarget(window));
}

// ---------------------------------------------------------------------------------------------------------------------
// The views of a window

struct WindowView {
    PrHtmlWindow* window;
};

WindowView* viewOf(void* handle) {
    return static_cast<WindowView*>(handle);
}

void viewRelease(void* handle) {
    prDomEventTargetRelease(prHtmlWindowAsEventTarget(viewOf(handle)->window));
    prMemoryFree(handle);
}

// A view lives by its window's root.
PrJsOpaqueRoot viewRoot(void* handle) {
    return prDomJsTargetRoot(prHtmlWindowAsEventTarget(viewOf(handle)->window));
}

constexpr PrJsHostClass viewClass(PrStringView name) {
    return {.name = name, .releaseFn = viewRelease, .rootFn = viewRoot};
}

// A Location is an exotic object (html/#the-location-interface), whose prototype is immutable and which stays
// extensible.
constexpr PrJsHostClass kLocationClass = {
    .name = "Location",
    .releaseFn = viewRelease,
    .rootFn = viewRoot,
    .flags = PrJsHostClassFlag_ImmutablePrototype | PrJsHostClassFlag_KeepsExtensible,
};
constexpr PrJsHostClass kHistoryClass = viewClass("History");
constexpr PrJsHostClass kNavigatorClass = viewClass("Navigator");
constexpr PrJsHostClass kUserActivationClass = viewClass("UserActivation");
constexpr PrJsHostClass kPreferenceManagerClass = viewClass("PreferenceManager");
constexpr PrJsHostClass kScreenClass = viewClass("Screen");
constexpr PrJsHostClass kBarPropClass = viewClass("BarProp");
constexpr PrJsHostClass kCryptoClass = viewClass("Crypto");

// The view of `hostClass` that `owner`'s wrapper keeps at `internal`, which this makes at its first use, of the owner's
// realm (jsSameObject).
PrJsValue sameView(PrJsObject* owner, uint32_t internal, const PrJsHostClass* hostClass, PrHtmlWindow* window) {
    return jsSameObject(owner, internal, [&](PrJsRealm* home) {
        WindowView* view = allocZeroed<WindowView>();
        view->window = window;
        prDomEventTargetRetain(prHtmlWindowAsEventTarget(window));
        return prJsObjectValue(prJsWrap(home, hostClass, view));
    });
}

PrHtmlWindow* PR_NULLABLE thisViewWindow(PrJsCall* call, const PrJsHostClass* hostClass) {
    void* handle = prJsCallThisHandle(call, hostClass);
    return handle != nullptr ? viewOf(handle)->window : nullptr;
}

// A window's attribute that is a view of it, by `Class`, which the window's wrapper keeps at `Internal`.
template <const PrJsHostClass* Class, uint32_t Internal>
bool windowView(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlWindow* window = htmlJsThisWindow(realm, call);
    return window != nullptr && prJsCallReturn(call, sameView(windowWrapper(realm, window), Internal, Class, window));
}

// ---------------------------------------------------------------------------------------------------------------------
// Location (html/#the-location-interface)

// Navigates `window` by setting the component of its URL to the string `input`, as `handling` says.
bool navigate(HtmlJsRealm* realm, PrJsCall* call, PrHtmlWindow* window, PrUrlComponent component, PrJsValue input,
        PrHtmlHistoryHandling handling) {
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrHtmlWindow* source = htmlJsIncumbentWindow(realm->engine, call);
    PrStringView value = {};
    if (!webIdlJsToUsvString(jsRealm, input, &value))
        return false;
    if (source == nullptr)
        return typeError(jsRealm, "A location is set from a window's script");
    return htmlJsLocationStatus(jsRealm, prHtmlWindowSetLocation(window, source, component, value, handling));
}

// The window of the Location that the call's `this` is, or null after throwing. Each member of Location but the href
// setter and replace first throws a SecurityError if the window is not same origin-domain with the entry realm's
// (html/#location): an object that script got while the two were alike stays the other origin's to use.
PrHtmlWindow* PR_NULLABLE thisLocation(PrJsCall* call, bool checked) {
    PrHtmlWindow* window = thisViewWindow(call, &kLocationClass);
    if (window == nullptr || !checked)
        return window;
    HtmlJsRealm* entry = htmlJsRealmOf(prJsCallEntryRealm(call));
    PrHtmlWindow* entryWindow = entry != nullptr ? htmlJsRealmWindow(entry) : nullptr;
    if (entryWindow != nullptr && !prHtmlWindowIsSameOriginDomain(entryWindow, window)) {
        prWebIdlJsThrow(prJsCallRealm(call), "SecurityError", "The location is of another origin");
        return nullptr;
    }
    return window;
}

template <PrUrlComponent Component>
bool locationGet(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlWindow* window = thisLocation(call, true);
    return window != nullptr &&
        prJsCallReturn(call, takeText(prJsCallRealm(call), prHtmlWindowLocation(window, Component)));
}

template <PrUrlComponent Component>
bool locationSet(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlWindow* window = thisLocation(call, Component != PrUrlComponent_Href);
    return window != nullptr &&
        navigate(realmOf(context), call, window, Component, prJsCallArg(call, 0), PrHtmlHistoryHandling_Push);
}

// assign and replace, by `Handling`, which navigate as setting href does.
template <PrHtmlHistoryHandling Handling>
bool locationAssign(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlWindow* window = thisLocation(call, Handling != PrHtmlHistoryHandling_Replace);
    return window != nullptr && navigate(realmOf(context), call, window, PrUrlComponent_Href, prJsCallArg(call, 0), Handling);
}

// reload (html/#dom-location-reload), which loads the document again, as a traversal by 0 does.
bool locationReload(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlWindow* window = thisLocation(call, true);
    if (window == nullptr)
        return false;
    prHtmlHistoryGo(window, 0);
    return true;
}

// The window's location, and setting it, which [PutForwards=href] sets its href. Script of another origin, which may
// get it, gets its cross-origin object.
bool windowLocation(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlWindow* window = htmlJsThisWindow(realm, call);
    if (window != nullptr && htmlJsWindowIsCrossOrigin(realm, window))
        return prJsCallReturn(call, htmlJsCrossOriginLocation(realm, window));
    return windowView<&kLocationClass, kHtmlJsWindowLocation>(context, call);
}

// html/#dom-document-location: the Location of the window whose document this is, or null for a document with no
// browsing context.
bool documentLocation(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    void* handle = prJsCallThisHandle(call, &kDomJsDocumentClass);
    if (handle == nullptr)
        return false;
    PrDomDocument* document = prDomDocumentQuery(static_cast<PrDomEventTarget*>(handle));
    PrHtmlWindow* window = document != nullptr ? prHtmlDocumentDefaultView(document) : nullptr;
    if (window == nullptr)
        return prJsCallReturn(call, prJsNull());
    PrJsObject* owner = prDomJsWrap(realm->dom, prHtmlWindowAsEventTarget(window));
    return prJsCallReturn(call, sameView(owner, kHtmlJsWindowLocation, &kLocationClass, window));
}

// ---------------------------------------------------------------------------------------------------------------------
// History (html/#the-history-interface)

// Throws the SecurityError of a member whose window's document is not fully active, or of a URL that the document
// cannot have.
bool historyStatus(PrJsRealm* realm, PrStatus status) {
    return status == PrStatus_Ok || prWebIdlJsThrow(realm, "SecurityError", "The document is not fully active");
}

// html/#dom-history-state: the window's history state, which a History deserializes once for each time it is set, so
// that each read gives the same value until then.
bool historyStateOf(PrJsRealm* realm, PrJsObject* history, PrHtmlWindow* window, PrJsValue* out) {
    PrStringView bytes = {};
    uint32_t generation = 0;
    if (prHtmlHistoryState(window, &bytes, &generation) != PrStatus_Ok)
        return historyStatus(realm, PrStatus_NotAllowed);
    PrJsValue held = prJsWrapperInternal(history, kInternalHistoryGeneration);
    if (prJsValueIsNumber(held) && prJsValueNumber(held) == generation) {
        *out = prJsWrapperInternal(history, kInternalHistoryState);
        return true;
    }
    PrJsValue state = prJsNull();
    if (bytes.data != nullptr && !prJsDeserialize(realm, bytes, nullptr, 0, &state))
        return false;
    prJsWrapperSetInternal(history, kInternalHistoryState, state);
    prJsWrapperSetInternal(history, kInternalHistoryGeneration, prJsNumber(generation));
    *out = state;
    return true;
}

bool historyLength(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlWindow* window = thisViewWindow(call, &kHistoryClass);
    uint32_t length = 0;
    if (window == nullptr)
        return false;
    PrStatus status = prHtmlHistoryLength(window, &length);
    return historyStatus(prJsCallRealm(call), status) && prJsCallReturn(call, prJsNumber(length));
}

bool historyState(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlWindow* window = thisViewWindow(call, &kHistoryClass);
    PrJsValue state = prJsNull();
    return window != nullptr && historyStateOf(prJsCallRealm(call), prJsCallThisWrapper(call), window, &state) &&
        prJsCallReturn(call, state);
}

bool historyScrollRestoration(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlWindow* window = thisViewWindow(call, &kHistoryClass);
    PrHtmlScrollRestoration mode = PrHtmlScrollRestoration_Auto;
    if (window == nullptr || !historyStatus(prJsCallRealm(call), prHtmlHistoryScrollRestoration(window, &mode)))
        return false;
    return prJsCallReturn(call, text(prJsCallRealm(call), mode == PrHtmlScrollRestoration_Manual ? "manual" : "auto"));
}

// A value that is not one of ScrollRestoration's is ignored (webidl/#es-attributes).
bool historySetScrollRestoration(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrHtmlWindow* window = thisViewWindow(call, &kHistoryClass);
    PrStringView value = {};
    if (window == nullptr || !prJsValueToString(realm, prJsCallArg(call, 0), &value))
        return false;
    if (value != "auto" && value != "manual")
        return true;
    PrHtmlScrollRestoration mode = value == "manual" ? PrHtmlScrollRestoration_Manual : PrHtmlScrollRestoration_Auto;
    return historyStatus(realm, prHtmlHistorySetScrollRestoration(window, mode));
}

// go(delta), whose delta is a long, back() and forward(), by `Delta`: 0 for go.
template <int32_t Delta>
bool historyGo(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrHtmlWindow* window = thisViewWindow(call, &kHistoryClass);
    int32_t delta = Delta;
    if (window == nullptr || (Delta == 0 && !prJsValueIsUndefined(prJsCallArg(call, 0)) &&
            !prJsValueToInt32(realm, prJsCallArg(call, 0), &delta)))
        return false;
    return historyStatus(realm, prHtmlHistoryGo(window, delta));
}

// pushState(data, unused, url) and replaceState(data, unused, url), by `Handling`.
template <PrHtmlHistoryHandling Handling>
bool historyPushState(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrHtmlWindow* window = thisViewWindow(call, &kHistoryClass);
    PrStringView unused = {};
    PrStringView url = {};
    PrJsValue urlArg = prJsCallArg(call, 2);
    if (window == nullptr || !prJsValueToString(realm, prJsCallArg(call, 1), &unused) ||
            (!prJsValueIsUndefined(urlArg) && !prJsValueIsNull(urlArg) && !webIdlJsToUsvString(realm, urlArg, &url)))
        return false;
    PrJsValue data = prJsCallArg(call, 0);
    PrRawString state = prRawStringNull();
    if (!prJsValueIsNull(data) && !htmlJsSerialize(realm, data, nullptr, 0, &state))
        return false;
    PrStatus status = prHtmlHistoryPushState(window, prRawStringView(&state), url, Handling);
    prRawStringReset(&state);
    return historyStatus(realm, status);
}

// ---------------------------------------------------------------------------------------------------------------------
// PopStateEvent (html/#popstateevent) and HashChangeEvent (html/#hashchangeevent)

bool eventConstructed(PrJsRealm* realm, PrJsCall* call, PrStringView* type) {
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "an event's constructor must be called with new");
    return prJsValueToString(realm, prJsCallArg(call, 0), type);
}

// PopStateEventInit, after EventInit: hasUAVisualTransition and state.
bool popStateConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrStringView type = {};
    PrDomEventInit init = prDomEventInitDefault();
    PrJsValue dictionary = prJsCallArg(call, 1);
    PrJsValue transition = prJsUndefined();
    PrJsValue state = prJsUndefined();
    if (!eventConstructed(jsRealm, call, &type) || !prDomJsEventInitRead(jsRealm, dictionary, &init))
        return false;
    if (prJsValueObject(dictionary) != nullptr &&
            (!prJsValueProperty(jsRealm, dictionary, "hasUAVisualTransition", &transition) ||
                !prJsValueProperty(jsRealm, dictionary, "state", &state)))
        return false;
    PrHtmlPopStateEvent* event = prHtmlPopStateEventCreate(type, &init, prJsValueToBoolean(transition));
    PrJsObject* wrapper = prJsWrap(jsRealm, &realm->engine->classes[HtmlJsClass_PopStateEvent],
        prHtmlPopStateEventAsEvent(event));
    prDomEventRelease(prHtmlPopStateEventAsEvent(event));
    prJsWrapperSetInternal(wrapper, kInternalPopState, prJsValueIsUndefined(state) ? prJsNull() : state);
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

PrHtmlPopStateEvent* PR_NULLABLE thisPopState(HtmlJsRealm* realm, PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &realm->engine->classes[HtmlJsClass_PopStateEvent]);
    return handle != nullptr ? prHtmlPopStateEventQuery(static_cast<PrDomEvent*>(handle)) : nullptr;
}

// state: the value that the event was created with, or, for a popstate that the engine fired, the history state of the
// window of the event's realm when it is first read.
bool popStateState(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlPopStateEvent* event = thisPopState(realmOf(context), call);
    if (event == nullptr)
        return false;
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    PrJsRealm* jsRealm = prJsWrapperRealm(wrapper);
    HtmlJsRealm* realm = htmlJsRealmOf(jsRealm);
    PR_ASSERT(realm != nullptr);
    PrJsValue state = prJsWrapperInternal(wrapper, kInternalPopState);
    if (!prJsValueIsUndefined(state) || !prHtmlPopStateEventCarriesHistoryState(event))
        return prJsCallReturn(call, prJsValueIsUndefined(state) ? prJsNull() : state);
    PrHtmlWindow* window = htmlJsRealmWindow(realm);
    state = prJsNull();
    if (window != nullptr) {
        PrJsValue history = sameView(prJsRealmGlobal(jsRealm), kHtmlJsWindowHistory, &kHistoryClass, window);
        if (!historyStateOf(jsRealm, prJsValueObject(history), window, &state)) {
            prJsExceptionTake(prJsRealmHeap(jsRealm));
            state = prJsNull();
        }
    }
    prJsWrapperSetInternal(wrapper, kInternalPopState, state);
    return prJsCallReturn(call, state);
}

bool popStateTransition(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlPopStateEvent* event = thisPopState(realmOf(context), call);
    return event != nullptr && prJsCallReturn(call, prJsBool(prHtmlPopStateEventHasUAVisualTransition(event)));
}

// A USVString member of an event's init dictionary, "" where it is not given.
bool initUsvString(PrJsRealm* realm, PrJsValue dictionary, PrStringView name, PrStringView* out) {
    *out = "";
    PrJsValue value = prJsUndefined();
    if (prJsValueObject(dictionary) == nullptr)
        return true;
    return prJsValueProperty(realm, dictionary, name, &value) &&
        (prJsValueIsUndefined(value) || webIdlJsToUsvString(realm, value, out));
}

// HashChangeEventInit, after EventInit: newURL and oldURL.
bool hashChangeConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrStringView type = {};
    PrDomEventInit init = prDomEventInitDefault();
    PrJsValue dictionary = prJsCallArg(call, 1);
    PrStringView newUrl = {};
    PrStringView oldUrl = {};
    if (!eventConstructed(jsRealm, call, &type) || !prDomJsEventInitRead(jsRealm, dictionary, &init) ||
            !initUsvString(jsRealm, dictionary, "newURL", &newUrl) || !initUsvString(jsRealm, dictionary, "oldURL", &oldUrl))
        return false;
    PrHtmlHashChangeEvent* event = prHtmlHashChangeEventCreate(type, &init, oldUrl, newUrl);
    PrJsObject* wrapper = prJsWrap(jsRealm, &realm->engine->classes[HtmlJsClass_HashChangeEvent],
        prHtmlHashChangeEventAsEvent(event));
    prDomEventRelease(prHtmlHashChangeEventAsEvent(event));
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

template <PrStringView (*Get)(const PrHtmlHashChangeEvent*)>
bool hashChangeUrl(void* PR_NULLABLE context, PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &realmOf(context)->engine->classes[HtmlJsClass_HashChangeEvent]);
    PrHtmlHashChangeEvent* event = handle != nullptr ? prHtmlHashChangeEventQuery(static_cast<PrDomEvent*>(handle)) : nullptr;
    return event != nullptr && prJsCallReturn(call, text(prJsCallRealm(call), Get(event)));
}

// ---------------------------------------------------------------------------------------------------------------------
// PageTransitionEvent (html/#pagetransitionevent) and BeforeUnloadEvent (html/#beforeunloadevent)

// PageTransitionEventInit, after EventInit: persisted.
bool pageTransitionConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrStringView type = {};
    PrDomEventInit init = prDomEventInitDefault();
    PrJsValue dictionary = prJsCallArg(call, 1);
    PrJsValue persisted = prJsUndefined();
    if (!eventConstructed(jsRealm, call, &type) || !prDomJsEventInitRead(jsRealm, dictionary, &init))
        return false;
    if (prJsValueObject(dictionary) != nullptr && !prJsValueProperty(jsRealm, dictionary, "persisted", &persisted))
        return false;
    PrHtmlPageTransitionEvent* event = prHtmlPageTransitionEventCreate(type, &init, prJsValueToBoolean(persisted));
    PrJsObject* wrapper = prJsWrap(jsRealm, &realm->engine->classes[HtmlJsClass_PageTransitionEvent],
        prHtmlPageTransitionEventAsEvent(event));
    prDomEventRelease(prHtmlPageTransitionEventAsEvent(event));
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

bool pageTransitionPersisted(void* PR_NULLABLE context, PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &realmOf(context)->engine->classes[HtmlJsClass_PageTransitionEvent]);
    PrHtmlPageTransitionEvent* event =
        handle != nullptr ? prHtmlPageTransitionEventQuery(static_cast<PrDomEvent*>(handle)) : nullptr;
    return event != nullptr && prJsCallReturn(call, prJsBool(prHtmlPageTransitionEventPersisted(event)));
}

PrHtmlBeforeUnloadEvent* PR_NULLABLE thisBeforeUnload(HtmlJsRealm* realm, PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &realm->engine->classes[HtmlJsClass_BeforeUnloadEvent]);
    return handle != nullptr ? prHtmlBeforeUnloadEventQuery(static_cast<PrDomEvent*>(handle)) : nullptr;
}

bool beforeUnloadReturnValue(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlBeforeUnloadEvent* event = thisBeforeUnload(realmOf(context), call);
    return event != nullptr &&
        prJsCallReturn(call, text(prJsCallRealm(call), prHtmlBeforeUnloadEventReturnValue(event)));
}

bool beforeUnloadSetReturnValue(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlBeforeUnloadEvent* event = thisBeforeUnload(realmOf(context), call);
    PrStringView value = {};
    if (event == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &value))
        return false;
    prHtmlBeforeUnloadEventSetReturnValue(event, value);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Navigator (html/#the-navigator-object), UserActivation (html/#the-useractivation-interface), PreferenceManager and
// PreferenceObject (mediaqueries-5/#auto-pref)

// The string attributes, which HTML fixes for appCodeName (html/#dom-navigator-appcodename), appName
// (html/#dom-navigator-appname), product (html/#dom-navigator-product) and vendorSub (html/#dom-navigator-vendorsub),
// and the window gives the others.
template <JsName Value>
bool navigatorFixed(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    return thisViewWindow(call, &kNavigatorClass) != nullptr &&
        prJsCallReturn(call, text(prJsCallRealm(call), Value.view()));
}

template <PrStringView (*Get)(const PrHtmlWindow*)>
bool navigatorString(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlWindow* window = thisViewWindow(call, &kNavigatorClass);
    return window != nullptr && prJsCallReturn(call, text(prJsCallRealm(call), Get(window)));
}

bool navigatorAppVersion(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlWindow* window = thisViewWindow(call, &kNavigatorClass);
    return window != nullptr && prJsCallReturn(call, takeText(prJsCallRealm(call), prHtmlNavigatorAppVersion(window)));
}

// Calls `each` with each of the user's languages, which the window joins by commas, most preferred first.
template <typename Each>
void forEachLanguage(PrStringView languages, Each each) {
    size_t start = 0;
    while (start < languages.size) {
        size_t end = start;
        while (end < languages.size && languages.data[end] != ',')
            ++end;
        if (end > start)
            each(prStringSlice(languages, start, end - start));
        start = end + 1;
    }
}

// language (html/#dom-navigator-language): the user's most preferred language.
bool navigatorLanguage(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlWindow* window = thisViewWindow(call, &kNavigatorClass);
    if (window == nullptr)
        return false;
    PrStringView first = {};
    forEachLanguage(prHtmlNavigatorLanguages(window), [&](PrStringView language) {
        if (first.data == nullptr)
            first = language;
    });
    return prJsCallReturn(call, text(prJsCallRealm(call), first.data != nullptr ? first : PrStringView("en-US")));
}

// languages (html/#dom-navigator-languages): a frozen array of the user's languages, the same one until they change.
bool navigatorLanguages(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlWindow* window = thisViewWindow(call, &kNavigatorClass);
    if (window == nullptr)
        return false;
    PrStringView languages = prHtmlNavigatorLanguages(window);
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    PrJsValue held = prJsWrapperInternal(wrapper, kInternalLanguagesText);
    PrJsValue value = prJsWrapperInternal(wrapper, kInternalLanguages);
    if (prJsValueIsUndefined(value) || prJsStringView(held) != languages) {
        PrJsRealm* home = prJsWrapperRealm(wrapper);
        PR_ASSERT(home != nullptr);
        PrJsObject* array = prJsObjectCreateArray(home);
        forEachLanguage(languages, [&](PrStringView language) { prJsArrayPush(array, text(home, language)); });
        prJsObjectFreeze(home, array);
        value = prJsObjectValue(array);
        prJsWrapperSetInternal(wrapper, kInternalLanguages, value);
        prJsWrapperSetInternal(wrapper, kInternalLanguagesText, text(home, languages));
    }
    return prJsCallReturn(call, value);
}

// The boolean attributes, by `Value`: onLine (html/#dom-navigator-online), cookieEnabled
// (html/#dom-navigator-cookieenabled) and pdfViewerEnabled (html/#dom-navigator-pdfviewerenabled) are true, and
// webdriver false, as the window is online, keeps cookies and views PDFs inline, and has no automation.
template <bool Value>
bool navigatorFlag(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    return thisViewWindow(call, &kNavigatorClass) != nullptr && prJsCallReturn(call, prJsBool(Value));
}

// javaEnabled (html/#dom-navigator-javaenabled): false, as HTML requires.
bool navigatorJavaEnabled(void* PR_NULLABLE context, PrJsCall* call) {
    return navigatorFlag<false>(context, call);
}

// hardwareConcurrency (html/#dom-navigator-hardwareconcurrency): the logical processors that the system has.
bool navigatorHardwareConcurrency(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    return thisViewWindow(call, &kNavigatorClass) != nullptr &&
        prJsCallReturn(call, prJsNumber(prThreadHardwareCount()));
}

// sendBeacon(url, data) (beacon/#dom-navigator-sendbeacon): queues the data to be sent to the URL, and returns whether
// it fit in what a keepalive fetch may send. A URL that is not HTTP(S) throws a TypeError.
bool navigatorSendBeacon(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrHtmlWindow* window = thisViewWindow(call, &kNavigatorClass);
    PrStringView url = {};
    if (window == nullptr || !webIdlJsToUsvString(realm, prJsCallArg(call, 0), &url))
        return false;
    PrJsValue data = prJsCallArg(call, 1);
    PrFetchJsBody body = {};
    bool hasBody = !prJsValueIsUndefined(data) && !prJsValueIsNull(data);
    if (hasBody && !prFetchJsBodyRead(realm, data, &body))
        return false;
    PrByteView bytes = hasBody ? prFetchBodyInitBytes(&body.init) : PrByteView{nullptr, 0};
    PrStringView type = hasBody ? prFetchBodyInitType(&body.init) : PrStringView{nullptr, 0};
    bool queued = false;
    PrStatus status = prHtmlWindowSendBeacon(window, url, bytes, type, &queued);
    prFetchJsBodyReset(&body);
    if (status == PrStatus_InvalidData)
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "A beacon's URL must be HTTP or HTTPS");
    return prJsCallReturn(call, prJsBool(queued));
}

// maxTouchPoints (pointerevents4/#dom-navigator-maxtouchpoints).
bool navigatorMaxTouchPoints(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlWindow* window = thisViewWindow(call, &kNavigatorClass);
    if (window == nullptr)
        return false;
    PrHtmlPage* page = prHtmlWindowPage(window);
    return prJsCallReturn(call, prJsNumber(page != nullptr ? double(prHtmlPagePointers(page).touchPoints) : 0));
}

// ---------------------------------------------------------------------------------------------------------------------
// PluginArray, MimeTypeArray, Plugin and MimeType (html/#pdf-viewing-support)
//
// The engine's PDF viewer supported is true, so each window's PDF viewer plugin objects and PDF viewer mime type
// objects are those that HTML lists: a Plugin of each PDF viewer plugin name and a MimeType of each PDF viewer mime
// type. The window's wrapper keeps each, as the window's own, from kHtmlJsWindowPdfViewer on, plugins first. A
// PluginArray, a MimeTypeArray and a Plugin are views of the window whose lists they give.

constexpr PrStringView kPdfViewerPluginNames[] = {
    "PDF Viewer", "Chrome PDF Viewer", "Chromium PDF Viewer", "Microsoft Edge PDF Viewer", "WebKit built-in PDF",
};
constexpr PrStringView kPdfViewerMimeTypes[] = {"application/pdf", "text/pdf"};
constexpr uint32_t kPdfViewerPluginCount = countOf(kPdfViewerPluginNames);
constexpr uint32_t kPdfViewerMimeTypeCount = countOf(kPdfViewerMimeTypes);

// A Plugin or a MimeType: its window, and its position in the window's list.
struct PdfViewerObject {
    PrHtmlWindow* window;
    uint32_t index;
};

PdfViewerObject* pdfViewerObjectOf(void* handle) {
    return static_cast<PdfViewerObject*>(handle);
}

void pdfViewerObjectRelease(void* handle) {
    prDomEventTargetRelease(prHtmlWindowAsEventTarget(pdfViewerObjectOf(handle)->window));
    prMemoryFree(handle);
}

PrJsOpaqueRoot pdfViewerObjectRoot(void* handle) {
    return prDomJsTargetRoot(prHtmlWindowAsEventTarget(pdfViewerObjectOf(handle)->window));
}

bool pluginArrayIndex(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* out);
bool pluginArrayNamed(PrJsRealm* realm, void* handle, PrStringView name, PrJsValue* out);
void pluginArrayNames(PrJsRealm* realm, void* handle, PrJsNameFn add, void* PR_NULLABLE context);
bool mimeTypesIndex(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* out);
bool mimeTypesNamed(PrJsRealm* realm, void* handle, PrStringView name, PrJsValue* out);
void mimeTypesNames(PrJsRealm* realm, void* handle, PrJsNameFn add, void* PR_NULLABLE context);

constexpr PrJsHostClass kPluginArrayClass = {
    .name = "PluginArray",
    .releaseFn = viewRelease,
    .rootFn = viewRoot,
    .indexFn = pluginArrayIndex,
    .namedFn = pluginArrayNamed,
    .namesFn = pluginArrayNames,
    .namedFlags = PrJsNamedFlag_Unenumerable,
};
constexpr PrJsHostClass kMimeTypeArrayClass = {
    .name = "MimeTypeArray",
    .releaseFn = viewRelease,
    .rootFn = viewRoot,
    .indexFn = mimeTypesIndex,
    .namedFn = mimeTypesNamed,
    .namesFn = mimeTypesNames,
    .namedFlags = PrJsNamedFlag_Unenumerable,
};

// A Plugin's indexed and named properties are the window's MimeTypes, as a MimeTypeArray's are.
constexpr PrJsHostClass kPluginClass = {
    .name = "Plugin",
    .releaseFn = pdfViewerObjectRelease,
    .rootFn = pdfViewerObjectRoot,
    .indexFn = mimeTypesIndex,
    .namedFn = mimeTypesNamed,
    .namesFn = mimeTypesNames,
    .namedFlags = PrJsNamedFlag_Unenumerable,
};

constexpr PrJsHostClass kMimeTypeClass = {
    .name = "MimeType",
    .releaseFn = pdfViewerObjectRelease,
    .rootFn = pdfViewerObjectRoot,
};

// The window of a PluginArray, a MimeTypeArray, or a Plugin, whose handles each begin with it.
PrHtmlWindow* pdfViewerWindowOf(void* handle) {
    static_assert(offsetof(PdfViewerObject, window) == offsetof(WindowView, window));
    return viewOf(handle)->window;
}

// The window's Plugin at `index`, or its MimeType at `index` if `plugin` is false, which the window's wrapper keeps, of
// the window's realm. `realm` is any realm of the engine, which finds the window's wrapper.
PrJsValue pdfViewerObject(PrJsRealm* realm, PrHtmlWindow* window, bool plugin, uint32_t index) {
    HtmlJsRealm* engineRealm = htmlJsRealmOf(realm);
    PR_ASSERT(engineRealm != nullptr);
    PrJsObject* owner = windowWrapper(engineRealm, window);
    uint32_t internal = kHtmlJsWindowPdfViewer + (plugin ? 0 : kPdfViewerPluginCount) + index;
    return jsSameObject(owner, internal, [&](PrJsRealm* home) {
        PdfViewerObject* object = allocZeroed<PdfViewerObject>();
        *object = {.window = window, .index = index};
        prDomEventTargetRetain(prHtmlWindowAsEventTarget(window));
        return prJsObjectValue(prJsWrap(home, plugin ? &kPluginClass : &kMimeTypeClass, object));
    });
}

// Writes the window's object of the list that `plugin` picks at `index`, and returns true, or returns false past its
// last.
bool pdfViewerIndex(PrJsRealm* realm, void* handle, bool plugin, uint32_t index, PrJsValue* out) {
    if (index >= (plugin ? kPdfViewerPluginCount : kPdfViewerMimeTypeCount))
        return false;
    *out = pdfViewerObject(realm, pdfViewerWindowOf(handle), plugin, index);
    return true;
}

// Writes the window's object of the list that `plugin` picks whose name or type is `name`, and returns true, or returns
// false if it has none.
bool pdfViewerNamed(PrJsRealm* realm, void* handle, bool plugin, PrStringView name, PrJsValue* out) {
    const PrStringView* names = plugin ? kPdfViewerPluginNames : kPdfViewerMimeTypes;
    uint32_t count = plugin ? kPdfViewerPluginCount : kPdfViewerMimeTypeCount;
    for (uint32_t i = 0; i < count; ++i) {
        if (names[i] == name)
            return pdfViewerIndex(realm, handle, plugin, i, out);
    }
    return false;
}

bool pluginArrayIndex(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* out) {
    return pdfViewerIndex(realm, handle, true, index, out);
}

bool pluginArrayNamed(PrJsRealm* realm, void* handle, PrStringView name, PrJsValue* out) {
    return pdfViewerNamed(realm, handle, true, name, out);
}

void pluginArrayNames(PrJsRealm* realm, void* handle, PrJsNameFn add, void* PR_NULLABLE context) {
    (void)realm;
    (void)handle;
    for (PrStringView name : kPdfViewerPluginNames)
        add(context, name);
}

bool mimeTypesIndex(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* out) {
    return pdfViewerIndex(realm, handle, false, index, out);
}

bool mimeTypesNamed(PrJsRealm* realm, void* handle, PrStringView name, PrJsValue* out) {
    return pdfViewerNamed(realm, handle, false, name, out);
}

void mimeTypesNames(PrJsRealm* realm, void* handle, PrJsNameFn add, void* PR_NULLABLE context) {
    (void)realm;
    (void)handle;
    for (PrStringView type : kPdfViewerMimeTypes)
        add(context, type);
}

// The handle of the call's `this` if it is of `hostClass`, or null after throwing a TypeError.
void* PR_NULLABLE pdfViewerThis(PrJsCall* call, const PrJsHostClass* hostClass) {
    return prJsCallThisHandle(call, hostClass);
}

// length, by `Class`, whose list `Plugin` picks.
template <const PrJsHostClass* Class, bool Plugin>
bool pdfViewerLength(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    return pdfViewerThis(call, Class) != nullptr &&
        prJsCallReturn(call, prJsNumber(Plugin ? kPdfViewerPluginCount : kPdfViewerMimeTypeCount));
}

// item(index), by `Class`, whose list `Plugin` picks: the object at the index, or null past the last.
template <const PrJsHostClass* Class, bool Plugin>
bool pdfViewerItem(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    void* handle = pdfViewerThis(call, Class);
    double index = 0;
    if (handle == nullptr || !webIdlJsToInteger(realm, prJsCallArg(call, 0), 32, false, &index))
        return false;
    PrJsValue value = prJsNull();
    pdfViewerIndex(realm, handle, Plugin, uint32_t(index), &value);
    return prJsCallReturn(call, value);
}

// namedItem(name), by `Class`, whose list `Plugin` picks: the object of the name, or null for none.
template <const PrJsHostClass* Class, bool Plugin>
bool pdfViewerNamedItem(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    void* handle = pdfViewerThis(call, Class);
    PrStringView name = {};
    if (handle == nullptr || !prJsValueToString(realm, prJsCallArg(call, 0), &name))
        return false;
    PrJsValue value = prJsNull();
    pdfViewerNamed(realm, handle, Plugin, name, &value);
    return prJsCallReturn(call, value);
}

// refresh() (html/#dom-pluginarray-refresh), which does nothing.
bool pluginArrayRefresh(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    return pdfViewerThis(call, &kPluginArrayClass) != nullptr;
}

// A Plugin's name (html/#dom-plugin-name), or a MimeType's type (html/#dom-mimetype-type), by `Plugin`.
template <bool Plugin>
bool pdfViewerName(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    void* handle = pdfViewerThis(call, Plugin ? &kPluginClass : &kMimeTypeClass);
    if (handle == nullptr)
        return false;
    uint32_t index = pdfViewerObjectOf(handle)->index;
    PrStringView name = Plugin ? kPdfViewerPluginNames[index] : kPdfViewerMimeTypes[index];
    return prJsCallReturn(call, text(prJsCallRealm(call), name));
}

// The fixed string attributes of a Plugin or a MimeType, by `Class`: description (html/#dom-plugin-description,
// html/#dom-mimetype-description), filename (html/#dom-plugin-filename) and suffixes (html/#dom-mimetype-suffixes).
template <const PrJsHostClass* Class, JsName Value>
bool pdfViewerFixed(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    return pdfViewerThis(call, Class) != nullptr && prJsCallReturn(call, text(prJsCallRealm(call), Value.view()));
}

// enabledPlugin (html/#dom-mimetype-enabledplugin): the window's first Plugin, the generic PDF Viewer.
bool mimeTypeEnabledPlugin(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    void* handle = pdfViewerThis(call, &kMimeTypeClass);
    return handle != nullptr &&
        prJsCallReturn(call, pdfViewerObject(prJsCallRealm(call), pdfViewerObjectOf(handle)->window, true, 0));
}

// A Navigator's attribute that is a view of its window, by `Class`, which the Navigator's wrapper keeps at `Internal`.
template <const PrJsHostClass* Class, uint32_t Internal>
bool navigatorView(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlWindow* window = thisViewWindow(call, &kNavigatorClass);
    if (window == nullptr)
        return false;
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    return prJsCallReturn(call, sameView(wrapper, Internal, Class, window));
}

// hasBeenActive and isActive (html/#the-useractivation-interface), by `Get`.
template <bool (*Get)(const PrHtmlWindow*)>
bool userActivation(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlWindow* window = thisViewWindow(call, &kUserActivationClass);
    return window != nullptr && prJsCallReturn(call, prJsBool(Get(window)));
}

// colorScheme and the manager's other preferences, by `Preference`: the window's PreferenceObject, which the window
// owns, so that its wrapper and its listeners last as long as the window does.
template <PrHtmlPreference Preference>
bool preference(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlWindow* window = thisViewWindow(call, &kPreferenceManagerClass);
    if (window == nullptr)
        return false;
    PrHtmlPreferenceObject* object = prHtmlWindowPreference(window, Preference);
    return prJsCallReturn(call,
        prJsObjectValue(prDomJsWrap(htmlJsThisRealm(call)->dom, prHtmlPreferenceObjectAsEventTarget(object))));
}

PrHtmlPreferenceObject* PR_NULLABLE thisPreference(HtmlJsRealm* realm, PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &realm->engine->classes[HtmlJsClass_PreferenceObject]);
    return handle != nullptr ? prHtmlPreferenceObjectQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
}

bool preferenceOverride(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlPreferenceObject* object = thisPreference(realmOf(context), call);
    if (object == nullptr)
        return false;
    PrHtmlPreferenceValue value = prHtmlPreferenceObjectOverride(object);
    if (value == PrHtmlPreferenceValue_None)
        return prJsCallReturn(call, prJsNull());
    return prJsCallReturn(call, text(prJsCallRealm(call), prHtmlPreferenceValueName(value)));
}

bool preferenceValue(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlPreferenceObject* object = thisPreference(realmOf(context), call);
    return object != nullptr &&
        prJsCallReturn(call, text(prJsCallRealm(call), prHtmlPreferenceValueName(prHtmlPreferenceObjectValue(object))));
}

// validValues, a FrozenArray (webidl/#js-frozen-array).
bool preferenceValidValues(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrHtmlPreferenceObject* object = thisPreference(realmOf(context), call);
    if (object == nullptr)
        return false;
    PrHtmlPreferenceValue items[PrHtmlPreferenceValue_Count];
    uint32_t count = prHtmlPreferenceObjectValidValues(object, items, uint32_t(countOf(items)));
    PrJsObject* array = prJsObjectCreateArray(realm);
    for (uint32_t i = 0; i < count && i < countOf(items); ++i)
        prJsArrayPush(array, text(realm, prHtmlPreferenceValueName(items[i])));
    prJsObjectFreeze(realm, array);
    return prJsCallReturn(call, prJsObjectValue(array));
}

bool preferenceClearOverride(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlPreferenceObject* object = thisPreference(realmOf(context), call);
    if (object == nullptr)
        return false;
    prHtmlPreferenceObjectClearOverride(object);
    return true;
}

// requestOverride(value): a promise that rejects with a NotSupportedError for a value that the preference does not
// accept. The empty string clears the override.
bool preferenceRequestOverride(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrHtmlPreferenceObject* object = thisPreference(realmOf(context), call);
    PrStringView value = {};
    PrJsValue arg = prJsCallArg(call, 0);
    if (object == nullptr || (!prJsValueIsNull(arg) && !prJsValueToString(realm, arg, &value)))
        return false;
    PrHtmlPreferenceValue named = prHtmlPreferenceValueFromName(value);
    PrStatus status = PrStatus_InvalidData;
    if (named != PrHtmlPreferenceValue_None || value.size == 0)
        status = prHtmlPreferenceObjectRequestOverride(object, named);
    if (status == PrStatus_Ok)
        return prJsCallReturn(call, settledPromise(realm, prJsUndefined(), false));
    PrJsValue error = prWebIdlJsDomException(realm, "NotSupportedError", "The preference does not take the value");
    return prJsCallReturn(call, settledPromise(realm, error, true));
}

// ---------------------------------------------------------------------------------------------------------------------
// Screen (cssom-view-1/#the-screen-interface) and ScreenOrientation (screen-orientation/#screenorientation-interface)

template <int32_t (*Get)(PrHtmlWindow*)>
bool screenMeasure(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlWindow* window = thisViewWindow(call, &kScreenClass);
    return window != nullptr && prJsCallReturn(call, prJsNumber(Get(window)));
}

// [SameObject] orientation: the window's ScreenOrientation, which the window owns.
bool screenOrientation(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlWindow* window = thisViewWindow(call, &kScreenClass);
    if (window == nullptr)
        return false;
    PrHtmlScreenOrientation* orientation = prHtmlWindowScreenOrientation(window);
    return prJsCallReturn(call,
        prJsObjectValue(prDomJsWrap(htmlJsThisRealm(call)->dom, prHtmlScreenOrientationAsEventTarget(orientation))));
}

PrHtmlScreenOrientation* PR_NULLABLE thisOrientation(HtmlJsRealm* realm, PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &realm->engine->classes[HtmlJsClass_ScreenOrientation]);
    return handle != nullptr ? prHtmlScreenOrientationQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
}

bool orientationType(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlScreenOrientation* orientation = thisOrientation(realmOf(context), call);
    return orientation != nullptr && prJsCallReturn(call,
        text(prJsCallRealm(call), prHtmlOrientationTypeName(prHtmlScreenOrientationType(orientation))));
}

bool orientationAngle(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlScreenOrientation* orientation = thisOrientation(realmOf(context), call);
    return orientation != nullptr && prJsCallReturn(call, prJsNumber(prHtmlScreenOrientationAngle(orientation)));
}

// lock (screen-orientation/#dom-screenorientation-lock): rejects with a NotSupportedError, since a document cannot lock
// the orientation.
bool orientationLock(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (thisOrientation(realmOf(context), call) == nullptr)
        return false;
    PrJsValue error = prWebIdlJsDomException(realm, "NotSupportedError", "The orientation cannot be locked");
    return prJsCallReturn(call, settledPromise(realm, error, true));
}

// unlock (screen-orientation/#dom-screenorientation-unlock): does nothing, since the orientation is never locked.
bool orientationUnlock(void* PR_NULLABLE context, PrJsCall* call) {
    return thisOrientation(realmOf(context), call) != nullptr;
}

// ---------------------------------------------------------------------------------------------------------------------
// Crypto (webcrypto-2/#crypto-interface)

// The most bytes that one call of getRandomValues fills (webcrypto-2/#Crypto-method-getRandomValues).
constexpr size_t kCryptoMaxRandomBytes = 65536;

// getRandomValues(array): fills an integer typed array with random bytes, and returns it. A float array throws a
// TypeMismatchError, and one of more than 65536 bytes a QuotaExceededError.
bool cryptoGetRandomValues(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsValue array = prJsCallArg(call, 0);
    PrJsTypedArrayType type = 0;
    if (thisViewWindow(call, &kCryptoClass) == nullptr)
        return false;
    if (!prJsTypedArrayType(array, &type))
        return typeError(realm, "getRandomValues takes an integer typed array");
    if (type == PrJsTypedArrayType_Float16 || type == PrJsTypedArrayType_Float32 || type == PrJsTypedArrayType_Float64)
        return prWebIdlJsThrow(realm, "TypeMismatchError", "getRandomValues takes an integer typed array");
    uint8_t* bytes = nullptr;
    size_t size = 0;
    prJsTypedArrayBytes(array, &bytes, &size);
    if (size > kCryptoMaxRandomBytes)
        return prWebIdlJsThrowQuotaExceeded(realm, "getRandomValues fills at most 65536 bytes", kPrF64Nan, kPrF64Nan);
    if (bytes != nullptr)
        prRandomBytes(bytes, size);
    return prJsCallReturn(call, array);
}

// randomUUID (webcrypto-2/#Crypto-method-randomUUID): a version 4 UUID (rfc 9562, section 5.4), in lowercase
// hexadecimal.
bool cryptoRandomUuid(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    if (thisViewWindow(call, &kCryptoClass) == nullptr)
        return false;
    uint8_t bytes[16];
    prRandomBytes(bytes, sizeof(bytes));
    bytes[6] = uint8_t((bytes[6] & 0x0f) | 0x40);
    bytes[8] = uint8_t((bytes[8] & 0x3f) | 0x80);
    constexpr char kHex[] = "0123456789abcdef";
    char uuid[36];
    size_t at = 0;
    for (uint32_t i = 0; i < 16; ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10)
            uuid[at++] = '-';
        uuid[at++] = kHex[bytes[i] >> 4];
        uuid[at++] = kHex[bytes[i] & 0x0f];
    }
    return prJsCallReturn(call, text(prJsCallRealm(call), {uuid, sizeof(uuid)}));
}

// ---------------------------------------------------------------------------------------------------------------------
// Storage (html/#storage-2): a view of the window's storage of its kind, whose named properties are its items

struct StorageView {
    PrHtmlWindow* window;
    PrHtmlStorageKind kind;
};

StorageView* storageViewOf(void* handle) {
    return static_cast<StorageView*>(handle);
}

// The storage that a view shows, which the window keeps.
PrHtmlStorage* storageOf(void* handle) {
    StorageView* view = storageViewOf(handle);
    PrHtmlStorage* storage = prHtmlWindowStorage(view->window, view->kind);
    PR_ASSERT(storage != nullptr);
    return storage;
}

// Sets an item, or throws a QuotaExceededError whose quota and requested amount are null.
bool setItem(PrJsRealm* realm, PrHtmlStorage* storage, PrStringView key, PrStringView value) {
    if (prHtmlStorageSetItem(storage, key, value) == PrStatus_Ok)
        return true;
    return prWebIdlJsThrowQuotaExceeded(realm, "The storage is full", kPrF64Nan, kPrF64Nan);
}

bool storageNamed(PrJsRealm* realm, void* handle, PrStringView name, PrJsValue* out) {
    PrRawString value = prHtmlStorageGetItem(storageOf(handle), name);
    if (prRawStringIsNull(&value))
        return false;
    *out = takeText(realm, value);
    return true;
}

void storageNames(PrJsRealm* realm, void* handle, PrJsNameFn add, void* PR_NULLABLE context) {
    (void)realm;
    PrHtmlStorage* storage = storageOf(handle);
    uint32_t length = prHtmlStorageLength(storage);
    for (uint32_t i = 0; i < length; ++i) {
        PrRawString key = prHtmlStorageKey(storage, i);
        add(context, prRawStringView(&key));
        prRawStringReset(&key);
    }
}

bool storageNamedSet(PrJsRealm* realm, void* handle, PrStringView name, PrJsValue value) {
    PrStringView item = {};
    return prJsValueToString(realm, value, &item) && setItem(realm, storageOf(handle), name, item);
}

bool storageNamedDelete(PrJsRealm* realm, void* handle, PrStringView name) {
    (void)realm;
    prHtmlStorageRemoveItem(storageOf(handle), name);
    return true;
}

constexpr PrJsHostClass kStorageClass = {
    .name = "Storage",
    .releaseFn = [](void* handle) {
        prDomEventTargetRelease(prHtmlWindowAsEventTarget(storageViewOf(handle)->window));
        prMemoryFree(handle);
    },
    .rootFn = [](void* handle) {
        return prDomJsTargetRoot(prHtmlWindowAsEventTarget(storageViewOf(handle)->window));
    },
    .namedFn = storageNamed,
    .namesFn = storageNames,
    .namedSetFn = storageNamedSet,
    .namedDeleteFn = storageNamedDelete,
};

// localStorage (html/#dom-localstorage) and sessionStorage (html/#dom-sessionstorage), by `Kind`, which the window's
// wrapper keeps at `Internal`. A window that may not have the storage throws a SecurityError.
template <PrHtmlStorageKind Kind, uint32_t Internal>
bool windowStorage(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrHtmlWindow* window = htmlJsThisWindow(realmOf(context), call);
    if (window == nullptr)
        return false;
    if (prHtmlWindowStorage(window, Kind) == nullptr)
        return prWebIdlJsThrow(realm, "SecurityError", "The document may not use the storage");
    PrJsObject* owner = windowWrapper(realmOf(context), window);
    PrJsValue value = jsSameObject(owner, Internal, [&](PrJsRealm* home) {
        StorageView* view = allocZeroed<StorageView>();
        *view = {.window = window, .kind = Kind};
        prDomEventTargetRetain(prHtmlWindowAsEventTarget(window));
        return prJsObjectValue(prJsWrap(home, &kStorageClass, view));
    });
    return prJsCallReturn(call, value);
}

PrHtmlStorage* PR_NULLABLE thisStorage(PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kStorageClass);
    return handle != nullptr ? storageOf(handle) : nullptr;
}

// An item or a key, or null for none.
PrJsValue nullableText(PrJsRealm* realm, PrRawString value) {
    return prRawStringIsNull(&value) ? prJsNull() : takeText(realm, value);
}

bool storageLength(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlStorage* storage = thisStorage(call);
    return storage != nullptr && prJsCallReturn(call, prJsNumber(prHtmlStorageLength(storage)));
}

bool storageKey(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlStorage* storage = thisStorage(call);
    uint32_t index = 0;
    return storage != nullptr && prJsValueToUint32(prJsCallRealm(call), prJsCallArg(call, 0), &index) &&
        prJsCallReturn(call, nullableText(prJsCallRealm(call), prHtmlStorageKey(storage, index)));
}

bool storageGetItem(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlStorage* storage = thisStorage(call);
    PrStringView key = {};
    return storage != nullptr && prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &key) &&
        prJsCallReturn(call, nullableText(prJsCallRealm(call), prHtmlStorageGetItem(storage, key)));
}

bool storageSetItem(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrHtmlStorage* storage = thisStorage(call);
    PrStringView key = {};
    PrStringView value = {};
    return storage != nullptr && prJsValueToString(realm, prJsCallArg(call, 0), &key) &&
        prJsValueToString(realm, prJsCallArg(call, 1), &value) && setItem(realm, storage, key, value);
}

bool storageRemoveItem(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlStorage* storage = thisStorage(call);
    PrStringView key = {};
    if (storage == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &key))
        return false;
    prHtmlStorageRemoveItem(storage, key);
    return true;
}

bool storageClear(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlStorage* storage = thisStorage(call);
    if (storage == nullptr)
        return false;
    prHtmlStorageClear(storage);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// The window's attributes of its browsing context and viewport

// name (html/#dom-name): the browsing context's name.
bool windowName(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlWindow* window = htmlJsThisWindow(realmOf(context), call);
    return window != nullptr && prJsCallReturn(call, takeText(prJsCallRealm(call), prHtmlWindowName(window)));
}

bool windowSetName(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlWindow* window = htmlJsThisWindow(realmOf(context), call);
    PrStringView name = {};
    if (window == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &name))
        return false;
    prHtmlWindowSetName(window, name);
    return true;
}

// closed (html/#dom-window-closed).
bool windowClosed(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlWindow* window = htmlJsThisWindow(realmOf(context), call);
    return window != nullptr && prJsCallReturn(call, prJsBool(prHtmlWindowIsClosed(window)));
}

// length (html/#dom-length): the number of the window's document-tree child navigables.
bool windowLength(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlWindow* window = htmlJsThisWindow(realmOf(context), call);
    return window != nullptr && prJsCallReturn(call, prJsNumber(prHtmlWindowLength(window)));
}

// origin (html/#dom-origin).
bool windowOrigin(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlWindow* window = htmlJsThisWindow(realmOf(context), call);
    return window != nullptr && prJsCallReturn(call, takeText(prJsCallRealm(call), prHtmlWindowOrigin(window)));
}

// html/#dom-issecurecontext and html/#dom-crossoriginisolated, by `Get`.
template <bool (*Get)(const PrHtmlWindow*)>
bool windowFlag(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlWindow* window = htmlJsThisWindow(realmOf(context), call);
    return window != nullptr && prJsCallReturn(call, prJsBool(Get(window)));
}

// The measures of the viewport (cssom-view-1/#extensions-to-the-window-interface), by `Get`.
template <typename T, T (*Get)(PrHtmlWindow*)>
bool viewportMeasure(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlWindow* window = htmlJsThisWindow(realmOf(context), call);
    return window != nullptr && prJsCallReturn(call, prJsNumber(double(Get(window))));
}

// ---------------------------------------------------------------------------------------------------------------------
// Classes

// Every member of Location is [LegacyUnforgeable] (html/#location), each Location object's own.
constexpr PrJsMember kLocationMembers[] = {
    jsUnforgeableAttribute("href", locationGet<PrUrlComponent_Href>, locationSet<PrUrlComponent_Href>),
    jsUnforgeableAttribute("origin", locationGet<PrUrlComponent_Origin>),
    jsUnforgeableAttribute("protocol", locationGet<PrUrlComponent_Protocol>, locationSet<PrUrlComponent_Protocol>),
    jsUnforgeableAttribute("host", locationGet<PrUrlComponent_Host>, locationSet<PrUrlComponent_Host>),
    jsUnforgeableAttribute("hostname", locationGet<PrUrlComponent_Hostname>, locationSet<PrUrlComponent_Hostname>),
    jsUnforgeableAttribute("port", locationGet<PrUrlComponent_Port>, locationSet<PrUrlComponent_Port>),
    jsUnforgeableAttribute("pathname", locationGet<PrUrlComponent_Pathname>, locationSet<PrUrlComponent_Pathname>),
    jsUnforgeableAttribute("search", locationGet<PrUrlComponent_Search>, locationSet<PrUrlComponent_Search>),
    jsUnforgeableAttribute("hash", locationGet<PrUrlComponent_Hash>, locationSet<PrUrlComponent_Hash>),
    jsUnforgeableOperation("assign", 1, locationAssign<PrHtmlHistoryHandling_Push>),
    jsUnforgeableOperation("replace", 1, locationAssign<PrHtmlHistoryHandling_Replace>),
    jsUnforgeableOperation("reload", 0, locationReload),
    jsUnforgeableOperation("toString", 0, locationGet<PrUrlComponent_Href>),
    // Each Location's own valueOf and @@toPrimitive, which its object creation steps define.
    jsUnforgeableIntrinsic("valueOf", PrJsIntrinsic_ObjectPrototypeValueOf),
    jsUnforgeableIntrinsic(PrJsWellKnownSymbol_ToPrimitive, PrJsIntrinsic_Undefined),
};

constexpr PrJsMember kHistoryMembers[] = {
    jsAttribute("length", historyLength),
    jsAttribute("scrollRestoration", historyScrollRestoration, historySetScrollRestoration),
    jsAttribute("state", historyState),
    jsOperation("go", 0, historyGo<0>),
    jsOperation("back", 0, historyGo<-1>),
    jsOperation("forward", 0, historyGo<1>),
    jsOperation("pushState", 2, historyPushState<PrHtmlHistoryHandling_Push>),
    jsOperation("replaceState", 2, historyPushState<PrHtmlHistoryHandling_Replace>),
};

constexpr PrJsMember kPopStateEventMembers[] = {
    jsAttribute("state", popStateState),
    jsAttribute("hasUAVisualTransition", popStateTransition),
};

constexpr PrJsMember kHashChangeEventMembers[] = {
    jsAttribute("oldURL", hashChangeUrl<prHtmlHashChangeEventOldUrl>),
    jsAttribute("newURL", hashChangeUrl<prHtmlHashChangeEventNewUrl>),
};

constexpr PrJsMember kPageTransitionEventMembers[] = {jsAttribute("persisted", pageTransitionPersisted)};

constexpr PrJsMember kBeforeUnloadEventMembers[] = {
    jsAttribute("returnValue", beforeUnloadReturnValue, beforeUnloadSetReturnValue),
};

constexpr PrJsMember kNavigatorMembers[] = {
    jsAttribute("appCodeName", navigatorFixed<"Mozilla">),
    jsAttribute("appName", navigatorFixed<"Netscape">),
    jsAttribute("appVersion", navigatorAppVersion),
    jsAttribute("platform", navigatorString<prHtmlNavigatorPlatform>),
    jsAttribute("product", navigatorFixed<"Gecko">),
    jsAttribute("productSub", navigatorString<prHtmlNavigatorProductSub>),
    jsAttribute("userAgent", navigatorString<prHtmlNavigatorUserAgent>),
    jsAttribute("vendor", navigatorString<prHtmlNavigatorVendor>),
    jsAttribute("vendorSub", navigatorFixed<"">),
    jsAttribute("language", navigatorLanguage),
    jsAttribute("languages", navigatorLanguages),
    jsAttribute("onLine", navigatorFlag<true>),
    jsAttribute("userActivation", navigatorView<&kUserActivationClass, kInternalUserActivation>),
    jsAttribute("cookieEnabled", navigatorFlag<true>),
    jsAttribute("plugins", navigatorView<&kPluginArrayClass, kInternalPlugins>),
    jsAttribute("mimeTypes", navigatorView<&kMimeTypeArrayClass, kInternalMimeTypes>),
    jsAttribute("pdfViewerEnabled", navigatorFlag<true>),
    jsAttribute("webdriver", navigatorFlag<false>),
    jsOperation("javaEnabled", 0, navigatorJavaEnabled),
    jsAttribute("hardwareConcurrency", navigatorHardwareConcurrency),
    jsAttribute("maxTouchPoints", navigatorMaxTouchPoints),
    jsOperation("sendBeacon", 1, navigatorSendBeacon),
    jsAttribute("preferences", navigatorView<&kPreferenceManagerClass, kInternalPreferences>, nullptr,
        PrJsMemberFlag_SecureContext),
};

constexpr PrJsMember kPluginArrayMembers[] = {
    jsOperation("refresh", 0, pluginArrayRefresh),
    jsAttribute("length", pdfViewerLength<&kPluginArrayClass, true>),
    jsOperation("item", 1, pdfViewerItem<&kPluginArrayClass, true>),
    jsOperation("namedItem", 1, pdfViewerNamedItem<&kPluginArrayClass, true>),
};

constexpr PrJsMember kMimeTypeArrayMembers[] = {
    jsAttribute("length", pdfViewerLength<&kMimeTypeArrayClass, false>),
    jsOperation("item", 1, pdfViewerItem<&kMimeTypeArrayClass, false>),
    jsOperation("namedItem", 1, pdfViewerNamedItem<&kMimeTypeArrayClass, false>),
};

constexpr PrJsMember kPluginMembers[] = {
    jsAttribute("name", pdfViewerName<true>),
    jsAttribute("description", pdfViewerFixed<&kPluginClass, "Portable Document Format">),
    jsAttribute("filename", pdfViewerFixed<&kPluginClass, "internal-pdf-viewer">),
    jsAttribute("length", pdfViewerLength<&kPluginClass, false>),
    jsOperation("item", 1, pdfViewerItem<&kPluginClass, false>),
    jsOperation("namedItem", 1, pdfViewerNamedItem<&kPluginClass, false>),
};

constexpr PrJsMember kMimeTypeMembers[] = {
    jsAttribute("type", pdfViewerName<false>),
    jsAttribute("description", pdfViewerFixed<&kMimeTypeClass, "Portable Document Format">),
    jsAttribute("suffixes", pdfViewerFixed<&kMimeTypeClass, "pdf">),
    jsAttribute("enabledPlugin", mimeTypeEnabledPlugin),
};

constexpr PrJsMember kUserActivationMembers[] = {
    jsAttribute("hasBeenActive", userActivation<prHtmlWindowHasStickyActivation>),
    jsAttribute("isActive", userActivation<prHtmlWindowHasTransientActivation>),
};

constexpr PrJsMember kPreferenceManagerMembers[] = {
    jsAttribute("colorScheme", preference<PrHtmlPreference_ColorScheme>),
    jsAttribute("contrast", preference<PrHtmlPreference_Contrast>),
    jsAttribute("reducedMotion", preference<PrHtmlPreference_ReducedMotion>),
    jsAttribute("reducedTransparency", preference<PrHtmlPreference_ReducedTransparency>),
    jsAttribute("reducedData", preference<PrHtmlPreference_ReducedData>),
};

constexpr PrJsMember kPreferenceObjectMembers[] = {
    jsAttribute("override", preferenceOverride),
    jsAttribute("value", preferenceValue),
    jsAttribute("validValues", preferenceValidValues),
    jsOperation("clearOverride", 0, preferenceClearOverride),
    jsOperation("requestOverride", 1, preferenceRequestOverride, PrJsMemberFlag_ReturnsPromise),
};

// html/#dom-barprop-visible: whether the window's browsing context shows that part of the browser's UI, which a popup
// does not (html/#is-popup).
bool barPropVisible(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrHtmlWindow* window = thisViewWindow(call, &kBarPropClass);
    return window != nullptr && prJsCallReturn(call, prJsBool(!prHtmlWindowIsPopup(window)));
}

constexpr PrJsMember kBarPropMembers[] = {jsAttribute("visible", barPropVisible)};

constexpr PrJsMember kScreenMembers[] = {
    jsAttribute("availWidth", screenMeasure<prHtmlWindowScreenWidth>),
    jsAttribute("availHeight", screenMeasure<prHtmlWindowScreenHeight>),
    jsAttribute("width", screenMeasure<prHtmlWindowScreenWidth>),
    jsAttribute("height", screenMeasure<prHtmlWindowScreenHeight>),
    jsAttribute("colorDepth", screenMeasure<prHtmlWindowScreenColorDepth>),
    jsAttribute("pixelDepth", screenMeasure<prHtmlWindowScreenColorDepth>),
    jsAttribute("orientation", screenOrientation),
};

constexpr PrJsMember kScreenOrientationMembers[] = {
    jsOperation("lock", 1, orientationLock, PrJsMemberFlag_ReturnsPromise),
    jsOperation("unlock", 0, orientationUnlock),
    jsAttribute("type", orientationType),
    jsAttribute("angle", orientationAngle),
};

constexpr PrJsMember kCryptoMembers[] = {
    jsOperation("getRandomValues", 1, cryptoGetRandomValues),
    jsOperation("randomUUID", 0, cryptoRandomUuid, PrJsMemberFlag_SecureContext),
};

constexpr PrJsMember kStorageMembers[] = {
    jsAttribute("length", storageLength),
    jsOperation("key", 1, storageKey),
    jsOperation("getItem", 1, storageGetItem),
    jsOperation("setItem", 2, storageSetItem),
    jsOperation("removeItem", 1, storageRemoveItem),
    jsOperation("clear", 0, storageClear),
};

constexpr PrJsMember kWindowMembers[] = {
    jsUnforgeableAttribute("location", windowLocation, jsPutForwards<windowLocation, "href">,
        PrJsMemberFlag_CrossOrigin | PrJsMemberFlag_CrossOriginSetter),
    jsAttribute("history", windowView<&kHistoryClass, kHtmlJsWindowHistory>),
    jsAttribute("navigator", windowView<&kNavigatorClass, kHtmlJsWindowNavigator>),
    // clientInformation (html/#dom-clientinformation): the navigator, [Replaceable].
    jsAttribute("clientInformation", windowView<&kNavigatorClass, kHtmlJsWindowNavigator>,
        htmlJsReplaceable<"clientInformation">),
    jsAttribute("screen", windowView<&kScreenClass, kHtmlJsWindowScreen>),
    // The [Replaceable] BarProp attributes (html/#browser-interface-elements), one view each.
    jsAttribute("locationbar", windowView<&kBarPropClass, kHtmlJsWindowBars>, htmlJsReplaceable<"locationbar">),
    jsAttribute("menubar", windowView<&kBarPropClass, kHtmlJsWindowBars + 1>, htmlJsReplaceable<"menubar">),
    jsAttribute("personalbar", windowView<&kBarPropClass, kHtmlJsWindowBars + 2>, htmlJsReplaceable<"personalbar">),
    jsAttribute("scrollbars", windowView<&kBarPropClass, kHtmlJsWindowBars + 3>, htmlJsReplaceable<"scrollbars">),
    jsAttribute("statusbar", windowView<&kBarPropClass, kHtmlJsWindowBars + 4>, htmlJsReplaceable<"statusbar">),
    jsAttribute("toolbar", windowView<&kBarPropClass, kHtmlJsWindowBars + 5>, htmlJsReplaceable<"toolbar">),
    jsAttribute("crypto", windowView<&kCryptoClass, kHtmlJsWindowCrypto>),
    jsAttribute("localStorage", windowStorage<PrHtmlStorageKind_Local, kHtmlJsWindowLocalStorage>),
    jsAttribute("sessionStorage", windowStorage<PrHtmlStorageKind_Session, kHtmlJsWindowSessionStorage>),
    jsAttribute("name", windowName, windowSetName),
    jsAttribute("closed", windowClosed, nullptr, PrJsMemberFlag_CrossOrigin),
    jsAttribute("length", windowLength, htmlJsReplaceable<"length">, PrJsMemberFlag_CrossOrigin),
    jsAttribute("origin", windowOrigin, htmlJsReplaceable<"origin">),
    jsAttribute("isSecureContext", windowFlag<prHtmlWindowIsSecureContext>),
    jsAttribute("crossOriginIsolated", windowFlag<prHtmlWindowIsCrossOriginIsolated>),
    jsAttribute("innerWidth", viewportMeasure<int32_t, prHtmlWindowInnerWidth>, htmlJsReplaceable<"innerWidth">),
    jsAttribute("innerHeight", viewportMeasure<int32_t, prHtmlWindowInnerHeight>, htmlJsReplaceable<"innerHeight">),
    jsAttribute("scrollX", viewportMeasure<double, prHtmlWindowScrollX>, htmlJsReplaceable<"scrollX">),
    jsAttribute("scrollY", viewportMeasure<double, prHtmlWindowScrollY>, htmlJsReplaceable<"scrollY">),
    jsAttribute("pageXOffset", viewportMeasure<double, prHtmlWindowScrollX>, htmlJsReplaceable<"pageXOffset">),
    jsAttribute("pageYOffset", viewportMeasure<double, prHtmlWindowScrollY>, htmlJsReplaceable<"pageYOffset">),
    jsAttribute("devicePixelRatio", viewportMeasure<double, prHtmlWindowDevicePixelRatio>,
        htmlJsReplaceable<"devicePixelRatio">),
};

constexpr PrJsMember kDocumentMembers[] = {
    jsUnforgeableAttribute("location", documentLocation, jsPutForwards<documentLocation, "href">),
};

template <size_t Count>
constexpr PrJsClassDesc viewDesc(const PrJsHostClass* hostClass, const PrJsMember (&members)[Count],
        PrJsClassFlags flags = 0) {
    return {
        .name = hostClass->name,
        .hostClass = hostClass,
        .members = members,
        .memberCount = uint32_t(Count),
        .flags = flags,
    };
}

constexpr PrJsClassDesc kInterfaces[] = {
    viewDesc(&kLocationClass, kLocationMembers),
    viewDesc(&kHistoryClass, kHistoryMembers),
    viewDesc(&kNavigatorClass, kNavigatorMembers),
    viewDesc(&kPluginArrayClass, kPluginArrayMembers),
    viewDesc(&kMimeTypeArrayClass, kMimeTypeArrayMembers),
    viewDesc(&kPluginClass, kPluginMembers),
    viewDesc(&kMimeTypeClass, kMimeTypeMembers),
    viewDesc(&kUserActivationClass, kUserActivationMembers),
    viewDesc(&kPreferenceManagerClass, kPreferenceManagerMembers, PrJsClassFlag_SecureContext),
    viewDesc(&kScreenClass, kScreenMembers),
    viewDesc(&kBarPropClass, kBarPropMembers),
    viewDesc(&kCryptoClass, kCryptoMembers),
    viewDesc(&kStorageClass, kStorageMembers),
};

} // namespace

bool htmlJsLocationStatus(PrJsRealm* realm, PrStatus status) {
    if (status == PrStatus_Ok)
        return true;
    PrStringView name = "NotSupportedError";
    if (status == PrStatus_Syntax)
        name = "SyntaxError";
    else if (status == PrStatus_NotAllowed)
        name = "SecurityError";
    return prWebIdlJsThrow(realm, name, "The location cannot be set to the URL");
}

void htmlJsDefineWindowMembers(HtmlJsRealm* realm) {
    PrJsRealm* jsRealm = realm->realm;
    HtmlJsEngine* engine = realm->engine;
    for (const PrJsClassDesc& interface : kInterfaces)
        prJsRealmDefineClass(jsRealm, &interface, realm);
    const PrJsClassDesc derived[] = {
        {
            .name = "PopStateEvent",
            .parent = "Event",
            .hostClass = &engine->classes[HtmlJsClass_PopStateEvent],
            .constructor = popStateConstruct,
            .length = 1,
            .members = kPopStateEventMembers,
            .memberCount = countOf(kPopStateEventMembers),
        },
        {
            .name = "HashChangeEvent",
            .parent = "Event",
            .hostClass = &engine->classes[HtmlJsClass_HashChangeEvent],
            .constructor = hashChangeConstruct,
            .length = 1,
            .members = kHashChangeEventMembers,
            .memberCount = countOf(kHashChangeEventMembers),
        },
        {
            .name = "PageTransitionEvent",
            .parent = "Event",
            .hostClass = &engine->classes[HtmlJsClass_PageTransitionEvent],
            .constructor = pageTransitionConstruct,
            .length = 1,
            .members = kPageTransitionEventMembers,
            .memberCount = countOf(kPageTransitionEventMembers),
        },
        {
            .name = "BeforeUnloadEvent",
            .parent = "Event",
            .hostClass = &engine->classes[HtmlJsClass_BeforeUnloadEvent],
            .members = kBeforeUnloadEventMembers,
            .memberCount = countOf(kBeforeUnloadEventMembers),
        },
        {
            .name = "ScreenOrientation",
            .parent = "EventTarget",
            .hostClass = &engine->classes[HtmlJsClass_ScreenOrientation],
            .members = kScreenOrientationMembers,
            .memberCount = countOf(kScreenOrientationMembers),
        },
        {
            .name = "PreferenceObject",
            .parent = "EventTarget",
            .hostClass = &engine->classes[HtmlJsClass_PreferenceObject],
            .members = kPreferenceObjectMembers,
            .memberCount = countOf(kPreferenceObjectMembers),
            .flags = PrJsClassFlag_SecureContext,
        },
    };
    for (const PrJsClassDesc& interface : derived)
        prJsRealmDefineClass(jsRealm, &interface, realm);
    const PrDomEventHandler change[] = {PrDomEventHandler_onchange};
    prDomJsDefineEventHandlers(realm->dom, "ScreenOrientation", change, countOf(change));
    prDomJsDefineEventHandlers(realm->dom, "PreferenceObject", change, countOf(change));
    jsExtendClass(jsRealm, "Window", kWindowMembers, realm);
    jsExtendClass(jsRealm, "Document", kDocumentMembers, realm);
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
