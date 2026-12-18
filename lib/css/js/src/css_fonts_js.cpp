// The font loading interfaces of CSS in lib/js (css_fonts_js.h). A face's wrapper keeps its [[FontStatusPromise]],
// which it has from the start, settled once the face loads or fails. A face lives for script while it loads through a
// document (css-font-loading-3/#font-face-load), so the promise settles whoever holds it. A set's wrapper lives as long
// as its document, and keeps its [[ReadyPromise]] and its backing set (webidl/#dfn-set-entries), which holds the
// wrappers of the faces in the set.

#include "css/js/src/css_fonts_js.h"

#include "pr/count_of.h"
#include "pr/dom_js.h"
#include "pr/dom_js_binding.h"
#include "pr/js_binding.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/webidl_js.h"

#include "css/js/src/css_js_lifetime.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace pr;

namespace {

// The internal values of a face's wrapper, a set's wrapper and a load event's wrapper.
constexpr uint32_t kInternalStatusPromise = 0;  // FontFace's [[FontStatusPromise]]
constexpr uint32_t kInternalReady = 0;          // FontFaceSet's [[ReadyPromise]]
constexpr uint32_t kInternalReadyPending = 1;   // true while the set's [[ReadyPromise]] is pending
constexpr uint32_t kInternalSetBacking = 2;     // FontFaceSet's backing set
constexpr uint32_t kInternalFontFaces = 0;      // FontFaceSetLoadEvent's [SameObject] fontfaces

PrCssJs* bindingOf(void* PR_NULLABLE context) {
    return static_cast<PrCssJs*>(context);
}

bool typeError(PrJsRealm* realm, PrStringView message) {
    return prJsThrowError(realm, PrJsErrorKind_TypeError, message);
}

// A string that the caller owns, as a value, which releases the string.
PrJsValue takeString(PrJsRealm* realm, PrRawString text) {
    PrJsValue value = prJsString(prJsRealmHeap(realm), prRawStringView(&text));
    prRawStringReset(&text);
    return value;
}

// ---------------------------------------------------------------------------------------------------------------------
// FontFace (css-font-loading-3/#fontface-interface)

PrCssFontFace* faceOf(void* handle) {
    return static_cast<PrCssFontFace*>(handle);
}

// A face lives for script while it loads, since the load settles its promise.
bool faceHeld(const void* root, uint32_t wrappers, const PrJsHeap* heap) {
    (void)wrappers;
    (void)heap;
    return prCssFontFaceStatus(static_cast<const PrCssFontFace*>(root)) == PrCssFontFaceStatus_Loading;
}

constexpr PrJsOpaqueRootKind kFaceRoot = {.heldFn = faceHeld};

constexpr PrJsHostClass kFontFaceClass = {
    .name = "FontFace",
    .retainFn = [](void* handle) { prCssFontFaceRetain(faceOf(handle)); },
    .releaseFn = [](void* handle) { prCssFontFaceRelease(faceOf(handle)); },
    .rootKind = &kFaceRoot,
};

// Settles the face's promise, in the wrapper's realm, if its status is Loaded or Error: it resolves with the face, or
// rejects with a SyntaxError for a face that did not parse, or a NetworkError for one whose font did not load. A
// settled promise stays as it is.
void settleFace(PrJsObject* wrapper, PrCssFontFace* face) {
    PrJsRealm* realm = prJsWrapperRealm(wrapper);
    PR_ASSERT(realm != nullptr);
    PrCssFontFaceStatus status = prCssFontFaceStatus(face);
    PrJsObject* promise = prJsValueObject(prJsWrapperInternal(wrapper, kInternalStatusPromise));
    if (status == PrCssFontFaceStatus_Loaded) {
        prJsPromiseResolve(realm, promise, prJsObjectValue(wrapper));
    } else if (status == PrCssFontFaceStatus_Error) {
        PrStringView name = prCssFontFaceFailedToParse(face) ? "SyntaxError" : "NetworkError";
        prJsPromiseReject(realm, promise, prWebIdlJsDomException(realm, name, ""));
    }
}

// The face's wrapper, in the current scope, which has its promise, of the wrapper's realm, from the start. The promise
// is a property that script may never read, as a face whose source does not parse rejects it at once, so its rejection
// is not reported as unhandled (webidl/#mark-a-promise-as-handled).
PrJsObject* faceWrapper(PrJsRealm* realm, PrCssFontFace* face) {
    PrJsObject* wrapper = prJsWrap(realm, &kFontFaceClass, face);
    if (prJsValueIsUndefined(prJsWrapperInternal(wrapper, kInternalStatusPromise))) {
        PrJsRealm* home = prJsWrapperRealm(wrapper);
        PR_ASSERT(home != nullptr);
        PrJsObject* promise = prJsObjectCreatePromise(home);
        prJsPromiseMarkHandled(promise);
        prJsWrapperSetInternal(wrapper, kInternalStatusPromise, prJsObjectValue(promise));
        settleFace(wrapper, face);
    }
    return wrapper;
}

PrCssFontFace* PR_NULLABLE thisFace(PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kFontFaceClass);
    return handle != nullptr ? faceOf(handle) : nullptr;
}

// The face of a FontFace argument. Throws a TypeError for anything else.
PrCssFontFace* PR_NULLABLE faceArgument(PrJsRealm* realm, PrJsValue value) {
    void* handle = prJsValueHandle(value, &kFontFaceClass);
    if (handle == nullptr)
        typeError(realm, "Expected a FontFace");
    return handle != nullptr ? faceOf(handle) : nullptr;
}

// FontFaceSet's class and FontFaceSetLoadEvent's, an EventTarget and an Event whose wrappers the DOM's binding makes,
// which asks the binding for their class.
constexpr PrJsHostClass kFontFaceSetClass =
    jsDerivedClass(kDomJsEventTargetClass, &kDomJsEventTargetClass, "FontFaceSet");

constexpr PrJsHostClass kLoadEventClass = jsDerivedClass(kDomJsEventClass, &kDomJsEventClass, "FontFaceSetLoadEvent");

// ---------------------------------------------------------------------------------------------------------------------
// The document's notifications

void faceStatusChanged(void* PR_NULLABLE context, PrDomDocument* document, PrCssFontFace* face);
void setStatusChanged(void* PR_NULLABLE context, PrDomDocument* document, PrCssFontFaceSet* set);

// Makes the notifications about the fonts of `document` reach the wrappers of the binding's heap, which a load through
// the document or its set can change.
void observeFonts(PrCssJs* binding, PrDomDocument* document) {
    const PrCssFontCallback callback = {
        .faceStatus = faceStatusChanged,
        .setStatus = setStatusChanged,
        .context = cssJsLinkRetain(binding),
        .releaseFn = cssJsLinkRelease,
    };
    prCssDocumentSetFontCallback(document, &callback);
}

// A face that loads or fails settles its promise. A face without a wrapper has none yet, which its wrapper makes
// settled.
void faceStatusChanged(void* PR_NULLABLE context, PrDomDocument* document, PrCssFontFace* face) {
    (void)document;
    PrJsHeap* heap = cssJsLinkHeap(context);
    if (heap == nullptr)
        return;
    uint32_t scope = prJsScopeBegin(heap);
    if (PrJsObject* wrapper = prJsWrapperFind(heap, &kFontFaceClass, face))
        settleFace(wrapper, face);
    prJsScopeEnd(heap, scope);
}

// Gives the set's wrapper a new [[ReadyPromise]] of the wrapper's realm, which is pending while the set is loading.
PrJsValue replaceReady(PrJsObject* wrapper, PrCssFontFaceSet* set) {
    PrJsRealm* realm = prJsWrapperRealm(wrapper);
    PR_ASSERT(realm != nullptr);
    PrJsObject* ready = prJsObjectCreatePromise(realm);
    bool loaded = prCssFontFaceSetStatus(set) == PrCssFontFaceSetLoadStatus_Loaded;
    if (loaded)
        prJsPromiseResolve(realm, ready, prJsObjectValue(wrapper));
    prJsWrapperSetInternal(wrapper, kInternalReady, prJsObjectValue(ready));
    prJsWrapperSetInternal(wrapper, kInternalReadyPending, prJsBool(!loaded));
    return prJsObjectValue(ready);
}

// css-font-loading-3/#fontfaceset-pending-on-the-environment. When the set switches to loading, a fulfilled ready
// promise is replaced with a new pending one. When it switches to loaded, the pending promise resolves with the set.
void setStatusChanged(void* PR_NULLABLE context, PrDomDocument* document, PrCssFontFaceSet* set) {
    (void)document;
    PrJsHeap* heap = cssJsLinkHeap(context);
    // A set without a wrapper has no ready promise yet, which its first read makes as the set's status says.
    PrJsObject* wrapper = heap != nullptr ? prDomJsTargetWrapper(prCssFontFaceSetAsEventTarget(set)) : nullptr;
    if (wrapper == nullptr)
        return;
    uint32_t scope = prJsScopeBegin(heap);
    prJsScopeKeep(heap, prJsObjectValue(wrapper));
    PrJsValue ready = prJsWrapperInternal(wrapper, kInternalReady);
    bool pending = prJsValueToBoolean(prJsWrapperInternal(wrapper, kInternalReadyPending));
    if (prCssFontFaceSetStatus(set) == PrCssFontFaceSetLoadStatus_Loading) {
        if (!pending && !prJsValueIsUndefined(ready))
            replaceReady(wrapper, set);
    } else if (pending) {
        prJsWrapperSetInternal(wrapper, kInternalReadyPending, prJsBool(false));
        prJsPromiseResolve(prJsWrapperRealm(wrapper), prJsValueObject(ready), prJsObjectValue(wrapper));
    }
    prJsScopeEnd(heap, scope);
}

// ---------------------------------------------------------------------------------------------------------------------
// FontFace's members

// The members of FontFaceDescriptors in lexicographic order, in which a dictionary is read (webidl/#js-dictionary), and
// the descriptor that each sets. width and stretch both set font-width, and width is last.
struct DescriptorMember {
    PrStringView name;
    PrCssFontFaceDescriptor descriptor;
};

constexpr DescriptorMember kDescriptorMembers[] = {
    {"ascentOverride", PrCssFontFaceDescriptor_AscentOverride},
    {"descentOverride", PrCssFontFaceDescriptor_DescentOverride},
    {"display", PrCssFontFaceDescriptor_Display},
    {"featureSettings", PrCssFontFaceDescriptor_FeatureSettings},
    {"lineGapOverride", PrCssFontFaceDescriptor_LineGapOverride},
    {"stretch", PrCssFontFaceDescriptor_Stretch},
    {"style", PrCssFontFaceDescriptor_Style},
    {"unicodeRange", PrCssFontFaceDescriptor_UnicodeRange},
    {"variationSettings", PrCssFontFaceDescriptor_VariationSettings},
    {"weight", PrCssFontFaceDescriptor_Weight},
    {"width", PrCssFontFaceDescriptor_Stretch},
};

// css-font-loading-3/#font-face-constructor: FontFace(family, source, descriptors), whose source is a DOMString or a
// BufferSource. The bytes of a BufferSource are copied before the descriptors are read, since reading them runs script.
bool fontFaceConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "FontFace's constructor must be called with new");
    if (prJsCallArgCount(call) < 2)
        return typeError(realm, "FontFace's constructor takes a family and a source");
    PrStringView family = {};
    PrStringView source = {};
    PrByteView bytes = {};
    RawArray<uint8_t> data = {};
    if (!prJsValueToString(realm, prJsCallArg(call, 0), &family))
        return false;
    bool binary = false;
    if (!webIdlJsUnionBufferSource(realm, prJsCallArg(call, 1), &bytes, &binary))
        return false;
    if (binary)
        data.append(bytes.data, uint32_t(bytes.size));
    else if (!prJsValueToString(realm, prJsCallArg(call, 1), &source))
        return false;
    PrStringView descriptors[PrCssFontFaceDescriptor_Count - 1] = {};
    PrJsValue dictionary = prJsCallArg(call, 2);
    bool ok = true;
    if (!prJsValueIsUndefined(dictionary) && !prJsValueIsNull(dictionary)) {
        if (prJsValueObject(dictionary) == nullptr)
            ok = typeError(realm, "The descriptors are not a dictionary");
        for (uint32_t i = 0; ok && i < countOf(kDescriptorMembers); ++i) {
            PrJsValue value = prJsUndefined();
            ok = prJsValueProperty(realm, dictionary, kDescriptorMembers[i].name, &value) &&
                (prJsValueIsUndefined(value) ||
                    prJsValueToString(realm, value, &descriptors[kDescriptorMembers[i].descriptor - 1]));
        }
    }
    PrCssFontFace* face = nullptr;
    if (ok && binary) {
        face = prCssFontFaceCreateFromData(prDomJsGlobalDocument(binding->dom), family, {data.data, data.count},
            descriptors);
    } else if (ok) {
        face = prCssFontFaceCreate(family, source, descriptors);
    }
    data.reset();
    if (face == nullptr)
        return false;
    PrJsObject* wrapper = faceWrapper(realm, face);
    prCssFontFaceRelease(face);
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

// A descriptor's attribute, by `Descriptor`, whose setter throws a SyntaxError for a value that the descriptor does not
// accept.
template <PrCssFontFaceDescriptor Descriptor>
bool faceDescriptorGet(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssFontFace* face = thisFace(call);
    return face != nullptr &&
        prJsCallReturn(call, takeString(prJsCallRealm(call), prCssFontFaceDescriptor(face, Descriptor)));
}

template <PrCssFontFaceDescriptor Descriptor>
bool faceDescriptorSet(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrCssFontFace* face = thisFace(call);
    PrStringView value = {};
    if (face == nullptr || !prJsValueToString(realm, prJsCallArg(call, 0), &value))
        return false;
    if (prCssFontFaceSetDescriptor(face, Descriptor, value) != PrStatus_Ok)
        return prWebIdlJsThrow(realm, "SyntaxError", "The value is not one of the descriptor's");
    return true;
}

// css-font-loading-3/#enumdef-fontfaceloadstatus, by PrCssFontFaceStatus.
constexpr PrStringView kFaceStatuses[] = {"unloaded", "loading", "loaded", "error"};

bool faceStatus(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssFontFace* face = thisFace(call);
    return face != nullptr &&
        prJsCallReturn(call, prJsString(prJsRealmHeap(prJsCallRealm(call)), kFaceStatuses[prCssFontFaceStatus(face)]));
}

bool faceLoaded(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssFontFace* face = thisFace(call);
    if (face == nullptr)
        return false;
    return prJsCallReturn(call, prJsWrapperInternal(faceWrapper(prJsCallRealm(call), face), kInternalStatusPromise));
}

// css-font-loading-3/#dom-fontface-load: loads the face through the global's document, which settles the promise that
// it returns.
bool faceLoad(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrJsRealm* realm = prJsCallRealm(call);
    PrCssFontFace* face = thisFace(call);
    if (face == nullptr)
        return false;
    PrDomDocument* document = prDomJsGlobalDocument(binding->dom);
    if (document == nullptr)
        return typeError(realm, "The global has no document");
    observeFonts(binding, document);
    prCssFontFaceLoad(face, document);
    PrJsObject* wrapper = faceWrapper(realm, face);
    settleFace(wrapper, face);
    return prJsCallReturn(call, prJsWrapperInternal(wrapper, kInternalStatusPromise));
}

// ---------------------------------------------------------------------------------------------------------------------
// FontFaceSet (css-font-loading-3/#fontfaceset), a setlike<FontFace>

PrCssFontFaceSet* PR_NULLABLE thisSet(PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kFontFaceSetClass);
    return handle != nullptr ? prCssFontFaceSetQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
}

// The set's backing set, which holds the wrappers of its faces: the CSS-connected faces of the document's style sheets,
// which change as the sheets do, and the faces added to it.
PrJsObject* setSync(PrJsRealm* realm, PrJsObject* wrapper, PrCssFontFaceSet* set) {
    PrJsObject* backing = jsBacking(wrapper, kInternalSetBacking, false);
    RawArray<PrJsValue> faces = {};
    for (uint32_t i = 0; i < prCssFontFaceSetSize(set); ++i)
        faces.push(prJsObjectValue(faceWrapper(realm, prCssFontFaceSetAt(set, i))));
    prJsCollectionAssign(backing, faces.data, nullptr, faces.count);
    faces.reset();
    return backing;
}

PrJsObject* PR_NULLABLE setBacking(void* PR_NULLABLE, PrJsCall* call) {
    PrCssFontFaceSet* set = thisSet(call);
    if (set == nullptr)
        return nullptr;
    return setSync(prJsCallRealm(call), prJsCallThisWrapper(call), set);
}

// The set's wrapper is a FontFaceSet.
const PrJsHostClass* PR_NULLABLE setClassOf(void* PR_NULLABLE, PrDomEventTarget* target, const PrJsHostClass*) {
    return prCssFontFaceSetQuery(target) != nullptr ? &kFontFaceSetClass : nullptr;
}

// add (css-font-loading-3/#dom-fontfaceset-add), which throws an InvalidModificationError for a CSS-connected face.
bool setAdd(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrCssFontFaceSet* set = thisSet(call);
    PrCssFontFace* face = set != nullptr ? faceArgument(realm, prJsCallArg(call, 0)) : nullptr;
    if (face == nullptr)
        return false;
    if (prCssFontFaceSetAdd(set, face) != PrStatus_Ok)
        return prWebIdlJsThrow(realm, "InvalidModificationError", "The face is CSS-connected");
    setSync(realm, prJsCallThisWrapper(call), set);
    return prJsCallReturn(call, prJsCallThis(call));
}

bool setDelete(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrCssFontFaceSet* set = thisSet(call);
    PrCssFontFace* face = set != nullptr ? faceArgument(realm, prJsCallArg(call, 0)) : nullptr;
    if (face == nullptr)
        return false;
    bool deleted = prCssFontFaceSetDelete(set, face);
    setSync(realm, prJsCallThisWrapper(call), set);
    return prJsCallReturn(call, prJsBool(deleted));
}

bool setHas(void* PR_NULLABLE, PrJsCall* call) {
    PrCssFontFaceSet* set = thisSet(call);
    PrCssFontFace* face = set != nullptr ? faceArgument(prJsCallRealm(call), prJsCallArg(call, 0)) : nullptr;
    return face != nullptr && prJsCallReturn(call, prJsBool(prCssFontFaceSetHas(set, face)));
}

bool setClear(void* PR_NULLABLE, PrJsCall* call) {
    PrCssFontFaceSet* set = thisSet(call);
    if (set == nullptr)
        return false;
    prCssFontFaceSetClear(set);
    setSync(prJsCallRealm(call), prJsCallThisWrapper(call), set);
    return true;
}

bool setStatus(void* PR_NULLABLE, PrJsCall* call) {
    PrCssFontFaceSet* set = thisSet(call);
    if (set == nullptr)
        return false;
    bool loading = prCssFontFaceSetStatus(set) == PrCssFontFaceSetLoadStatus_Loading;
    return prJsCallReturn(call, prJsString(prJsRealmHeap(prJsCallRealm(call)), loading ? "loading" : "loaded"));
}

// css-font-loading-3/#dom-fontfaceset-ready
bool setReady(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssFontFaceSet* set = thisSet(call);
    if (set == nullptr)
        return false;
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    // Changes to the document may have left text that needs faces that have not started loading. The text is laid out
    // here so that the promise read waits for those faces, which a script that changes the document and then reads the
    // promise expects: the set switches to loading, which replaces a fulfilled promise.
    if (!prJsValueToBoolean(prJsWrapperInternal(wrapper, kInternalReadyPending)))
        prCssFontFaceSetRequestFonts(set);
    PrJsValue ready = prJsWrapperInternal(wrapper, kInternalReady);
    return prJsCallReturn(call, prJsValueIsUndefined(ready) ? replaceReady(wrapper, set) : ready);
}

// check (css-font-loading-3/#dom-fontfaceset-check), which throws a SyntaxError for a value that is not a font.
bool setCheck(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrCssFontFaceSet* set = thisSet(call);
    PrStringView font = {};
    if (set == nullptr || !prJsValueToString(realm, prJsCallArg(call, 0), &font))
        return false;
    bool available = false;
    if (prCssFontFaceSetCheck(set, font, &available) != PrStatus_Ok)
        return prWebIdlJsThrow(realm, "SyntaxError", "The value is not a font");
    return prJsCallReturn(call, prJsBool(available));
}

// load (css-font-loading-3/#dom-fontfaceset-load): a promise of the faces that `font` matches, fulfilled once each has
// loaded, as waiting for all of their promises fulfills one. It rejects with a SyntaxError if `font` is not a font, and
// otherwise with the error of the first face that fails.
bool setLoad(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrJsRealm* realm = prJsCallRealm(call);
    PrCssFontFaceSet* set = thisSet(call);
    PrStringView font = {};
    if (set == nullptr || !prJsValueToString(realm, prJsCallArg(call, 0), &font))
        return false;
    PrDomDocument* document = prDomJsGlobalDocument(binding->dom);
    if (document == nullptr)
        return typeError(realm, "The global has no document");
    observeFonts(binding, document);
    uint32_t count = 0;
    if (prCssFontFaceSetLoad(set, document, font, nullptr, 0, &count) != PrStatus_Ok) {
        PrJsObject* rejected = prJsObjectCreatePromise(realm);
        prJsPromiseReject(realm, rejected, prWebIdlJsDomException(realm, "SyntaxError", "The value is not a font"));
        return prJsCallReturn(call, prJsObjectValue(rejected));
    }
    RawArray<PrCssFontFace* PR_NONNULL> faces = {};
    faces.resize(count);
    prCssFontFaceSetLoad(set, document, font, faces.data, count, &count);
    RawArray<PrJsObject* PR_NONNULL> promises = {};
    for (uint32_t i = 0; i < count; ++i) {
        PrJsObject* wrapper = faceWrapper(realm, faces.data[i]);
        promises.push(prJsValueObject(prJsWrapperInternal(wrapper, kInternalStatusPromise)));
    }
    faces.reset();
    PrJsObject* promise = webIdlJsWaitForAll(realm, promises.data, promises.count);
    promises.reset();
    return prJsCallReturn(call, prJsObjectValue(promise));
}

// ---------------------------------------------------------------------------------------------------------------------
// FontFaceSetLoadEvent (css-font-loading-3/#fontfacesetloadevent)

PrCssFontFaceSetLoadEvent* PR_NULLABLE thisLoadEvent(PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kLoadEventClass);
    return handle != nullptr ? prCssFontFaceSetLoadEventQuery(static_cast<PrDomEvent*>(handle)) : nullptr;
}

const PrJsHostClass* PR_NULLABLE loadEventClassOf(void* PR_NULLABLE, PrDomEvent* event, const PrJsHostClass*) {
    return prCssFontFaceSetLoadEventQuery(event) != nullptr ? &kLoadEventClass : nullptr;
}

// The faces of a FontFaceSetLoadEventInit's fontfaces, a sequence<FontFace>, with the realm that reads them.
struct LoadEventFaces {
    PrJsRealm* realm;
    RawArray<PrCssFontFace* PR_NONNULL> faces;
};

// The event's constructor. The members of FontFaceSetLoadEventInit are read after those of EventInit
// (webidl/#js-dictionary).
bool loadEventConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "an event's constructor must be called with new");
    PrStringView type = {};
    PrJsValue dictionary = prJsCallArg(call, 1);
    PrCssFontFaceSetLoadEventInit init = prCssFontFaceSetLoadEventInitDefault();
    LoadEventFaces read = {.realm = realm, .faces = {}};
    PrJsValue fontfaces = prJsUndefined();
    bool ok =
        prJsValueToString(realm, prJsCallArg(call, 0), &type) && prDomJsEventInitRead(realm, dictionary, &init.event);
    if (ok && prJsValueObject(dictionary) != nullptr) {
        auto each = [](void* PR_NULLABLE data, PrJsValue value) {
            LoadEventFaces* at = static_cast<LoadEventFaces*>(data);
            PrCssFontFace* face = faceArgument(at->realm, value);
            if (face != nullptr)
                at->faces.push(face);
            return face != nullptr;
        };
        ok = prJsValueProperty(realm, dictionary, "fontfaces", &fontfaces) &&
            (prJsValueIsUndefined(fontfaces) || prJsValueSequence(realm, fontfaces, each, &read));
    }
    if (!ok) {
        read.faces.reset();
        return false;
    }
    init.fontfaces = read.faces.data;
    init.count = read.faces.count;
    PrDomEvent* event = prCssFontFaceSetLoadEventAsEvent(prCssFontFaceSetLoadEventCreate(type, &init));
    read.faces.reset();
    PrJsObject* wrapper = prJsWrap(binding->realm, &kLoadEventClass, event);
    prDomEventRelease(event);
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

// fontfaces, a FrozenArray that the wrapper keeps, so that each read gives the same array.
bool loadEventFontFaces(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssFontFaceSetLoadEvent* event = thisLoadEvent(call);
    if (event == nullptr)
        return false;
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    PrJsValue value = jsSameObject(wrapper, kInternalFontFaces, [&](PrJsRealm* home) {
        RawArray<PrCssFontFace* PR_NONNULL> faces = {};
        faces.resize(prCssFontFaceSetLoadEventFontFaces(event, nullptr, 0));
        prCssFontFaceSetLoadEventFontFaces(event, faces.data, faces.count);
        PrJsObject* array = prJsObjectCreateArray(home);
        for (uint32_t i = 0; i < faces.count; ++i)
            prJsArrayPush(array, prJsObjectValue(faceWrapper(home, faces.data[i])));
        faces.reset();
        prJsObjectFreeze(home, array);
        return prJsObjectValue(array);
    });
    return prJsCallReturn(call, value);
}

// ---------------------------------------------------------------------------------------------------------------------
// document.fonts (css-font-loading-3/#document-font-face-set)

bool documentFonts(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrDomNode* node = prDomJsNodeFromValue(prJsCallThis(call));
    PrDomDocument* document = node != nullptr ? prDomDocumentQuery(prDomNodeAsEventTarget(node)) : nullptr;
    if (document == nullptr)
        return typeError(prJsCallRealm(call), "Illegal invocation");
    observeFonts(binding, document);
    // The set is of the document's realm, whichever realm reads it.
    PrDomEventTarget* fonts = prCssFontFaceSetAsEventTarget(prCssDocumentFonts(document));
    return prJsCallReturn(call, prJsObjectValue(prDomJsWrap(cssJsDocumentBinding(binding, document)->dom, fonts)));
}

// ---------------------------------------------------------------------------------------------------------------------
// Classes

template <PrCssFontFaceDescriptor Descriptor>
constexpr PrJsMember descriptorAttribute(PrStringView name) {
    return jsAttribute(name, faceDescriptorGet<Descriptor>, faceDescriptorSet<Descriptor>);
}

constexpr PrJsMember kFontFaceMembers[] = {
    descriptorAttribute<PrCssFontFaceDescriptor_Family>("family"),
    descriptorAttribute<PrCssFontFaceDescriptor_Style>("style"),
    descriptorAttribute<PrCssFontFaceDescriptor_Weight>("weight"),
    descriptorAttribute<PrCssFontFaceDescriptor_Stretch>("stretch"),
    descriptorAttribute<PrCssFontFaceDescriptor_Stretch>("width"),
    descriptorAttribute<PrCssFontFaceDescriptor_UnicodeRange>("unicodeRange"),
    descriptorAttribute<PrCssFontFaceDescriptor_FeatureSettings>("featureSettings"),
    descriptorAttribute<PrCssFontFaceDescriptor_VariationSettings>("variationSettings"),
    descriptorAttribute<PrCssFontFaceDescriptor_Display>("display"),
    descriptorAttribute<PrCssFontFaceDescriptor_AscentOverride>("ascentOverride"),
    descriptorAttribute<PrCssFontFaceDescriptor_DescentOverride>("descentOverride"),
    descriptorAttribute<PrCssFontFaceDescriptor_LineGapOverride>("lineGapOverride"),
    jsAttribute("status", faceStatus),
    jsOperation("load", 0, faceLoad, PrJsMemberFlag_ReturnsPromise),
    jsAttribute("loaded", faceLoaded, nullptr, PrJsMemberFlag_ReturnsPromise),
};

constexpr PrJsMember kFontFaceSetMembers[] = {
    jsOperation("add", 1, setAdd),
    jsOperation("delete", 1, setDelete),
    jsOperation("has", 1, setHas),
    jsOperation("clear", 0, setClear),
    jsAttribute("ready", setReady, nullptr, PrJsMemberFlag_ReturnsPromise),
    jsAttribute("status", setStatus),
    jsOperation("load", 1, setLoad, PrJsMemberFlag_ReturnsPromise),
    jsOperation("check", 1, setCheck),
};

constexpr PrJsMember kLoadEventMembers[] = {jsAttribute("fontfaces", loadEventFontFaces)};

constexpr PrJsMember kDocumentMembers[] = {jsAttribute("fonts", documentFonts)};

constexpr PrJsClassDesc kFontFace = {
    .name = "FontFace",
    .hostClass = &kFontFaceClass,
    .constructor = fontFaceConstruct,
    .length = 2,
    .members = kFontFaceMembers,
    .memberCount = countOf(kFontFaceMembers),
};

} // namespace

void cssJsDefineFonts(PrCssJs* binding) {
    PrJsRealm* realm = binding->realm;
    prJsRealmDefineClass(realm, &kFontFace, binding);

    // FontFaceSet, an EventTarget whose wrappers the DOM's binding makes, which asks the binding for their class.
    const PrJsClassDesc set = {
        .name = "FontFaceSet",
        .parent = "EventTarget",
        .hostClass = &kFontFaceSetClass,
        .members = kFontFaceSetMembers,
        .memberCount = countOf(kFontFaceSetMembers),
    };
    prJsRealmDefineClass(realm, &set, binding);
    jsExtendCollection<setBacking>(realm, "FontFaceSet", false, binding);
    const PrDomEventHandler handlers[] = {
        PrDomEventHandler_onloading,
        PrDomEventHandler_onloadingdone,
        PrDomEventHandler_onloadingerror,
    };
    prDomJsDefineEventHandlers(binding->dom, "FontFaceSet", handlers, countOf(handlers));
    prDomJsAddTargetClassifier(binding->dom, setClassOf, nullptr);

    const PrJsClassDesc loadEvent = {
        .name = "FontFaceSetLoadEvent",
        .parent = "Event",
        .hostClass = &kLoadEventClass,
        .constructor = loadEventConstruct,
        .length = 1,
        .members = kLoadEventMembers,
        .memberCount = countOf(kLoadEventMembers),
    };
    prJsRealmDefineClass(realm, &loadEvent, binding);
    prDomJsAddEventClassifier(binding->dom, loadEventClassOf, nullptr);

    jsExtendClass(realm, "Document", kDocumentMembers, binding);
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
