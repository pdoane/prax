// The DOM's binding to lib/js. A wrapper holds one counted reference to its handle. An event target's handle is its
// PrDomEventTarget, whatever interface it implements, and a collection's is a Collection that its wrapper owns. What
// script stores for a handle that the DOM leaves to the binding, such as a signal's reason or an observer's callback,
// is an internal value of the wrapper, which makes it hold state.
//
// dom - https://dom.spec.whatwg.org/

#include "pr/dom_js.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/assert.h"
#include "pr/count_of.h"
#include "pr/dom_abort.h"
#include "pr/dom_js_binding.h"
#include "pr/dom_traversal.h"
#include "pr/float.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/webidl_js.h"
#include "pr/webidl_js_binding.h"

#include "dom/js/src/dom_geometry_js.h"

namespace pr_impl {

using namespace pr;

namespace {

// The classifiers that libraries add to a binding, which it asks in the order they were added.
template <typename Classify>
struct Classifiers {
    struct Entry {
        Classify classify;
        void* PR_NULLABLE context;
    };
    RawArray<Entry> entries;

    void add(Classify classify, void* PR_NULLABLE context) {
        entries.push({.classify = classify, .context = context});
    }

    void reset() {
        entries.reset();
    }

    // The class that the first classifier to choose one chooses, or `base`.
    template <typename T>
    const PrJsHostClass* classify(T* object, const PrJsHostClass* base) const {
        for (uint32_t i = 0; i < entries.count; ++i) {
            const Entry& entry = entries.data[i];
            if (const PrJsHostClass* chosen = entry.classify(entry.context, object, base))
                return chosen;
        }
        return base;
    }
};

// The binding of one realm, whose handle is PrDomJs.
struct DomJs {
    PrJsRealm* realm;
    PrJsHeap* heap;
    PrJsObject* objectPrototype;
    Classifiers<PrDomJsTargetClassifier> targetClassifiers;    // prDomJsAddTargetClassifier
    Classifiers<PrDomJsEventClassifier> eventClassifiers;      // prDomJsAddEventClassifier
    DomJsGeometry geometry;
    PrDomDocument* PR_NULLABLE document;           // the document that the binding was created with
    PrDomJsGlobalDocumentFn PR_NULLABLE globalDocumentFn;
    void* PR_NULLABLE globalDocumentContext;
    PrDomJsTargetValueFn PR_NULLABLE targetValueFn;
    void* PR_NULLABLE targetValueContext;
    PrDomJsDocumentRealmFn PR_NULLABLE documentRealmFn;
    void* PR_NULLABLE documentRealmContext;
    PrDomJsReportFn PR_NULLABLE reportFn;
    void* PR_NULLABLE reportContext;
    PrDomJsTimeFromClockFn timeFromClockFn;
    void* PR_NULLABLE timeFromClockContext;
};

// The key under which a realm keeps its binding (prDomJsFromRealm).
constexpr char kRealmKey = 0;

// Indices of the internal slots in wrappers (prJsWrapperInternal). Each slot holds the value named in its comment, so
// that the value lives as long as the wrapper. Slots of different interfaces may share an index.
constexpr uint32_t kInternalChildNodes = 0;     // Node.childNodes
constexpr uint32_t kInternalChildren = 1;       // ParentNode.children
constexpr uint32_t kInternalClassList = 2;      // Element.classList
constexpr uint32_t kInternalAttributes = 3;     // Element.attributes
constexpr uint32_t kInternalPart = 4;           // Element.part
constexpr uint32_t kInternalImplementation = 1; // Document.implementation
static_assert(kInternalPart < kPrDomJsInternalCount);
constexpr uint32_t kInternalReason = 0;         // AbortSignal.reason
constexpr uint32_t kInternalCallback = 0;       // the MutationObserver callback
constexpr uint32_t kInternalDetail = 0;         // CustomEvent.detail
constexpr uint32_t kInternalFilter = 0;         // NodeIterator.filter and TreeWalker.filter
constexpr uint32_t kInternalAddedNodes = 0;     // MutationRecord.addedNodes
constexpr uint32_t kInternalRemovedNodes = 1;   // MutationRecord.removedNodes
constexpr uint32_t kInternalSelectionRange = 0; // the wrapper of the Selection's current range

PrDomEventTarget* targetOf(void* handle) {
    return static_cast<PrDomEventTarget*>(handle);
}

PrDomNode* nodeOf(void* handle) {
    PrDomNode* node = prDomNodeQuery(targetOf(handle));
    PR_ASSERT(node != nullptr);
    return node;
}

PrDomNode* rootNode(const void* root) {
    return static_cast<PrDomNode*>(const_cast<void*>(root));
}

// ---------------------------------------------------------------------------------------------------------------------
// Lifetime

bool treeHeld(const void* root, uint32_t wrappers, const PrJsHeap* heap) {
    (void)wrappers;
    (void)heap;
    return prDomNodeTreeHeld(rootNode(root));
}

// A tree other than its document's own keeps its document alive, as the DOM's count does.
const void* PR_NULLABLE treeOwner(const void* root) {
    PrDomDocument* document = prDomNodeOwnerDocument(rootNode(root));
    return document != nullptr ? prDomDocumentAsNode(document) : nullptr;
}

constexpr PrJsOpaqueRootKind kTreeRoot = {.heldFn = treeHeld, .ownerFn = treeOwner};

// Returns true while the engine holds a target that is not a node for pending work, such as an event to fire
// (prDomEventTargetHeld), and for a dependent AbortSignal that hears its abort, while one of its sources lives, which a
// source does by its own root.
bool targetHeld(const void* root, uint32_t wrappers, const PrJsHeap* heap) {
    (void)wrappers;
    const PrDomEventTarget* target = static_cast<const PrDomEventTarget*>(root);
    if (prDomEventTargetHeld(target))
        return true;
    const PrDomAbortSignal* signal = prDomAbortSignalQuery(const_cast<PrDomEventTarget*>(target));
    if (signal == nullptr || !prDomAbortSignalHearsAbort(signal))
        return false;
    for (uint32_t i = 0; i < prDomAbortSignalSourceCount(signal); ++i) {
        const PrDomEventTarget* source = prDomAbortSignalAsEventTarget(prDomAbortSignalSource(signal, i));
        if (prJsHeapOpaqueRootIsLive(heap, source) || prDomEventTargetHeld(source))
            return true;
    }
    return false;
}

constexpr PrJsOpaqueRootKind kTargetRoot = {.heldFn = targetHeld};

// The callback of a listener or an event handler that script added, which holds the script function in a slot of the
// target's wrapper.
struct Listener {
    uint32_t references;
    PrJsSlot function;
    DomJs* binding;
};

void listenerInvoke(void* PR_NULLABLE context, PrDomEvent* event);
PrDomEventHandlerResult handlerInvoke(void* PR_NULLABLE context, PrDomEvent* event, PrDomEventHandlerCall how,
    PrRawString* string);

void listenerRetain(void* PR_NULLABLE context) {
    ++static_cast<Listener*>(context)->references;
}

void listenerRelease(void* PR_NULLABLE context) {
    Listener* listener = static_cast<Listener*>(context);
    if (--listener->references == 0)
        prMemoryFree(listener);
}

// A listener keeps its function, and the realm of the binding that added it, whose binding wraps what its dispatch
// gives script: another realm's script can add a listener to a target, which outlives that realm's own objects.
void visitCallback(PrJsTracer* tracer, const Listener* listener) {
    prJsTracerVisit(tracer, listener->function.value);
    prJsTracerVisitRealm(tracer, listener->binding->realm);
}

void visitListener(void* PR_NULLABLE context, const PrDomEventListener* listener) {
    if (listener->invoke == listenerInvoke)
        visitCallback(static_cast<PrJsTracer*>(context), static_cast<Listener*>(listener->context));
}

void visitHandler(void* PR_NULLABLE context, const PrDomEventHandlerCallback* handler) {
    if (handler->invoke == handlerInvoke)
        visitCallback(static_cast<PrJsTracer*>(context), static_cast<Listener*>(handler->context));
}

// A signal's wrapper lives by the signal's root, as any target's does: while work that will abort it is pending, as a
// timeout's (prDomEventTargetHold), its listeners hear the abort.
constexpr PrJsHostClass kAbortSignalClass =
    jsDerivedClass(kDomJsEventTargetClass, &kDomJsEventTargetClass, "AbortSignal");

constexpr PrJsHostClass kAttrClass = domJsNodeClass("Attr", &kDomJsNodeClass);
constexpr PrJsHostClass kCharacterDataClass = domJsNodeClass("CharacterData", &kDomJsNodeClass);
constexpr PrJsHostClass kTextClass = domJsNodeClass("Text", &kCharacterDataClass);
constexpr PrJsHostClass kCommentClass = domJsNodeClass("Comment", &kCharacterDataClass);
constexpr PrJsHostClass kDocumentTypeClass = domJsNodeClass("DocumentType", &kDomJsNodeClass);
constexpr PrJsHostClass kProcessingInstructionClass = domJsNodeClass("ProcessingInstruction", &kCharacterDataClass);
constexpr PrJsHostClass kCdataSectionClass = domJsNodeClass("CDATASection", &kTextClass);

// The class of a target's wrapper, by what it is.
const PrJsHostClass* classOf(PrDomEventTarget* target) {
    if (PrDomNode* node = prDomNodeQuery(target)) {
        switch (prDomNodeType(node)) {
            case PrDomNodeType_Document:
                return &kDomJsDocumentClass;
            case PrDomNodeType_DocumentFragment:
                return prDomShadowRootQuery(target) != nullptr ? &kDomJsShadowRootClass : &kDomJsDocumentFragmentClass;
            case PrDomNodeType_Element:
                return &kDomJsElementClass;
            case PrDomNodeType_Attribute:
                return &kAttrClass;
            case PrDomNodeType_Text:
                return &kTextClass;
            case PrDomNodeType_CdataSection:
                return &kCdataSectionClass;
            case PrDomNodeType_Comment:
                return &kCommentClass;
            case PrDomNodeType_ProcessingInstruction:
                return &kProcessingInstructionClass;
            case PrDomNodeType_DocumentType:
                return &kDocumentTypeClass;
            default:
                return &kDomJsNodeClass;
        }
    }
    return prDomAbortSignalQuery(target) != nullptr ? &kAbortSignalClass : &kDomJsEventTargetClass;
}

constexpr PrJsHostClass eventClass(PrStringView name, const PrJsHostClass* parent = &kDomJsEventClass) {
    return jsDerivedClass(kDomJsEventClass, parent, name);
}

constexpr PrJsHostClass kCustomEventClass = eventClass("CustomEvent");
constexpr PrJsHostClass kUiEventClass = eventClass("UIEvent");
constexpr PrJsHostClass kFocusEventClass = eventClass("FocusEvent", &kUiEventClass);
constexpr PrJsHostClass kMouseEventClass = eventClass("MouseEvent", &kUiEventClass);
constexpr PrJsHostClass kWheelEventClass = eventClass("WheelEvent", &kMouseEventClass);
constexpr PrJsHostClass kPointerEventClass = eventClass("PointerEvent", &kMouseEventClass);
constexpr PrJsHostClass kTouchEventClass = eventClass("TouchEvent", &kUiEventClass);
constexpr PrJsHostClass kKeyboardEventClass = eventClass("KeyboardEvent", &kUiEventClass);
constexpr PrJsHostClass kInputEventClass = eventClass("InputEvent", &kUiEventClass);
constexpr PrJsHostClass kCompositionEventClass = eventClass("CompositionEvent", &kUiEventClass);
constexpr PrJsHostClass kClipboardEventClass = eventClass("ClipboardEvent");

// The DOM's class of each kind of event, by PrDomEventKind. A kind that another library's interface describes has
// Event's, which that library's classifier replaces.
constexpr const PrJsHostClass* PR_NONNULL eventKindClass(PrDomEventKind kind) {
    switch (kind) {
        case PrDomEventKind_Custom:
            return &kCustomEventClass;
        case PrDomEventKind_Ui:
            return &kUiEventClass;
        case PrDomEventKind_Focus:
            return &kFocusEventClass;
        case PrDomEventKind_Mouse:
            return &kMouseEventClass;
        case PrDomEventKind_Wheel:
            return &kWheelEventClass;
        case PrDomEventKind_Pointer:
            return &kPointerEventClass;
        case PrDomEventKind_Touch:
            return &kTouchEventClass;
        case PrDomEventKind_Keyboard:
            return &kKeyboardEventClass;
        case PrDomEventKind_Composition:
            return &kCompositionEventClass;
        case PrDomEventKind_Input:
            return &kInputEventClass;
        case PrDomEventKind_Clipboard:
            return &kClipboardEventClass;
        default:
            return &kDomJsEventClass;
    }
}

// A clipboard event's data, which the event owns and the wrapper holds a reference to.
constexpr PrJsHostClass kDataTransferClass = {
    .name = "DataTransfer",
    .retainFn = [](void* handle) { prDomDataTransferRetain(static_cast<PrDomDataTransfer*>(handle)); },
    .releaseFn = [](void* handle) { prDomDataTransferRelease(static_cast<PrDomDataTransfer*>(handle)); },
};

// A touch, which each of its wrappers holds a reference to (touch-events/#touch-interface).
constexpr PrJsHostClass kTouchClass = {
    .name = "Touch",
    .retainFn = [](void* handle) { prDomTouchRetain(static_cast<PrDomTouch*>(handle)); },
    .releaseFn = [](void* handle) { prDomTouchRelease(static_cast<PrDomTouch*>(handle)); },
};

// A list of touches, whose indexed properties are its touches (touch-events/#touchlist-interface).
constexpr PrJsHostClass kTouchListClass = {
    .name = "TouchList",
    .retainFn = [](void* handle) { prDomTouchListRetain(static_cast<PrDomTouchList*>(handle)); },
    .releaseFn = [](void* handle) { prDomTouchListRelease(static_cast<PrDomTouchList*>(handle)); },
    .indexFn = [](PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* out) {
        PrDomTouch* touch = prDomTouchListItem(static_cast<PrDomTouchList*>(handle), index);
        if (touch == nullptr)
            return false;
        *out = prJsObjectValue(prJsWrap(realm, &kTouchClass, touch));
        return true;
    },
};

// Returns the wrapper class for an event: the class that a library chooses, or the DOM's own of its kind.
const PrJsHostClass* eventClassOf(DomJs* binding, PrDomEvent* event) {
    return binding->eventClassifiers.classify(event, eventKindClass(prDomEventKind(event)));
}

// The realm of a new wrapper of `target`: a node's is its document's wrapper's (prDomJsSetDocumentRealmFn), and any
// other target's is the binding's.
PrJsRealm* wrapperRealm(DomJs* binding, PrDomEventTarget* target) {
    PrDomNode* node = prDomNodeQuery(target);
    if (node == nullptr)
        return binding->realm;
    // A node's realm is that of the document that it was made in.
    PrDomDocument* document = prDomNodeCreationDocument(node);
    if (document != prDomDocumentQuery(target)) {
        if (PrJsObject* wrapper = prDomJsTargetWrapper(prDomDocumentAsEventTarget(document)))
            return prJsWrapperRealm(wrapper);
    }
    PrJsRealm* realm = nullptr;
    if (binding->documentRealmFn != nullptr)
        realm = binding->documentRealmFn(binding->documentRealmContext, document);
    return realm != nullptr ? realm : binding->realm;
}

// The wrapper of an event target (prDomJsWrap).
PrJsObject* wrapTarget(DomJs* binding, PrDomEventTarget* target) {
    // A wrapper that exists is in the target's slot, whatever its class, so only a new one needs its class.
    if (prDomJsTargetWrapper(target) != nullptr)
        return prJsWrap(binding->realm, &kDomJsEventTargetClass, target);
    bool heldForScript = !prDomEventTargetDropped(target);
    PR_ASSERT(heldForScript);
    prDomEventTargetSetDropped(target, false);
    return prJsWrap(wrapperRealm(binding, target), binding->targetClassifiers.classify(target, classOf(target)), target);
}

// A controller has one owner, its wrapper, and keeps its signal for script.
constexpr PrJsHostClass kAbortControllerClass = {
    .name = "AbortController",
    .releaseFn = [](void* handle) { prDomAbortControllerDestroy(static_cast<PrDomAbortController*>(handle)); },
    .traceFn = [](void* handle, PrJsTracer* tracer) {
        PrDomAbortSignal* signal = prDomAbortControllerSignal(static_cast<PrDomAbortController*>(handle));
        prJsTracerVisitHandle(tracer, &kAbortSignalClass, prDomAbortSignalAsEventTarget(signal));
    },
};

// An observer lives while a delivery is pending, and while a node that it observes lives
// (dom/#registered-observer-list).
bool observerHeld(const void* root, uint32_t wrappers, const PrJsHeap* heap) {
    (void)wrappers;
    const PrDomMutationObserver* observer = static_cast<const PrDomMutationObserver*>(root);
    if (prDomMutationObserverPending(observer))
        return true;
    for (uint32_t i = 0; i < prDomMutationObserverRegistrationCount(observer); ++i) {
        PrDomNode* tree = prDomNodeTreeRoot(prDomMutationObserverRegistrationNode(observer, i));
        if (prJsHeapOpaqueRootIsLive(heap, tree) || prDomNodeTreeHeld(tree))
            return true;
    }
    return false;
}

constexpr PrJsOpaqueRootKind kObserverRoot = {.heldFn = observerHeld};

constexpr PrJsHostClass kMutationObserverClass = {
    .name = "MutationObserver",
    .retainFn = [](void* handle) { prDomMutationObserverRetain(static_cast<PrDomMutationObserver*>(handle)); },
    .releaseFn = [](void* handle) { prDomMutationObserverRelease(static_cast<PrDomMutationObserver*>(handle)); },
    .rootKind = &kObserverRoot,
};

// The class of MutationRecord wrappers. The wrapper owns the record and keeps alive the nodes that the record names.
// The record's node lists keep their own nodes alive.
constexpr PrJsHostClass kMutationRecordClass = {
    .name = "MutationRecord",
    .releaseFn = [](void* handle) { prDomMutationRecordDestroy(static_cast<PrDomMutationRecord*>(handle)); },
    .traceFn = [](void* handle, PrJsTracer* tracer) {
        PrDomMutationRecord* record = static_cast<PrDomMutationRecord*>(handle);
        PrDomNode* const nodes[] = {
            prDomMutationRecordTarget(record), prDomMutationRecordPreviousSibling(record),
            prDomMutationRecordNextSibling(record),
        };
        for (PrDomNode* node : nodes) {
            if (node != nullptr)
                prJsTracerVisitHandle(tracer, &kDomJsNodeClass, prDomNodeAsEventTarget(node));
        }
    },
};

// A range keeps its containers for script. A live range is a Range, and a static range a StaticRange, each an
// AbstractRange.
constexpr PrJsHostClass rangeClass(PrStringView name) {
    return jsDerivedClass(kDomJsAbstractRangeClass, &kDomJsAbstractRangeClass, name);
}

constexpr PrJsHostClass kRangeClass = rangeClass("Range");
constexpr PrJsHostClass kStaticRangeClass = rangeClass("StaticRange");

PrJsObject* wrapRange(DomJs* binding, PrDomRange* range) {
    return prJsWrap(binding->realm, prDomRangeIsLive(range) ? &kRangeClass : &kStaticRangeClass, range);
}

// A document's DOMImplementation, which its wrapper owns, holding a reference to the document, and which lives by the
// document's tree. The document's wrapper keeps it as the internal value kInternalImplementation ([SameObject]).
struct Implementation {
    PrDomDocument* document;
};

Implementation* implementationOf(void* handle) {
    return static_cast<Implementation*>(handle);
}

constexpr PrJsHostClass kImplementationClass = {
    .name = "DOMImplementation",
    .releaseFn = [](void* handle) {
        prDomDocumentRelease(implementationOf(handle)->document);
        prMemoryFree(handle);
    },
    .rootFn = [](void* handle) -> PrJsOpaqueRoot {
        PrDomNode* document = prDomDocumentAsNode(implementationOf(handle)->document);
        return {.identity = prDomNodeTreeRoot(document), .kind = &kTreeRoot};
    },
};

// A NodeIterator or TreeWalker filter's context. The traversal's wrapper owns the traversal and keeps its nodes alive.
// The wrapper also holds the filter, a script value, in internal slot kInternalFilter. The filter's context points at
// the wrapper to find the filter. The wrapper outlives the traversal, so the pointer stays valid.
struct FilterContext {
    DomJs* binding;
    PrJsObject* wrapper;
};

void traversalTrace(PrJsTracer* tracer, PrDomNode* root, PrDomNode* position) {
    prJsTracerVisitHandle(tracer, &kDomJsNodeClass, prDomNodeAsEventTarget(root));
    prJsTracerVisitHandle(tracer, &kDomJsNodeClass, prDomNodeAsEventTarget(position));
}

constexpr PrJsHostClass kNodeIteratorClass = {
    .name = "NodeIterator",
    .releaseFn = [](void* handle) { prDomNodeIteratorDestroy(static_cast<PrDomNodeIterator*>(handle)); },
    .traceFn = [](void* handle, PrJsTracer* tracer) {
        PrDomNodeIterator* iterator = static_cast<PrDomNodeIterator*>(handle);
        traversalTrace(tracer, prDomNodeIteratorRoot(iterator), prDomNodeIteratorReferenceNode(iterator));
    },
};

constexpr PrJsHostClass kTreeWalkerClass = {
    .name = "TreeWalker",
    .releaseFn = [](void* handle) { prDomTreeWalkerDestroy(static_cast<PrDomTreeWalker*>(handle)); },
    .traceFn = [](void* handle, PrJsTracer* tracer) {
        PrDomTreeWalker* walker = static_cast<PrDomTreeWalker*>(handle);
        traversalTrace(tracer, prDomTreeWalkerRoot(walker), prDomTreeWalkerCurrentNode(walker));
    },
};

// A collection of a node, which its wrapper owns, and which lives by the node's tree.
enum {
    CollectionKind_NodeList,
    CollectionKind_HtmlCollection,
    CollectionKind_TokenList,
    CollectionKind_NamedNodeMap,    // an element's attributes, which the element is; its list is null
    CollectionKind_StaticNodeList,  // a snapshot of nodes, which its wrapper keeps for script
};
typedef uint8_t CollectionKind;

struct Collection {
    CollectionKind kind;
    void* list;
    PrDomNode* node;            // the node it is made from, which the list holds a reference to
    DomJs* binding;
};

Collection* collectionOf(void* handle) {
    return static_cast<Collection*>(handle);
}

constexpr PrJsHostClass kTokenListClass = domJsCollectionClass("DOMTokenList");
constexpr PrJsHostClass kNamedNodeMapClass = domJsCollectionClass("NamedNodeMap", true);

// ---------------------------------------------------------------------------------------------------------------------
// Values

// The binding that a realm keeps (prDomJsFromRealm), which every realm that has wrappers of the binding's classes has.
DomJs* realmBinding(const PrJsRealm* realm) {
    DomJs* binding = static_cast<DomJs*>(prJsRealmData(realm, &kRealmKey));
    PR_ASSERT(binding != nullptr);
    return binding;
}

DomJs* bindingOf(void* PR_NULLABLE context) {
    return static_cast<DomJs*>(context);
}

// The document of the realm's global, as the host gives it (prDomJsGlobalDocument).
PrDomDocument* PR_NULLABLE globalDocument(const DomJs* binding) {
    if (binding->globalDocumentFn != nullptr)
        return binding->globalDocumentFn(binding->globalDocumentContext);
    return binding->document;
}

// The value that script sees for a target: what the host gives for one that is not a node (prDomJsSetTargetValueFn),
// and otherwise its wrapper.
PrJsValue wrapValue(DomJs* binding, PrDomEventTarget* PR_NULLABLE target) {
    if (target == nullptr)
        return prJsNull();
    if (binding->targetValueFn != nullptr && prDomNodeQuery(target) == nullptr) {
        PrJsValue value = binding->targetValueFn(binding->targetValueContext, target);
        if (!prJsValueIsUndefined(value))
            return value;
    }
    return prJsObjectValue(wrapTarget(binding, target));
}

PrJsValue nodeValue(DomJs* binding, PrDomNode* PR_NULLABLE node) {
    return node != nullptr ? prJsObjectValue(wrapTarget(binding, prDomNodeAsEventTarget(node))) : prJsNull();
}

PrJsValue textValue(DomJs* binding, PrStringView text) {
    return prJsString(binding->heap, text);
}

// The text of a DOMString that may be null: null for the null view.
PrJsValue nullableText(DomJs* binding, PrStringView text) {
    return text.data != nullptr ? textValue(binding, text) : prJsNull();
}

// Converts an argument to a string, as a DOMString argument is (webidl/#es-DOMString).
bool argText(PrJsCall* call, uint32_t index, PrStringView* out) {
    return prJsValueToString(prJsCallRealm(call), prJsCallArg(call, index), out);
}

// The handle of `this`, of `hostClass` or a class derived from it, or null after throwing.
void* PR_NULLABLE self(PrJsCall* call, const PrJsHostClass* hostClass) {
    return prJsCallThisHandle(call, hostClass);
}

PrDomNode* PR_NULLABLE argNode(PrJsCall* call, uint32_t index) {
    void* handle = prJsValueHandle(prJsCallArg(call, index), &kDomJsNodeClass);
    if (handle == nullptr)
        prJsThrowError(prJsCallRealm(call), PrJsErrorKind_TypeError, "the argument is not a Node");
    return handle != nullptr ? nodeOf(handle) : nullptr;
}

bool boolProperty(PrJsRealm* realm, PrJsValue object, PrStringView name, bool* out, bool* given) {
    PrJsValue value = prJsUndefined();
    if (!prJsValueProperty(realm, object, name, &value))
        return false;
    if (given != nullptr)
        *given = !prJsValueIsUndefined(value);
    *out = prJsValueToBoolean(value);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// EventTarget

// The realm that reports what a callback throws (webidl/#call-a-user-objects-operation): the callback's own, or the
// binding's for a callback whose realm is gone, as a revoked proxy's is.
PrJsRealm* callbackRealm(DomJs* binding, PrJsValue callback) {
    PrJsRealm* realm = binding->realm;
    PrJsObject* object = prJsValueObject(callback);
    if (object != nullptr && !prJsFunctionRealm(binding->realm, object, &realm)) {
        prJsExceptionTake(binding->heap);
        realm = binding->realm;
    }
    return realm;
}

// Reports the exception that a callback of `realm` threw (prDomJsSetReportFn).
void reportCallbackException(DomJs* binding, PrJsRealm* realm) {
    if (binding->reportFn != nullptr)
        binding->reportFn(binding->reportContext, realm);
    else
        prJsExceptionTake(binding->heap);
}

void listenerInvoke(void* PR_NULLABLE context, PrDomEvent* event) {
    Listener* listener = static_cast<Listener*>(context);
    DomJs* binding = listener->binding;
    uint32_t scope = prJsScopeBegin(binding->heap);
    PrJsValue argument = prJsObjectValue(prJsWrap(binding->realm, eventClassOf(binding, event), event));
    PrJsValue receiver = wrapValue(binding, prDomEventCurrentTarget(event));
    // A listener that is no function is an EventListener object, whose handleEvent is read at each call and called with
    // the object as this (webidl/#call-a-user-objects-operation). An exception that a listener throws is reported, and
    // the dispatch goes on (html/#report-the-exception). The scope keeps the callback, which reading handleEvent can
    // remove from the target that traced it.
    PrJsValue callback = listener->function.value;
    prJsScopeKeep(binding->heap, callback);
    PrJsRealm* realm = callbackRealm(binding, callback);
    PrJsValue function = callback;
    bool ok = true;
    if (!prJsValueIsCallable(callback)) {
        receiver = callback;
        ok = prJsValueProperty(binding->realm, callback, "handleEvent", &function);
        if (ok && !prJsValueIsCallable(function))
            ok = prJsThrowError(binding->realm, PrJsErrorKind_TypeError, "the listener's handleEvent is not a function");
    }
    if (!ok || !prJsCall(binding->realm, function, receiver, &argument, 1, nullptr))
        reportCallbackException(binding, realm);
    prJsScopeEnd(binding->heap, scope);
}

// Calls an event handler's function with the event, as html/#the-event-handler-processing-algorithm does. A Window's
// handler of an ErrorEvent of type error receives the event's message, filename, lineno, colno and error instead. An
// OnBeforeUnloadEventHandler's value is converted to a DOMString?, which runs script for an object. An exception that
// the function or the conversion throws is reported, and the dispatch goes on. A handler that is an object but not a
// function does nothing (webidl/#invoke-a-callback-function, for [LegacyTreatNonObjectAsNull]).
PrDomEventHandlerResult handlerInvoke(void* PR_NULLABLE context, PrDomEvent* event, PrDomEventHandlerCall how,
        PrRawString* string) {
    Listener* handler = static_cast<Listener*>(context);
    DomJs* binding = handler->binding;
    PrJsRealm* realm = binding->realm;
    uint32_t scope = prJsScopeBegin(binding->heap);
    // The callback is taken first (html/#the-event-handler-processing-algorithm): reading the error's members runs
    // script, which can replace the handler and leave its function to nothing but this scope.
    PrJsValue function = handler->function.value;
    prJsScopeKeep(binding->heap, function);
    PrJsValue eventValue = prJsObjectValue(prJsWrap(realm, eventClassOf(binding, event), event));
    PrJsValue receiver = wrapValue(binding, prDomEventCurrentTarget(event));
    PrJsValue args[5] = {eventValue, prJsUndefined(), prJsUndefined(), prJsUndefined(), prJsUndefined()};
    uint32_t count = 1;
    bool ok = true;
    if (how == PrDomEventHandlerCall_Error) {
        constexpr PrStringView kMembers[] = {"message", "filename", "lineno", "colno", "error"};
        for (uint32_t i = 0; ok && i < countOf(kMembers); ++i)
            ok = prJsValueProperty(realm, eventValue, kMembers[i], &args[i]);
        count = countOf(kMembers);
    }
    PrJsValue value = prJsUndefined();
    PrDomEventHandlerResult answer = PrDomEventHandlerResult_Other;
    PrJsRealm* reporter = callbackRealm(binding, function);
    bool callable = prJsValueIsCallable(function);
    ok = ok && (!callable || prJsCall(realm, function, receiver, args, count, &value));
    if (ok && callable && how == PrDomEventHandlerCall_BeforeUnload) {
        answer = PrDomEventHandlerResult_Null;
        PrStringView text = {};
        if (!prJsValueIsNull(value) && !prJsValueIsUndefined(value)) {
            ok = prJsValueToString(realm, value, &text);
            if (ok) {
                *string = prRawStringCopy(text);
                answer = PrDomEventHandlerResult_String;
            }
        }
    } else if (ok && prJsValueIsBool(value)) {
        answer = prJsValueBool(value) ? PrDomEventHandlerResult_True : PrDomEventHandlerResult_False;
    }
    if (!ok)
        reportCallbackException(binding, reporter);
    prJsScopeEnd(binding->heap, scope);
    return answer;
}

// The callback of an event handler that calls `function`, with one reference. The target that holds the callback has a
// wrapper, whose tracing keeps the function alive.
PrDomEventHandlerCallback handlerCallback(DomJs* binding, PrJsValue function) {
    Listener* handler = allocZeroed<Listener>();
    handler->references = 1;
    handler->binding = binding;
    prJsSlotSet(binding->heap, &handler->function, function);
    return {.invoke = handlerInvoke, .context = handler, .retain = listenerRetain, .release = listenerRelease};
}

// The getter of the event handler IDL attribute `Handler`: its function, or null.
template <PrDomEventHandler Handler>
bool handlerGet(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    void* handle = self(call, &kDomJsEventTargetClass);
    if (handle == nullptr)
        return false;
    PrDomEventHandlerCallback callback = prDomEventTargetEventHandler(targetOf(handle), Handler);
    if (callback.invoke != handlerInvoke)
        return prJsCallReturn(call, prJsNull());
    return prJsCallReturn(call, static_cast<Listener*>(callback.context)->function.value);
}

// The setter, which is [LegacyTreatNonObjectAsNull] (webidl/#LegacyTreatNonObjectAsNull): any object is a callback, and
// anything else is null.
template <PrDomEventHandler Handler>
bool handlerSet(void* PR_NULLABLE context, PrJsCall* call) {
    DomJs* binding = bindingOf(context);
    void* handle = self(call, &kDomJsEventTargetClass);
    if (handle == nullptr)
        return false;
    PrJsValue function = prJsCallArg(call, 0);
    if (prJsValueObject(function) == nullptr) {
        prDomEventTargetSetEventHandler(targetOf(handle), Handler, nullptr);
        return true;
    }
    PrDomEventHandlerCallback callback = handlerCallback(binding, function);
    prDomEventTargetSetEventHandler(targetOf(handle), Handler, &callback);
    listenerRelease(callback.context);
    return true;
}

// The getter and the setter of each event handler IDL attribute, by PrDomEventHandler.
struct HandlerAccessors {
    PrJsNativeFn get;
    PrJsNativeFn set;
};

template <typename Sequence>
struct HandlerTable;

template <PrDomEventHandler... Handlers>
struct HandlerTable<IntegerSequence<PrDomEventHandler, Handlers...>> {
    static constexpr HandlerAccessors kAccessors[] = {{handlerGet<Handlers>, handlerSet<Handlers>}...};
};

using Handlers = HandlerTable<MakeIntegerSequence<PrDomEventHandler, PrDomEventHandler_Count>>;

// Defines the attribute of `handler` on the interface.
void defineEventHandler(DomJs* binding, PrStringView interface, PrDomEventHandler handler) {
    const HandlerAccessors& accessors = Handlers::kAccessors[handler];
    PrJsMember member = jsAttribute(prDomEventHandlerName(handler), accessors.get, accessors.set);
    prJsRealmExtendClass(binding->realm, interface, &member, 1, binding);
}

// The listener that a callback argument names, as addEventListener and removeEventListener read it.
PrDomEventListener listenerOf(PrJsValue callback, Listener* PR_NULLABLE context) {
    PrJsObject* function = prJsValueObject(callback);
    return {
        .invoke = listenerInvoke,
        .context = context,
        .identity = uint64_t(uintptr_t(function)),
        .retain = listenerRetain,
        .release = listenerRelease,
    };
}

// A new listener that calls `callback`, with one reference.
PrDomEventListener listenerCreate(DomJs* binding, PrJsValue callback) {
    Listener* listener = allocZeroed<Listener>();
    listener->references = 1;
    listener->binding = binding;
    prJsSlotSet(binding->heap, &listener->function, callback);
    return listenerOf(callback, listener);
}

// The capture of a listener's options: a boolean, or an object's capture (dom/#concept-flatten-options).
bool captureOf(PrJsRealm* realm, PrJsValue options, bool* out) {
    // A value that is no dictionary is the boolean that it converts to (webidl/#es-union).
    *out = prJsValueObject(options) == nullptr && prJsValueToBoolean(options);
    if (prJsValueObject(options) == nullptr)
        return true;
    return boolProperty(realm, options, "capture", out, nullptr);
}

bool addEventListener(void* PR_NULLABLE context, PrJsCall* call) {
    DomJs* binding = bindingOf(context);
    PrJsRealm* realm = prJsCallRealm(call);
    void* handle = self(call, &kDomJsEventTargetClass);
    PrJsValue callback = prJsCallArg(call, 1);
    PrStringView type = {};
    if (handle == nullptr || !argText(call, 0, &type))
        return false;
    // The options convert before the steps run, whatever the callback is (webidl/#es-dictionary).
    PrDomAddEventListenerOptions options = prDomAddEventListenerOptionsDefault(targetOf(handle), type);
    PrJsValue given = prJsCallArg(call, 2);
    bool ok = captureOf(realm, given, &options.capture);
    if (ok && prJsValueObject(given) != nullptr) {
        // A passive that the options leave out keeps the default (dom/#default-passive-value).
        bool passive = options.passive;
        bool hasPassive = false;
        PrJsValue signal = prJsUndefined();
        ok = boolProperty(realm, given, "once", &options.once, nullptr) &&
            boolProperty(realm, given, "passive", &passive, &hasPassive) && prJsValueProperty(realm, given, "signal", &signal);
        if (hasPassive)
            options.passive = passive;
        if (ok && !prJsValueIsUndefined(signal)) {
            options.signal = prDomJsAbortSignalFromValue(signal);
            if (options.signal == nullptr)
                ok = prJsThrowError(realm, PrJsErrorKind_TypeError, "the listener's signal is not an AbortSignal");
        }
    }
    if (ok && prJsValueObject(callback) != nullptr) {
        PrDomEventListener registration = listenerCreate(binding, callback);
        prDomEventTargetAddEventListener(targetOf(handle), type, &registration, &options);
        listenerRelease(registration.context);
    }
    return ok;
}

bool removeEventListener(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    void* handle = self(call, &kDomJsEventTargetClass);
    PrJsValue callback = prJsCallArg(call, 1);
    if (handle == nullptr)
        return false;
    // The options convert before the steps run, whatever the callback is (webidl/#es-dictionary).
    PrStringView type = {};
    PrDomEventListenerOptions options = prDomEventListenerOptionsDefault();
    bool ok = argText(call, 0, &type) && captureOf(prJsCallRealm(call), prJsCallArg(call, 2), &options.capture);
    if (ok && prJsValueObject(callback) != nullptr) {
        PrDomEventListener registration = listenerOf(callback, nullptr);
        prDomEventTargetRemoveEventListener(targetOf(handle), type, &registration, &options);
    }
    return ok;
}

bool dispatchEvent(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    void* handle = self(call, &kDomJsEventTargetClass);
    if (handle == nullptr)
        return false;
    void* event = prJsValueHandle(prJsCallArg(call, 0), &kDomJsEventClass);
    if (event == nullptr)
        return prJsThrowError(prJsCallRealm(call), PrJsErrorKind_TypeError, "the argument is not an Event");
    bool proceed = false;
    PrStatus status = prDomEventTargetDispatchEvent(targetOf(handle), static_cast<PrDomEvent*>(event), &proceed);
    if (status != PrStatus_Ok)
        return webIdlJsThrowStatus(call, status);
    return prJsCallReturn(call, prJsBool(proceed));
}

// ---------------------------------------------------------------------------------------------------------------------
// Event

PrDomEvent* PR_NULLABLE thisEvent(PrJsCall* call) {
    return static_cast<PrDomEvent*>(self(call, &kDomJsEventClass));
}

// Constructs an Event or, if Custom is true, a CustomEvent, whose init dictionary also has a detail
// (dom/#dom-event-event, dom/#dom-customevent-customevent).
template <bool Custom>
bool eventConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    DomJs* binding = bindingOf(context);
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "an event's constructor must be called with new");
    PrStringView type = {};
    if (!argText(call, 0, &type))
        return false;
    PrDomEventInit init = {};
    PrJsValue detail = prJsNull();
    PrJsValue dictionary = prJsCallArg(call, 1);
    bool ok = prDomJsEventInitRead(realm, dictionary, &init);
    if (ok && Custom && prJsValueObject(dictionary) != nullptr)
        ok = prJsValueProperty(realm, dictionary, "detail", &detail);
    if (ok) {
        PrDomEvent* event = nullptr;
        if (Custom)
            event = prDomCustomEventAsEvent(prDomCustomEventCreate(type, &init));
        else
            event = prDomEventCreate(type, &init);
        PrJsObject* wrapper = prJsWrap(binding->realm, eventClassOf(binding, event), event);
        if (Custom)
            prJsWrapperSetInternal(wrapper, kInternalDetail, prJsValueIsUndefined(detail) ? prJsNull() : detail);
        prJsCallReturn(call, prJsObjectValue(wrapper));
        prDomEventRelease(event);
    }
    return ok;
}

// Event.composedPath(): returns a new array of the event's path targets (dom/#dom-event-composedpath).
bool eventComposedPath(void* PR_NULLABLE context, PrJsCall* call) {
    DomJs* binding = bindingOf(context);
    PrDomEvent* event = thisEvent(call);
    if (event == nullptr)
        return false;
    uint32_t count = prDomEventComposedPath(event, nullptr, 0);
    RawArray<PrDomEventTarget*> targets{};
    targets.resize(count);
    prDomEventComposedPath(event, targets.data, count);
    PrJsObject* array = prJsObjectCreateArray(binding->realm);
    for (uint32_t i = 0; i < count; ++i)
        prJsArrayPush(array, wrapValue(binding, targets.data[i]));
    targets.reset();
    return prJsCallReturn(call, prJsObjectValue(array));
}

// CustomEvent.detail and CustomEvent.initCustomEvent() (dom/#dom-customevent-initcustomevent). The wrapper stores the
// detail in an internal slot.
bool customEventDetail(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    if (self(call, &kCustomEventClass) == nullptr)
        return false;
    PrJsValue detail = prJsWrapperInternal(prJsCallThisWrapper(call), kInternalDetail);
    return prJsCallReturn(call, prJsValueIsUndefined(detail) ? prJsNull() : detail);
}

bool customEventInit(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomCustomEvent* event = prDomCustomEventQuery(static_cast<PrDomEvent*>(self(call, &kCustomEventClass)));
    PrStringView type = {};
    if (event == nullptr || !argText(call, 0, &type))
        return false;
    bool initialized = prDomCustomEventInitCustomEvent(event, type,
        prJsValueToBoolean(prJsCallArg(call, 1)), prJsValueToBoolean(prJsCallArg(call, 2)));
    if (initialized) {
        PrJsValue detail = prJsCallArg(call, 3);
        prJsWrapperSetInternal(prJsCallThisWrapper(call), kInternalDetail, prJsValueIsUndefined(detail) ? prJsNull() : detail);
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// UIEvent and the events that derive from it (uievents, pointerevents4/#mouseevent-interface), and ClipboardEvent
// (clipboard-apis/#clipboardevent)

// The objects of an interface of events of one kind: an event of the class `Class`, cast to `T` by `Query`.
template <typename T, auto Query, const PrJsHostClass* Class>
struct EventKindTraits : WebIdlJsTraits {
    using Native = T*;
    static const PrJsHostClass* hostClass() {
        return Class;
    }
    static T* fromHandle(void* handle) {
        T* event = Query(static_cast<PrDomEvent*>(handle));
        PR_ASSERT(event != nullptr);
        return event;
    }
};

using UiEventTraits = EventKindTraits<PrDomUiEvent, prDomUiEventQuery, &kUiEventClass>;
using FocusEventTraits = EventKindTraits<PrDomFocusEvent, prDomFocusEventQuery, &kFocusEventClass>;
using MouseEventTraits = EventKindTraits<PrDomMouseEvent, prDomMouseEventQuery, &kMouseEventClass>;
using WheelEventTraits = EventKindTraits<PrDomWheelEvent, prDomWheelEventQuery, &kWheelEventClass>;
using PointerEventTraits = EventKindTraits<PrDomPointerEvent, prDomPointerEventQuery, &kPointerEventClass>;
using KeyboardEventTraits = EventKindTraits<PrDomKeyboardEvent, prDomKeyboardEventQuery, &kKeyboardEventClass>;
using InputEventTraits = EventKindTraits<PrDomInputEvent, prDomInputEventQuery, &kInputEventClass>;
using CompositionEventTraits =
    EventKindTraits<PrDomCompositionEvent, prDomCompositionEventQuery, &kCompositionEventClass>;
using ClipboardEventTraits = EventKindTraits<PrDomClipboardEvent, prDomClipboardEventQuery, &kClipboardEventClass>;
using TouchEventTraits = EventKindTraits<PrDomTouchEvent, prDomTouchEventQuery, &kTouchEventClass>;

// The objects of Touch and of TouchList.
struct TouchTraits : WebIdlJsTraits {
    using Native = PrDomTouch*;
    static const PrJsHostClass* hostClass() {
        return &kTouchClass;
    }
    static PrDomTouch* fromHandle(void* handle) {
        return static_cast<PrDomTouch*>(handle);
    }
    static PrJsValue toValue(void* PR_NULLABLE context, PrDomTouch* touch) {
        return prJsObjectValue(prJsWrap(bindingOf(context)->realm, &kTouchClass, touch));
    }
};

struct TouchListTraits : WebIdlJsTraits {
    using Native = PrDomTouchList*;
    static const PrJsHostClass* hostClass() {
        return &kTouchListClass;
    }
    static PrDomTouchList* fromHandle(void* handle) {
        return static_cast<PrDomTouchList*>(handle);
    }
    static PrJsValue toValue(void* PR_NULLABLE context, PrDomTouchList* list) {
        return prJsObjectValue(prJsWrap(bindingOf(context)->realm, &kTouchListClass, list));
    }
};

// The objects of DataTransfer, which a clipboard event's data is.
struct DataTransferTraits : WebIdlJsTraits {
    using Native = PrDomDataTransfer*;
    static const PrJsHostClass* hostClass() {
        return &kDataTransferClass;
    }
    static PrDomDataTransfer* fromHandle(void* handle) {
        return static_cast<PrDomDataTransfer*>(handle);
    }
    static PrJsValue toValue(void* PR_NULLABLE context, PrDomDataTransfer* transfer) {
        return prJsObjectValue(prJsWrap(bindingOf(context)->realm, &kDataTransferClass, transfer));
    }
};

// A member of an init dictionary that is an object, which leaves `out` as it is where the member is undefined: a
// double, an integer of `Bits` bits as Web IDL converts one (webidl/#js-integer-types), a DOMString, or an EventTarget
// or null.
bool dictNumber(PrJsRealm* realm, PrJsValue dictionary, PrStringView name, double* out) {
    PrJsValue value = prJsUndefined();
    return prJsValueProperty(realm, dictionary, name, &value) &&
        (prJsValueIsUndefined(value) || prJsValueToNumber(realm, value, out));
}

template <typename T, uint32_t Bits, bool Signed>
bool dictInteger(PrJsRealm* realm, PrJsValue dictionary, PrStringView name, T* out) {
    PrJsValue value = prJsUndefined();
    double number = 0;
    if (!prJsValueProperty(realm, dictionary, name, &value))
        return false;
    if (prJsValueIsUndefined(value))
        return true;
    if (!webIdlJsToInteger(realm, value, Bits, Signed, &number))
        return false;
    *out = T(number);
    return true;
}

bool dictText(PrJsRealm* realm, PrJsValue dictionary, PrStringView name, PrStringView* out) {
    PrJsValue value = prJsUndefined();
    return prJsValueProperty(realm, dictionary, name, &value) &&
        (prJsValueIsUndefined(value) || prJsValueToString(realm, value, out));
}

// An argument or a member that is an EventTarget or null, as a view or a related target is.
bool targetValue(PrJsRealm* realm, PrJsValue value, PrDomEventTarget* PR_NULLABLE* out) {
    *out = nullptr;
    if (prJsValueIsUndefined(value) || prJsValueIsNull(value))
        return true;
    *out = static_cast<PrDomEventTarget*>(prJsValueHandle(value, &kDomJsEventTargetClass));
    return *out != nullptr || prJsThrowError(realm, PrJsErrorKind_TypeError, "the value is not an EventTarget");
}

bool dictTarget(PrJsRealm* realm, PrJsValue dictionary, PrStringView name, PrDomEventTarget* PR_NULLABLE* out) {
    PrJsValue value = prJsUndefined();
    return prJsValueProperty(realm, dictionary, name, &value) && targetValue(realm, value, out);
}

// The members of UIEventInit (uievents/#dictdef-uieventinit), after those of EventInit. Each dictionary's members are
// read after those of the dictionary that it extends, in lexicographic order.
bool uiInitRead(PrJsRealm* realm, PrJsValue dictionary, PrDomUiEventInit* out) {
    if (!prDomJsEventInitRead(realm, dictionary, &out->event))
        return false;
    if (prJsValueObject(dictionary) == nullptr)
        return true;
    return dictInteger<int32_t, 32, true>(realm, dictionary, "detail", &out->detail) &&
        dictTarget(realm, dictionary, "view", &out->view) &&
        dictInteger<uint32_t, 32, false>(realm, dictionary, "which", &out->which);
}

// The boolean members of EventModifierInit (uievents/#dictdef-eventmodifierinit), in the order in which a dictionary is
// read.
struct ModifierMember {
    PrStringView member;
    PrDomModifiers modifier;
};

constexpr ModifierMember kModifierMembers[] = {
    {"altKey", PrDomModifier_Alt},
    {"ctrlKey", PrDomModifier_Control},
    {"metaKey", PrDomModifier_Meta},
    {"modifierAltGraph", PrDomModifier_AltGraph},
    {"modifierCapsLock", PrDomModifier_CapsLock},
    {"modifierFn", PrDomModifier_Fn},
    {"modifierFnLock", PrDomModifier_FnLock},
    {"modifierHyper", PrDomModifier_Hyper},
    {"modifierNumLock", PrDomModifier_NumLock},
    {"modifierScrollLock", PrDomModifier_ScrollLock},
    {"modifierSuper", PrDomModifier_Super},
    {"modifierSymbol", PrDomModifier_Symbol},
    {"modifierSymbolLock", PrDomModifier_SymbolLock},
    {"shiftKey", PrDomModifier_Shift},
};

bool modifiersRead(PrJsRealm* realm, PrJsValue dictionary, PrDomModifiers* out) {
    for (const ModifierMember& entry : kModifierMembers) {
        bool on = false;
        if (!boolProperty(realm, dictionary, entry.member, &on, nullptr))
            return false;
        if (on)
            *out = PrDomModifiers(*out | entry.modifier);
    }
    return true;
}

// The members of MouseEventInit (pointerevents4/#dom-mouseeventinit), after those of the dictionaries that it extends.
bool mouseInitRead(PrJsRealm* realm, PrJsValue dictionary, PrDomMouseEventInit* out) {
    if (!uiInitRead(realm, dictionary, &out->ui))
        return false;
    if (prJsValueObject(dictionary) == nullptr)
        return true;
    return modifiersRead(realm, dictionary, &out->modifiers) &&
        dictInteger<int16_t, 16, true>(realm, dictionary, "button", &out->button) &&
        dictInteger<uint16_t, 16, false>(realm, dictionary, "buttons", &out->buttons) &&
        dictNumber(realm, dictionary, "clientX", &out->clientX) &&
        dictNumber(realm, dictionary, "clientY", &out->clientY) &&
        dictNumber(realm, dictionary, "movementX", &out->movementX) &&
        dictNumber(realm, dictionary, "movementY", &out->movementY) &&
        dictTarget(realm, dictionary, "relatedTarget", &out->relatedTarget) &&
        dictNumber(realm, dictionary, "screenX", &out->screenX) &&
        dictNumber(realm, dictionary, "screenY", &out->screenY);
}

// The type and the init dictionary of an event's constructor, which must be called with new.
bool eventArguments(PrJsCall* call, PrStringView* type, PrJsValue* dictionary) {
    if (!prJsCallIsConstruct(call))
        return prJsThrowError(prJsCallRealm(call), PrJsErrorKind_TypeError, "an event's constructor must be called with new");
    *dictionary = prJsCallArg(call, 1);
    return argText(call, 0, type);
}

// Gives the call a new wrapper of `event`, of `hostClass`, which takes the place of the reference that the event was
// created with.
bool resultEvent(DomJs* binding, PrJsCall* call, const PrJsHostClass* hostClass, PrDomEvent* event) {
    PrJsObject* wrapper = prJsWrap(binding->realm, hostClass, event);
    prDomEventRelease(event);
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

// uievents/#dom-uievent-uievent and uievents/#dom-focusevent-focusevent, by `Focus`.
template <bool Focus>
bool uiEventConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrStringView type = {};
    PrJsValue dictionary = prJsUndefined();
    PrDomFocusEventInit init = prDomFocusEventInitDefault();
    if (!eventArguments(call, &type, &dictionary) || !uiInitRead(realm, dictionary, &init.ui) ||
            (Focus && prJsValueObject(dictionary) != nullptr &&
                !dictTarget(realm, dictionary, "relatedTarget", &init.relatedTarget)))
        return false;
    if (Focus)
        return resultEvent(bindingOf(context), call, &kFocusEventClass,
            prDomFocusEventAsEvent(prDomFocusEventCreate(type, &init)));
    return resultEvent(bindingOf(context), call, &kUiEventClass,
        prDomUiEventAsEvent(prDomUiEventCreate(type, &init.ui)));
}

bool mouseEventConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrStringView type = {};
    PrJsValue dictionary = prJsUndefined();
    PrDomMouseEventInit init = prDomMouseEventInitDefault();
    if (!eventArguments(call, &type, &dictionary) || !mouseInitRead(prJsCallRealm(call), dictionary, &init))
        return false;
    return resultEvent(bindingOf(context), call, &kMouseEventClass, prDomMouseEventAsEvent(prDomMouseEventCreate(type, &init)));
}

// The members of WheelEventInit (pointerevents4/#dom-wheeleventinit), after those of MouseEventInit.
bool wheelEventConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrStringView type = {};
    PrJsValue dictionary = prJsUndefined();
    PrDomWheelEventInit init = prDomWheelEventInitDefault();
    if (!eventArguments(call, &type, &dictionary) || !mouseInitRead(realm, dictionary, &init.mouse) ||
            (prJsValueObject(dictionary) != nullptr &&
                (!dictInteger<uint32_t, 32, false>(realm, dictionary, "deltaMode", &init.deltaMode) ||
                    !dictNumber(realm, dictionary, "deltaX", &init.deltaX) ||
                    !dictNumber(realm, dictionary, "deltaY", &init.deltaY) ||
                    !dictNumber(realm, dictionary, "deltaZ", &init.deltaZ))))
        return false;
    return resultEvent(bindingOf(context), call, &kWheelEventClass, prDomWheelEventAsEvent(prDomWheelEventCreate(type, &init)));
}

// A member that is a float or a double that is not unrestricted (webidl/#js-double), which throws a TypeError for NaN
// and the infinities, writing whether the dictionary gives it.
bool dictFinite(PrJsRealm* realm, PrJsValue dictionary, PrStringView name, double* out, bool* PR_NULLABLE given) {
    PrJsValue value = prJsUndefined();
    if (!prJsValueProperty(realm, dictionary, name, &value))
        return false;
    if (given != nullptr)
        *given = !prJsValueIsUndefined(value);
    if (prJsValueIsUndefined(value))
        return true;
    if (!prJsValueToNumber(realm, value, out))
        return false;
    return prF64IsFinite(*out) || prJsThrowError(realm, PrJsErrorKind_TypeError, "the member is not a finite number");
}

// A long member (webidl/#js-long), writing whether the dictionary gives it.
bool dictLong(PrJsRealm* realm, PrJsValue dictionary, PrStringView name, int32_t* out, bool* PR_NULLABLE given) {
    // The member is read once, as a dictionary's conversion reads each member (webidl/#es-dictionary).
    PrJsValue value = prJsUndefined();
    if (!prJsValueProperty(realm, dictionary, name, &value))
        return false;
    if (given != nullptr)
        *given = !prJsValueIsUndefined(value);
    if (prJsValueIsUndefined(value))
        return true;
    double number = 0;
    if (!webIdlJsToInteger(realm, value, 32, true, &number))
        return false;
    *out = int32_t(number);
    return true;
}

// A sequence<PointerEvent> member, whose events the list takes a reference to each of, which the caller releases.
bool dictPointerEvents(PrJsRealm* realm, PrJsValue dictionary, PrStringView name, RawArray<PrDomPointerEvent*>* out) {
    PrJsValue value = prJsUndefined();
    if (!prJsValueProperty(realm, dictionary, name, &value))
        return false;
    if (prJsValueIsUndefined(value))
        return true;
    struct Gather {
        PrJsRealm* realm;
        RawArray<PrDomPointerEvent*>* events;
    } gather = {realm, out};
    return prJsValueSequence(realm, value, [](void* PR_NULLABLE context, PrJsValue item) {
        Gather* into = static_cast<Gather*>(context);
        PrDomEvent* event = static_cast<PrDomEvent*>(prJsValueHandle(item, &kDomJsEventClass));
        PrDomPointerEvent* pointer = prDomPointerEventQuery(event);
        if (pointer == nullptr)
            return prJsThrowError(into->realm, PrJsErrorKind_TypeError, "the sequence holds what is not a PointerEvent");
        prDomEventRetain(event);
        into->events->push(pointer);
        return true;
    }, &gather);
}

void releasePointerEvents(RawArray<PrDomPointerEvent*>* events) {
    for (PrDomPointerEvent* event : *events)
        prDomEventRelease(prDomPointerEventAsEvent(event));
    events->reset();
}

// PointerEvent's constructor (pointerevents4/#pointerevent-interface): the members of PointerEventInit
// (pointerevents4/#dom-pointereventinit), after those of MouseEventInit, in lexicographic order. A float is rounded as
// Math.fround rounds it.
bool pointerEventConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrStringView type = {};
    PrJsValue dictionary = prJsUndefined();
    PrDomPointerEventInit init = prDomPointerEventInitDefault();
    if (!eventArguments(call, &type, &dictionary) || !mouseInitRead(realm, dictionary, &init.mouse))
        return false;
    RawArray<PrDomPointerEvent*> coalesced{};
    RawArray<PrDomPointerEvent*> predicted{};
    double pressure = 0;
    double tangential = 0;
    bool ok = prJsValueObject(dictionary) == nullptr ||
        (dictFinite(realm, dictionary, "altitudeAngle", &init.altitudeAngle, &init.hasAltitudeAngle) &&
            dictFinite(realm, dictionary, "azimuthAngle", &init.azimuthAngle, &init.hasAzimuthAngle) &&
            dictPointerEvents(realm, dictionary, "coalescedEvents", &coalesced) &&
            dictFinite(realm, dictionary, "height", &init.height, nullptr) &&
            boolProperty(realm, dictionary, "isPrimary", &init.isPrimary, nullptr) &&
            dictLong(realm, dictionary, "persistentDeviceId", &init.persistentDeviceId, nullptr) &&
            dictLong(realm, dictionary, "pointerId", &init.pointerId, nullptr) &&
            dictText(realm, dictionary, "pointerType", &init.pointerType) &&
            dictPointerEvents(realm, dictionary, "predictedEvents", &predicted) &&
            dictFinite(realm, dictionary, "pressure", &pressure, nullptr) &&
            dictFinite(realm, dictionary, "tangentialPressure", &tangential, nullptr) &&
            dictLong(realm, dictionary, "tiltX", &init.tiltX, &init.hasTiltX) &&
            dictLong(realm, dictionary, "tiltY", &init.tiltY, &init.hasTiltY) &&
            dictLong(realm, dictionary, "twist", &init.twist, nullptr) &&
            dictFinite(realm, dictionary, "width", &init.width, nullptr));
    PrDomPointerEvent* event = nullptr;
    if (ok) {
        init.pressure = float(pressure);
        init.tangentialPressure = float(tangential);
        init.coalescedEvents = coalesced.data;
        init.coalescedCount = coalesced.count;
        init.predictedEvents = predicted.data;
        init.predictedCount = predicted.count;
        event = prDomPointerEventCreate(type, &init);
    }
    releasePointerEvents(&coalesced);
    releasePointerEvents(&predicted);
    return ok && resultEvent(bindingOf(context), call, &kPointerEventClass, prDomPointerEventAsEvent(event));
}

// The members of KeyboardEventInit (uievents/#dictdef-keyboardeventinit) and of its legacy partial dictionary, read
// together in lexicographic order, after those of EventModifierInit.
bool keyboardEventConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrStringView type = {};
    PrJsValue dictionary = prJsUndefined();
    PrDomKeyboardEventInit init = prDomKeyboardEventInitDefault();
    if (!eventArguments(call, &type, &dictionary) || !uiInitRead(realm, dictionary, &init.ui))
        return false;
    if (prJsValueObject(dictionary) != nullptr && (!modifiersRead(realm, dictionary, &init.modifiers) ||
            !dictInteger<uint32_t, 32, false>(realm, dictionary, "charCode", &init.charCode) ||
            !dictText(realm, dictionary, "code", &init.code) ||
            !boolProperty(realm, dictionary, "isComposing", &init.isComposing, nullptr) ||
            !dictText(realm, dictionary, "key", &init.key) ||
            !dictInteger<uint32_t, 32, false>(realm, dictionary, "keyCode", &init.keyCode) ||
            !dictInteger<uint32_t, 32, false>(realm, dictionary, "location", &init.location) ||
            !boolProperty(realm, dictionary, "repeat", &init.repeat, nullptr)))
        return false;
    return resultEvent(bindingOf(context), call, &kKeyboardEventClass,
        prDomKeyboardEventAsEvent(prDomKeyboardEventCreate(type, &init)));
}

// uievents/#dom-compositionevent-compositionevent
bool compositionEventConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrStringView type = {};
    PrStringView data = "";
    PrJsValue dictionary = prJsUndefined();
    PrDomUiEventInit init = prDomUiEventInitDefault();
    if (!eventArguments(call, &type, &dictionary) || !uiInitRead(realm, dictionary, &init) ||
            (prJsValueObject(dictionary) != nullptr && !dictText(realm, dictionary, "data", &data)))
        return false;
    return resultEvent(bindingOf(context), call, &kCompositionEventClass,
        prDomCompositionEventAsEvent(prDomCompositionEventCreate(type, &init, data)));
}

// uievents/#dom-inputevent-inputevent, whose data is a DOMString or null.
bool inputEventConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrStringView type = {};
    PrStringView data = {};
    PrStringView inputType = "";
    bool composing = false;
    PrJsValue dictionary = prJsUndefined();
    PrDomUiEventInit init = prDomUiEventInitDefault();
    if (!eventArguments(call, &type, &dictionary) || !uiInitRead(realm, dictionary, &init))
        return false;
    if (prJsValueObject(dictionary) != nullptr) {
        PrJsValue value = prJsUndefined();
        if (!prJsValueProperty(realm, dictionary, "data", &value) ||
                (!prJsValueIsUndefined(value) && !prJsValueIsNull(value) && !prJsValueToString(realm, value, &data)) ||
                !dictText(realm, dictionary, "inputType", &inputType) ||
                !boolProperty(realm, dictionary, "isComposing", &composing, nullptr))
            return false;
    }
    return resultEvent(bindingOf(context), call, &kInputEventClass,
        prDomInputEventAsEvent(prDomInputEventCreate(type, &init, data, inputType, composing)));
}

// clipboard-apis/#dom-clipboardevent-clipboardevent, whose data starts empty.
bool clipboardEventConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrStringView type = {};
    PrJsValue dictionary = prJsUndefined();
    PrDomUiEventInit init = prDomUiEventInitDefault();
    if (!eventArguments(call, &type, &dictionary) || !uiInitRead(prJsCallRealm(call), dictionary, &init))
        return false;
    return resultEvent(bindingOf(context), call, &kClipboardEventClass,
        prDomClipboardEventAsEvent(prDomClipboardEventCreate(type, &init.event, PrStringView{})));
}

// A sequence<Touch> member, as a new list of its touches, or null where the dictionary does not give it. The caller
// releases the list.
bool dictTouches(PrJsRealm* realm, PrJsValue dictionary, PrStringView name, PrDomTouchList* PR_NULLABLE* out) {
    PrJsValue value = prJsUndefined();
    if (!prJsValueProperty(realm, dictionary, name, &value))
        return false;
    if (prJsValueIsUndefined(value))
        return true;
    // Each touch is held while the sequence's iterator runs script, which may drop its wrapper.
    struct Gather {
        PrJsRealm* realm;
        RawArray<PrDomTouch*> touches;
    } gather = {realm, {}};
    bool ok = prJsValueSequence(realm, value, [](void* PR_NULLABLE context, PrJsValue item) {
        Gather* into = static_cast<Gather*>(context);
        PrDomTouch* touch = static_cast<PrDomTouch*>(prJsValueHandle(item, &kTouchClass));
        if (touch == nullptr)
            return prJsThrowError(into->realm, PrJsErrorKind_TypeError, "the sequence holds what is not a Touch");
        prDomTouchRetain(touch);
        into->touches.push(touch);
        return true;
    }, &gather);
    if (ok)
        *out = prDomTouchListCreate(gather.touches.data, gather.touches.count);
    for (PrDomTouch* touch : gather.touches)
        prDomTouchRelease(touch);
    gather.touches.reset();
    return ok;
}

// TouchEvent's constructor (touch-events/#touchevent-interface): the members of TouchEventInit
// (touch-events/#dom-toucheventinit), after those of EventModifierInit, in lexicographic order.
bool touchEventConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrStringView type = {};
    PrJsValue dictionary = prJsUndefined();
    PrDomTouchEventInit init = prDomTouchEventInitDefault();
    if (!eventArguments(call, &type, &dictionary) || !uiInitRead(realm, dictionary, &init.ui))
        return false;
    bool ok = prJsValueObject(dictionary) == nullptr || (modifiersRead(realm, dictionary, &init.modifiers) &&
        dictTouches(realm, dictionary, "changedTouches", &init.changedTouches) &&
        dictTouches(realm, dictionary, "targetTouches", &init.targetTouches) &&
        dictTouches(realm, dictionary, "touches", &init.touches));
    PrDomTouchEvent* event = ok ? prDomTouchEventCreate(type, &init) : nullptr;
    prDomTouchListRelease(init.changedTouches);
    prDomTouchListRelease(init.targetTouches);
    prDomTouchListRelease(init.touches);
    return ok && resultEvent(bindingOf(context), call, &kTouchEventClass, prDomTouchEventAsEvent(event));
}

// A float member that is not unrestricted (webidl/#js-float): a finite double that a float holds without overflow.
bool dictFloat(PrJsRealm* realm, PrJsValue dictionary, PrStringView name, float* out) {
    double number = double(*out);
    if (!dictFinite(realm, dictionary, name, &number, nullptr))
        return false;
    *out = float(number);
    return prF64IsFinite(double(*out)) || prJsThrowError(realm, PrJsErrorKind_TypeError, "the member is too large for a float");
}

// Touch's constructor (touch-events/#touch-interface): the members of TouchInit (touch-events/#dom-touchinit), in
// lexicographic order, of which identifier and target are required.
bool touchConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "Touch must be called with new");
    PrJsValue dictionary = prJsCallArg(call, 0);
    if (prJsValueObject(dictionary) == nullptr && !prJsValueIsUndefined(dictionary) && !prJsValueIsNull(dictionary))
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "the init is not a dictionary");
    if (prJsValueObject(dictionary) == nullptr)
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "a TouchInit needs an identifier and a target");
    PrDomTouchInit init = {.touchType = PrDomTouchType_Direct};
    bool identified = false;
    PrJsValue target = prJsUndefined();
    PrStringView touchType = "direct";
    double altitude = 0;
    double azimuth = 0;
    if (!dictFinite(realm, dictionary, "altitudeAngle", &altitude, nullptr) ||
            !dictFinite(realm, dictionary, "azimuthAngle", &azimuth, nullptr) ||
            !dictFinite(realm, dictionary, "clientX", &init.clientX, nullptr) ||
            !dictFinite(realm, dictionary, "clientY", &init.clientY, nullptr) ||
            !dictFloat(realm, dictionary, "force", &init.force) ||
            !dictLong(realm, dictionary, "identifier", &init.identifier, &identified))
        return false;
    if (!identified)
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "a TouchInit needs an identifier");
    if (!dictFinite(realm, dictionary, "pageX", &init.pageX, nullptr) ||
            !dictFinite(realm, dictionary, "pageY", &init.pageY, nullptr) ||
            !dictFloat(realm, dictionary, "radiusX", &init.radiusX) ||
            !dictFloat(realm, dictionary, "radiusY", &init.radiusY) ||
            !dictFloat(realm, dictionary, "rotationAngle", &init.rotationAngle) ||
            !dictFinite(realm, dictionary, "screenX", &init.screenX, nullptr) ||
            !dictFinite(realm, dictionary, "screenY", &init.screenY, nullptr) ||
            !prJsValueProperty(realm, dictionary, "target", &target))
        return false;
    if (prJsValueIsUndefined(target))
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "a TouchInit needs a target");
    PrDomEventTarget* eventTarget = static_cast<PrDomEventTarget*>(prJsValueHandle(target, &kDomJsEventTargetClass));
    if (eventTarget == nullptr)
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "the target is not an EventTarget");
    if (!dictText(realm, dictionary, "touchType", &touchType))
        return false;
    if (touchType == "stylus")
        init.touchType = PrDomTouchType_Stylus;
    else if (touchType != "direct")
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "the touchType is not a TouchType");
    // The angles are doubles in the dictionary and floats in the attributes that report them.
    init.altitudeAngle = float(altitude);
    init.azimuthAngle = float(azimuth);
    init.target = eventTarget;
    PrDomTouch* touch = prDomTouchCreate(&init);
    PrJsObject* wrapper = prJsWrap(bindingOf(context)->realm, &kTouchClass, touch);
    prDomTouchRelease(touch);
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

// A member of a touch, which the touch reports in one structure, with the floats as doubles.
template <typename T, T PrDomTouchInit::* Field>
T touchMember(PrDomTouch* touch) {
    return prDomTouchMembers(touch).*Field;
}

template <float PrDomTouchInit::* Field>
double touchFloat(PrDomTouch* touch) {
    return double(prDomTouchMembers(touch).*Field);
}

PrDomEventTarget* touchTarget(PrDomTouch* touch) {
    return prDomTouchMembers(touch).target;
}

PrStringView touchType(PrDomTouch* touch) {
    return prDomTouchMembers(touch).touchType == PrDomTouchType_Stylus ? "stylus" : "direct";
}

// Whether a touch event's modifier `Modifier` was active, and getModifierState
// (touch-events/#dom-touchevent-getmodifierstate).
template <PrDomModifiers Modifier>
bool touchModifier(PrDomTouchEvent* event) {
    return (prDomTouchEventModifiers(event) & Modifier) != 0;
}

bool touchGetModifierState(PrDomTouchEvent* event, PrStringView key) {
    PrDomModifiers modifier = prDomModifiersFromKey(key);
    return modifier != 0 && (prDomTouchEventModifiers(event) & modifier) != 0;
}

// A member of a pointer event, which the event reports in one structure, with the floats as doubles.
template <typename T, T PrDomPointerEventInit::* Field>
T pointerMember(PrDomPointerEvent* event) {
    return prDomPointerEventMembers(event).*Field;
}

// dom/#dom-event-timestamp: the milliseconds from the time origin of the event's relevant global to the event's
// creation.
bool eventTimeStamp(void* PR_NULLABLE, PrJsCall* call) {
    void* handle = self(call, &kDomJsEventClass);
    if (handle == nullptr)
        return false;
    // The event's relevant global is its wrapper's realm's, whichever realm's getter reads it.
    PrJsRealm* realm = prJsWrapperRealm(prJsCallThisWrapper(call));
    PR_ASSERT(realm != nullptr);
    const DomJs* binding = realmBinding(realm);
    PrClockTime time = prDomEventTimeStamp(static_cast<PrDomEvent*>(handle));
    return prJsCallReturn(call, prJsNumber(binding->timeFromClockFn(binding->timeFromClockContext, time)));
}

template <float PrDomPointerEventInit::* Field>
double pointerFloat(PrDomPointerEvent* event) {
    return double(prDomPointerEventMembers(event).*Field);
}

PrStringView pointerType(PrDomPointerEvent* event) {
    return prDomPointerEventMembers(event).pointerType;
}

// pointerevents4/#dom-pointerevent-getcoalescedevents and pointerevents4/#dom-pointerevent-getpredictedevents, by
// `Events`: a new array of the event's own, which keep their wrappers.
template <PrDomPointerEvent* PR_NONNULL const* PR_NULLABLE (*Events)(const PrDomPointerEvent*, uint32_t*)>
bool pointerEvents(void* PR_NULLABLE context, PrJsCall* call) {
    DomJs* binding = bindingOf(context);
    PrDomEvent* event = static_cast<PrDomEvent*>(self(call, &kPointerEventClass));
    if (event == nullptr)
        return false;
    uint32_t count = 0;
    PrDomPointerEvent* const* events = Events(prDomPointerEventQuery(event), &count);
    PrJsObject* array = prJsObjectCreateArray(prJsCallRealm(call));
    for (uint32_t i = 0; i < count; ++i) {
        PrDomEvent* item = prDomPointerEventAsEvent(events[i]);
        prJsArrayPush(array, prJsObjectValue(prJsWrap(binding->realm, eventClassOf(binding, item), item)));
    }
    return prJsCallReturn(call, prJsObjectValue(array));
}

// A member of a mouse event, a wheel event or a keyboard event, which the event reports in one structure.
template <typename T, T PrDomMouseEventInit::* Field>
T mouseMember(PrDomMouseEvent* event) {
    return prDomMouseEventMembers(event).*Field;
}

template <typename T, T PrDomWheelEventInit::* Field>
T wheelMember(PrDomWheelEvent* event) {
    return prDomWheelEventMembers(event).*Field;
}

template <typename T, T PrDomKeyboardEventInit::* Field>
T keyboardMember(PrDomKeyboardEvent* event) {
    return prDomKeyboardEventMembers(event).*Field;
}

// Whether a mouse event's or a keyboard event's modifier `Modifier` was active.
template <PrDomModifiers Modifier>
bool mouseModifier(PrDomMouseEvent* event) {
    return (prDomMouseEventMembers(event).modifiers & Modifier) != 0;
}

template <PrDomModifiers Modifier>
bool keyboardModifier(PrDomKeyboardEvent* event) {
    return (prDomKeyboardEventMembers(event).modifiers & Modifier) != 0;
}

PrDomEventTarget* PR_NULLABLE mouseRelatedTarget(PrDomMouseEvent* event) {
    return prDomMouseEventMembers(event).relatedTarget;
}

// getModifierState (pointerevents4/#dom-mouseevent-getmodifierstate, uievents/#dom-keyboardevent-getmodifierstate).
bool mouseGetModifierState(PrDomMouseEvent* event, PrStringView key) {
    PrDomModifiers modifier = prDomModifiersFromKey(key);
    return modifier != 0 && (prDomMouseEventMembers(event).modifiers & modifier) != 0;
}

bool keyboardGetModifierState(PrDomKeyboardEvent* event, PrStringView key) {
    PrDomModifiers modifier = prDomModifiersFromKey(key);
    return modifier != 0 && (prDomKeyboardEventMembers(event).modifiers & modifier) != 0;
}

// The arguments of a legacy initializer that its UIEvent's part takes: the type, bubbles, cancelable and the view. Each
// that is not given is false or null.
bool legacyUiArguments(PrJsCall* call, PrStringView* type, PrDomUiEventInit* out) {
    *out = prDomUiEventInitDefault();
    out->event.bubbles = prJsValueToBoolean(prJsCallArg(call, 1));
    out->event.cancelable = prJsValueToBoolean(prJsCallArg(call, 2));
    return argText(call, 0, type) && targetValue(prJsCallRealm(call), prJsCallArg(call, 3), &out->view);
}

// A legacy initializer's long argument, 0 where it is not given.
bool legacyLong(PrJsCall* call, uint32_t index, int32_t* out) {
    double number = 0;
    if (!webIdlJsToInteger(prJsCallRealm(call), prJsCallArg(call, index), 32, true, &number))
        return false;
    *out = int32_t(number);
    return true;
}

// uievents/#dom-uievent-inituievent
bool uiEventInitUiEvent(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    void* handle = self(call, &kUiEventClass);
    PrStringView type = {};
    PrDomUiEventInit init = {};
    if (handle == nullptr || !legacyUiArguments(call, &type, &init) || !legacyLong(call, 4, &init.detail))
        return false;
    prDomUiEventInitUiEvent(UiEventTraits::fromHandle(handle), type, &init);
    return true;
}

// The modifiers of a legacy initializer's ctrlKey, altKey, shiftKey and metaKey arguments, from `first`.
PrDomModifiers legacyModifiers(PrJsCall* call, uint32_t first) {
    constexpr PrDomModifiers kKeys[] =
        {PrDomModifier_Control, PrDomModifier_Alt, PrDomModifier_Shift, PrDomModifier_Meta};
    PrDomModifiers modifiers = 0;
    for (uint32_t i = 0; i < countOf(kKeys); ++i) {
        if (prJsValueToBoolean(prJsCallArg(call, first + i)))
            modifiers = PrDomModifiers(modifiers | kKeys[i]);
    }
    return modifiers;
}

// pointerevents4/#dom-mouseevent-initmouseevent. Its coordinates are longs.
bool mouseEventInitMouseEvent(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    void* handle = self(call, &kMouseEventClass);
    PrStringView type = {};
    PrDomMouseEventInit init = prDomMouseEventInitDefault();
    int32_t coordinates[4] = {};
    int32_t button = 0;
    if (handle == nullptr || !legacyUiArguments(call, &type, &init.ui) || !legacyLong(call, 4, &init.ui.detail))
        return false;
    for (uint32_t i = 0; i < 4; ++i) {
        if (!legacyLong(call, 5 + i, &coordinates[i]))
            return false;
    }
    init.screenX = coordinates[0];
    init.screenY = coordinates[1];
    init.clientX = coordinates[2];
    init.clientY = coordinates[3];
    init.modifiers = legacyModifiers(call, 9);
    if (!legacyLong(call, 13, &button) || !targetValue(prJsCallRealm(call), prJsCallArg(call, 14), &init.relatedTarget))
        return false;
    init.button = int16_t(button);
    prDomMouseEventInitMouseEvent(MouseEventTraits::fromHandle(handle), type, &init);
    return true;
}

// uievents/#dom-keyboardevent-initkeyboardevent
bool keyboardEventInitKeyboardEvent(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    void* handle = self(call, &kKeyboardEventClass);
    PrStringView type = {};
    PrDomKeyboardEventInit init = prDomKeyboardEventInitDefault();
    PrJsValue key = prJsCallArg(call, 4);
    if (handle == nullptr || !legacyUiArguments(call, &type, &init.ui) ||
            (!prJsValueIsUndefined(key) && !prJsValueToString(prJsCallRealm(call), key, &init.key)) ||
            !prJsValueToUint32(prJsCallRealm(call), prJsCallArg(call, 5), &init.location))
        return false;
    init.modifiers = legacyModifiers(call, 6);
    prDomKeyboardEventInitKeyboardEvent(KeyboardEventTraits::fromHandle(handle), type, &init);
    return true;
}

// uievents/#dom-compositionevent-initcompositionevent
bool compositionEventInitCompositionEvent(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    void* handle = self(call, &kCompositionEventClass);
    PrStringView type = {};
    PrStringView data = {};
    PrDomUiEventInit init = {};
    PrJsValue given = prJsCallArg(call, 4);
    if (handle == nullptr || !legacyUiArguments(call, &type, &init) ||
            (!prJsValueIsUndefined(given) && !prJsValueToString(prJsCallRealm(call), given, &data)))
        return false;
    prDomCompositionEventInitCompositionEvent(CompositionEventTraits::fromHandle(handle), type, &init, data);
    return true;
}

// input-events-2/#dom-inputevent-gettargetranges. A text control's input event has no target ranges.
bool inputEventGetTargetRanges(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    if (self(call, &kInputEventClass) == nullptr)
        return false;
    return prJsCallReturn(call, prJsObjectValue(prJsObjectCreateArray(prJsCallRealm(call))));
}

// Returns true if `format` names a transfer's text (html/#dom-datatransfer-getdata), as "text" does text/plain.
bool namesText(PrStringView format) {
    return prAsciiEqualsFold(format, "text") || prAsciiEqualsFold(format, "text/plain");
}

PrStringView dataTransferGetData(PrDomDataTransfer* transfer, PrStringView format) {
    return namesText(format) ? prDomDataTransferText(transfer) : PrStringView{""};
}

void dataTransferSetData(PrDomDataTransfer* transfer, PrStringView format, PrStringView data) {
    if (namesText(format))
        prDomDataTransferSetText(transfer, data);
}

// html/#dom-datatransfer-types: a frozen array of the formats that the transfer holds.
bool dataTransferTypes(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    void* handle = self(call, &kDataTransferClass);
    if (handle == nullptr)
        return false;
    PrJsObject* types = prJsObjectCreateArray(realm);
    if (prDomDataTransferHasText(DataTransferTraits::fromHandle(handle)))
        prJsArrayPush(types, prJsString(prJsRealmHeap(realm), "text/plain"));
    return prJsObjectFreeze(realm, types) && prJsCallReturn(call, prJsObjectValue(types));
}

// Constructs an EventTarget (dom/#dom-eventtarget-eventtarget).
bool eventTargetConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    if (!prJsCallIsConstruct(call))
        return prJsThrowError(prJsCallRealm(call), PrJsErrorKind_TypeError, "EventTarget must be called with new");
    PrDomEventTarget* target = prDomEventTargetCreate();
    prJsCallReturn(call, wrapValue(bindingOf(context), target));
    prDomEventTargetRelease(target);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Node

PrDomNode* PR_NULLABLE thisNode(PrJsCall* call) {
    void* handle = self(call, &kDomJsNodeClass);
    return handle != nullptr ? nodeOf(handle) : nullptr;
}

// Wraps a new collection of `kind`: `list`, which `node` keeps.
PrJsObject* collectionWrap(DomJs* binding, CollectionKind kind, void* list, PrDomNode* node) {
    Collection* collection = allocZeroed<Collection>();
    collection->kind = kind;
    collection->list = list;
    collection->node = node;
    collection->binding = binding;
    const PrJsHostClass* hostClass = &kTokenListClass;
    if (kind == CollectionKind_NodeList)
        hostClass = &kDomJsNodeListClass;
    else if (kind == CollectionKind_HtmlCollection)
        hostClass = &kDomJsHtmlCollectionClass;
    else if (kind == CollectionKind_NamedNodeMap)
        hostClass = &kNamedNodeMapClass;
    return prJsWrap(binding->realm, hostClass, collection);
}

// A [SameObject] attribute of a node's collection, which the node's wrapper keeps as the internal value `internal`, of
// the wrapper's realm (jsSameObject) and through its binding.
PrJsValue sameCollection(PrJsObject* wrapper, uint32_t internal, CollectionKind kind, void* (*make)(PrDomNode*),
        PrDomNode* node) {
    return jsSameObject(wrapper, internal, [&](PrJsRealm* home) {
        return prJsObjectValue(collectionWrap(realmBinding(home), kind, make(node), node));
    });
}

bool nodeChildNodes(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomNode* node = thisNode(call);
    if (node == nullptr)
        return false;
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    return prJsCallReturn(call, sameCollection(wrapper, kInternalChildNodes, CollectionKind_NodeList,
        [](PrDomNode* parent) -> void* { return prDomNodeListCreateChildNodes(parent); }, node));
}

// ---------------------------------------------------------------------------------------------------------------------
// Document

PrDomDocument* PR_NULLABLE thisDocument(PrJsCall* call) {
    void* handle = self(call, &kDomJsDocumentClass);
    return handle != nullptr ? prDomDocumentQuery(targetOf(handle)) : nullptr;
}

// A node that a call made, with a reference that the wrapper takes the place of.
bool madeNode(DomJs* binding, PrJsCall* call, PrDomNode* node) {
    prJsCallReturn(call, nodeValue(binding, node));
    prDomNodeRelease(node);
    return true;
}

bool documentCreateElement(void* PR_NULLABLE context, PrJsCall* call) {
    PrDomDocument* document = thisDocument(call);
    PrStringView name = {};
    if (document == nullptr || !argText(call, 0, &name))
        return false;
    PrDomElement* element = nullptr;
    PrStatus status = prDomElementCreate(document, name, nullptr, &element);
    if (status != PrStatus_Ok)
        return webIdlJsThrowStatus(call, status);
    return madeNode(bindingOf(context), call, prDomElementAsNode(element));
}

bool documentCreateRange(void* PR_NULLABLE context, PrJsCall* call) {
    DomJs* binding = bindingOf(context);
    PrDomDocument* document = thisDocument(call);
    if (document == nullptr)
        return false;
    PrDomRange* range = prDomRangeCreate(document);
    prJsCallReturn(call, prJsObjectValue(prJsWrap(binding->realm, &kRangeClass, range)));
    prDomRangeRelease(range);
    return true;
}

// The exception of a status of an operation that validates a qualified name in a namespace (dom/#validate-and-extract):
// a namespace that does not accept the name is a NamespaceError, and the others are as Web IDL names them.
bool throwNamespaceStatus(PrJsCall* call, PrStatus status) {
    if (status == PrStatus_NotAllowed)
        return prWebIdlJsThrow(prJsCallRealm(call), "NamespaceError", "The namespace does not accept the name");
    return webIdlJsThrowStatus(call, status);
}

// Traits whose calls put an attribute on an element, which an attribute of another element refuses with an
// InUseAttributeError (dom/#concept-element-attributes-set-value).
template <typename Traits>
struct AttributeErrors : Traits {
    static bool throwStatus(PrJsCall* call, PrStatus status) {
        if (status == PrStatus_InvalidState)
            return prWebIdlJsThrow(prJsCallRealm(call), "InUseAttributeError", "The attribute belongs to another element");
        return webIdlJsThrowStatus(call, status);
    }
};

// Traits whose calls validate a qualified name in a namespace.
template <typename Traits>
struct NamespaceErrors : Traits {
    static bool throwStatus(PrJsCall* call, PrStatus status) {
        return throwNamespaceStatus(call, status);
    }
};

// Document.createElementNS(namespace, qualifiedName), whose namespace is a nullable DOMString, which undefined leaves
// null.
bool documentCreateElementNs(void* PR_NULLABLE context, PrJsCall* call) {
    PrDomDocument* document = thisDocument(call);
    if (document == nullptr)
        return false;
    PrJsValue space = prJsCallArg(call, 0);
    PrStringView spaceText = {};
    PrStringView name = {};
    bool ok = (prJsValueIsNull(space) || prJsValueIsUndefined(space) || argText(call, 0, &spaceText)) && argText(call, 1, &name);
    PrDomElement* element = nullptr;
    PrStatus status = PrStatus_Ok;
    if (ok)
        status = prDomElementCreateNs(document, spaceText, name, nullptr, &element);
    if (!ok)
        return false;
    if (status != PrStatus_Ok)
        return throwNamespaceStatus(call, status);
    return madeNode(bindingOf(context), call, prDomElementAsNode(element));
}

// ---------------------------------------------------------------------------------------------------------------------
// Element, Attr and CharacterData

PrDomElement* PR_NULLABLE thisElement(PrJsCall* call) {
    void* handle = self(call, &kDomJsElementClass);
    return handle != nullptr ? prDomElementQuery(targetOf(handle)) : nullptr;
}

bool elementClassList(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomElement* element = thisElement(call);
    if (element == nullptr)
        return false;
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    return prJsCallReturn(call,
        sameCollection(wrapper, kInternalClassList, CollectionKind_TokenList, [](PrDomNode* node) -> void* {
            return prDomTokenListCreate(prDomElementQuery(prDomNodeAsEventTarget(node)), "class", nullptr);
        }, prDomElementAsNode(element)));
}

// Returns the element's parts, the tokens of its part attribute (css-shadow-1/#idl).
bool elementPart(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomElement* element = thisElement(call);
    if (element == nullptr)
        return false;
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    return prJsCallReturn(call, sameCollection(wrapper, kInternalPart, CollectionKind_TokenList, [](PrDomNode* node) -> void* {
        return prDomTokenListCreate(prDomElementQuery(prDomNodeAsEventTarget(node)), "part", nullptr);
    }, prDomElementAsNode(element)));
}

// ---------------------------------------------------------------------------------------------------------------------
// Collections

Collection* PR_NULLABLE thisCollection(PrJsCall* call, const PrJsHostClass* hostClass) {
    return static_cast<Collection*>(self(call, hostClass));
}

uint32_t collectionLength(const Collection* collection) {
    switch (collection->kind) {
        case CollectionKind_NodeList:
        case CollectionKind_StaticNodeList:
            return prDomNodeListLength(static_cast<const PrDomNodeList*>(collection->list));
        case CollectionKind_HtmlCollection:
            return prDomHtmlCollectionLength(static_cast<const PrDomHtmlCollection*>(collection->list));
        case CollectionKind_TokenList:
            return prDomTokenListLength(static_cast<const PrDomTokenList*>(collection->list));
        default:
            return prDomElementAttributeCount(prDomElementQuery(prDomNodeAsEventTarget(collection->node)));
    }
}

// The item at `index`, or null past the last.
PrJsValue collectionItem(Collection* collection, uint32_t index) {
    DomJs* binding = collection->binding;
    switch (collection->kind) {
        case CollectionKind_NodeList:
        case CollectionKind_StaticNodeList:
            return nodeValue(binding, prDomNodeListNodeAt(static_cast<PrDomNodeList*>(collection->list), index));
        case CollectionKind_HtmlCollection: {
            PrDomElement* element = prDomHtmlCollectionElementAt(static_cast<PrDomHtmlCollection*>(collection->list), index);
            return nodeValue(binding, prDomElementAsNode(element));
        }
        case CollectionKind_TokenList:
            return nullableText(binding, prDomTokenListItem(static_cast<PrDomTokenList*>(collection->list), index));
        default: {
            PrDomElement* element = prDomElementQuery(prDomNodeAsEventTarget(collection->node));
            return nodeValue(binding, prDomAttrAsNode(prDomElementAttributeAt(element, index)));
        }
    }
}

template <const PrJsHostClass* hostClass>
bool collectionLengthGetter(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    Collection* collection = thisCollection(call, hostClass);
    return collection != nullptr && prJsCallReturn(call, prJsNumber(collectionLength(collection)));
}

// item(index), whose index is an unsigned long (webidl/#js-unsigned-long).
template <const PrJsHostClass* hostClass>
bool collectionItemMethod(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    Collection* collection = thisCollection(call, hostClass);
    double index = 0;
    if (collection == nullptr || !webIdlJsToInteger(prJsCallRealm(call), prJsCallArg(call, 0), 32, false, &index))
        return false;
    if (index >= collectionLength(collection))
        return prJsCallReturn(call, prJsNull());
    return prJsCallReturn(call, collectionItem(collection, uint32_t(index)));
}

// HTMLCollection's namedItem(name) (dom/#dom-htmlcollection-nameditem-key): its first element whose id or name is
// `name`, or null.
bool collectionNamedItem(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    Collection* collection = thisCollection(call, &kDomJsHtmlCollectionClass);
    PrStringView name = {};
    if (collection == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &name))
        return false;
    PrJsValue element = prJsNull();
    if (!prDomJsCollectionNamedProperty(prJsCallRealm(call), collection, name, &element))
        element = prJsNull();
    return prJsCallReturn(call, element);
}

PrDomTokenList* PR_NULLABLE thisTokenList(PrJsCall* call) {
    Collection* collection = thisCollection(call, &kTokenListClass);
    return collection != nullptr ? static_cast<PrDomTokenList*>(collection->list) : nullptr;
}

// add() and remove(), by `add`.
template <bool add>
bool tokenListChange(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomTokenList* list = thisTokenList(call);
    if (list == nullptr)
        return false;
    uint32_t count = prJsCallArgCount(call);
    RawArray<PrStringView> tokens;
    bool ok = true;
    for (uint32_t i = 0; i < count && ok; ++i) {
        tokens.push({});
        ok = argText(call, i, &tokens.last());
    }
    PrStatus status = PrStatus_Ok;
    if (ok && add)
        status = prDomTokenListAdd(list, tokens.data, tokens.count);
    else if (ok)
        status = prDomTokenListRemove(list, tokens.data, tokens.count);
    tokens.reset();
    return ok && (status == PrStatus_Ok || webIdlJsThrowStatus(call, status));
}

// ---------------------------------------------------------------------------------------------------------------------
// Range

// ---------------------------------------------------------------------------------------------------------------------
// AbortController and AbortSignal

// A signal's reason, which the binding keeps on the signal's wrapper as the DOM gives it.
void signalReason(void* PR_NULLABLE context, PrDomAbortSignal* signal, const void* PR_NULLABLE reason) {
    DomJs* binding = bindingOf(context);
    PrJsObject* wrapper = wrapTarget(binding, prDomAbortSignalAsEventTarget(signal));
    prJsWrapperSetInternal(wrapper, kInternalReason, *static_cast<const PrJsValue*>(reason));
}

void followSignal(DomJs* binding, PrDomAbortSignal* signal) {
    prDomAbortSignalSetReasonHandler(signal, signalReason, binding);
}

bool abortControllerConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    DomJs* binding = bindingOf(context);
    if (!prJsCallIsConstruct(call))
        return prJsThrowError(prJsCallRealm(call), PrJsErrorKind_TypeError, "AbortController must be called with new");
    PrDomAbortController* controller = prDomAbortControllerCreate();
    followSignal(binding, prDomAbortControllerSignal(controller));
    return prJsCallReturn(call, prJsObjectValue(prJsWrap(binding->realm, &kAbortControllerClass, controller)));
}

PrDomAbortController* PR_NULLABLE thisController(PrJsCall* call) {
    return static_cast<PrDomAbortController*>(self(call, &kAbortControllerClass));
}

// [SameObject] signal, of the controller's realm, which owns it.
bool abortControllerSignal(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomAbortController* controller = thisController(call);
    if (controller == nullptr)
        return false;
    DomJs* binding = realmBinding(prJsWrapperRealm(prJsCallThisWrapper(call)));
    return prJsCallReturn(call,
        wrapValue(binding, prDomAbortSignalAsEventTarget(prDomAbortControllerSignal(controller))));
}

// The reason of an abort without one: an AbortError (dom/#dom-abortcontroller-abort).
bool abortError(DomJs* binding, PrJsValue* out) {
    *out = prWebIdlJsDomException(binding->realm, "AbortError", "signal is aborted without reason");
    return true;
}

bool abortControllerAbort(void* PR_NULLABLE context, PrJsCall* call) {
    DomJs* binding = bindingOf(context);
    PrDomAbortController* controller = thisController(call);
    if (controller == nullptr)
        return false;
    PrJsValue reason = prJsCallArg(call, 0);
    if (prJsValueIsUndefined(reason) && !abortError(binding, &reason))
        return false;
    prDomAbortControllerAbort(controller, &reason, prClockNow(prJsRealmClock(binding->realm)));
    return true;
}

PrDomAbortSignal* PR_NULLABLE thisSignal(PrJsCall* call) {
    void* handle = self(call, &kAbortSignalClass);
    return handle != nullptr ? prDomAbortSignalQuery(targetOf(handle)) : nullptr;
}

bool abortSignalAborted(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomAbortSignal* signal = thisSignal(call);
    return signal != nullptr && prJsCallReturn(call, prJsBool(prDomAbortSignalAborted(signal)));
}

bool abortSignalReason(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    if (thisSignal(call) == nullptr)
        return false;
    return prJsCallReturn(call, prJsWrapperInternal(prJsCallThisWrapper(call), kInternalReason));
}

// AbortSignal.any(signals): a signal that follows them, whose reason is the first aborted one's.
// AbortSignal.abort(reason): returns a signal that is already aborted. Its reason is `reason`, or a new AbortError if
// no reason is given (dom/#dom-abortsignal-abort).
bool abortSignalAbort(void* PR_NULLABLE context, PrJsCall* call) {
    DomJs* binding = bindingOf(context);
    PrJsValue reason = prJsCallArg(call, 0);
    if (prJsValueIsUndefined(reason) && !abortError(binding, &reason))
        return false;
    PrDomAbortSignal* signal = prDomAbortSignalCreateAborted();
    PrJsObject* wrapper = wrapTarget(binding, prDomAbortSignalAsEventTarget(signal));
    prJsWrapperSetInternal(wrapper, kInternalReason, reason);
    prDomAbortSignalRelease(signal);
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

// AbortSignal.throwIfAborted(): throws the signal's reason if the signal is aborted
// (dom/#dom-abortsignal-throwifaborted).
bool abortSignalThrowIfAborted(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomAbortSignal* signal = thisSignal(call);
    if (signal == nullptr)
        return false;
    if (!prDomAbortSignalAborted(signal))
        return true;
    PrJsValue reason = prJsWrapperInternal(prJsCallThisWrapper(call), kInternalReason);
    prJsThrow(prJsRealmHeap(prJsCallRealm(call)), reason);
    return false;
}

// The reason of an aborted signal, which its wrapper keeps, or undefined (prDomJsAbortSignalReason).
PrJsValue signalReasonOf(DomJs* binding, PrDomAbortSignal* signal) {
    if (!prDomAbortSignalAborted(signal))
        return prJsUndefined();
    return prJsWrapperInternal(wrapTarget(binding, prDomAbortSignalAsEventTarget(signal)), kInternalReason);
}

// A signal that follows `signals` (prDomJsAbortSignalAny).
PrJsObject* signalAny(DomJs* binding, PrDomAbortSignal* PR_NONNULL const* PR_NULLABLE signals, uint32_t count) {
    PrJsValue reason = prJsUndefined();
    for (uint32_t i = 0; i < count && prJsValueIsUndefined(reason); ++i)
        reason = signalReasonOf(binding, signals[i]);
    PrDomAbortSignal* any = prDomAbortSignalCreateDependent(signals, count);
    followSignal(binding, any);
    PrJsObject* wrapper = wrapTarget(binding, prDomAbortSignalAsEventTarget(any));
    if (prDomAbortSignalAborted(any))
        prJsWrapperSetInternal(wrapper, kInternalReason, reason);
    prDomAbortSignalRelease(any);
    return wrapper;
}

// The items of a sequence<AbortSignal> (webidl/#js-sequence), as a converted sequence's item steps take them.
struct SignalList {
    PrJsRealm* realm;
    RawArray<PrDomAbortSignal* PR_NONNULL> signals;
};

bool signalItem(void* PR_NULLABLE context, PrJsValue value) {
    SignalList* list = static_cast<SignalList*>(context);
    void* handle = prJsValueHandle(value, &kAbortSignalClass);
    if (handle == nullptr)
        return prJsThrowError(list->realm, PrJsErrorKind_TypeError, "AbortSignal.any takes signals");
    list->signals.push(prDomAbortSignalQuery(targetOf(handle)));
    return true;
}

// AbortSignal.any(signals) (dom/#dom-abortsignal-any), whose signals are a sequence.
bool abortSignalAny(void* PR_NULLABLE context, PrJsCall* call) {
    DomJs* binding = bindingOf(context);
    SignalList list = {.realm = prJsCallRealm(call), .signals = {}};
    bool ok = prJsValueSequence(list.realm, prJsCallArg(call, 0), signalItem, &list);
    RawArray<PrDomAbortSignal* PR_NONNULL>& signals = list.signals;
    if (ok)
        prJsCallReturn(call, prJsObjectValue(signalAny(binding, signals.data, signals.count)));
    signals.reset();
    return ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// MutationObserver

// Delivers the observer's records to its callback, which its wrapper keeps.
void observerInvoke(void* PR_NULLABLE context, PrDomMutationObserver* observer);

bool observerConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    DomJs* binding = bindingOf(context);
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "MutationObserver must be called with new");
    PrJsValue callback = prJsCallArg(call, 0);
    if (prJsValueObject(callback) == nullptr)
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "MutationObserver takes a callback");
    PrDomMutationCallback invoke = {.invoke = observerInvoke, .context = binding};
    PrDomMutationObserver* observer = prDomMutationObserverCreate(&invoke);
    PrJsObject* wrapper = prJsWrap(binding->realm, &kMutationObserverClass, observer);
    prDomMutationObserverRelease(observer);
    prJsWrapperSetInternal(wrapper, kInternalCallback, callback);
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

PrDomMutationObserver* PR_NULLABLE thisObserver(PrJsCall* call) {
    return static_cast<PrDomMutationObserver*>(self(call, &kMutationObserverClass));
}

bool observerObserve(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrDomMutationObserver* observer = thisObserver(call);
    PrDomNode* target = observer != nullptr ? argNode(call, 0) : nullptr;
    if (target == nullptr)
        return false;
    // MutationObserverInit (dom/#dictdef-mutationobserverinit), whose members convert in their names' order
    // (webidl/#js-dictionary): attributeFilter, a sequence<DOMString> whose names the filter copies, first.
    PrJsValue options = prJsCallArg(call, 1);
    PrDomMutationObserverInit init = prDomMutationObserverInitDefault();
    RawArray<PrRawString> filter{};
    bool ok = true;
    if (prJsValueObject(options) != nullptr) {
        PrJsValue names = prJsUndefined();
        ok = prJsValueProperty(realm, options, "attributeFilter", &names);
        if (ok && !prJsValueIsUndefined(names)) {
            init.hasAttributeFilter = true;
            struct Gather {
                PrJsRealm* realm;
                RawArray<PrRawString>* filter;
            } gather = {realm, &filter};
            ok = prJsValueSequence(realm, names, [](void* PR_NULLABLE context, PrJsValue item) {
                Gather* into = static_cast<Gather*>(context);
                PrStringView name = {};
                if (!prJsValueToString(into->realm, item, &name))
                    return false;
                into->filter->push(prRawStringCopy(name));
                return true;
            }, &gather);
        }
        ok =
            ok && boolProperty(realm, options, "attributeOldValue", &init.attributeOldValue, &init.hasAttributeOldValue) &&
            boolProperty(realm, options, "attributes", &init.attributes, &init.hasAttributes) &&
            boolProperty(realm, options, "characterData", &init.characterData, &init.hasCharacterData) &&
            boolProperty(realm, options, "characterDataOldValue", &init.characterDataOldValue,
                &init.hasCharacterDataOldValue) && boolProperty(realm, options, "childList", &init.childList, nullptr) &&
            boolProperty(realm, options, "subtree", &init.subtree, nullptr);
    }
    PrStatus status = PrStatus_Ok;
    if (ok) {
        RawArray<PrStringView> views{};
        for (uint32_t i = 0; i < filter.count; ++i)
            views.push(prRawStringView(&filter.data[i]));
        status = prDomMutationObserverObserve(observer, target, &init, views.data, views.count);
        views.reset();
    }
    for (uint32_t i = 0; i < filter.count; ++i)
        prRawStringReset(&filter.data[i]);
    filter.reset();
    if (!ok)
        return false;
    if (status != PrStatus_Ok)
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "the options of observe() observe nothing");
    return true;
}

bool observerDisconnect(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomMutationObserver* observer = thisObserver(call);
    if (observer != nullptr)
        prDomMutationObserverDisconnect(observer);
    return observer != nullptr;
}

PrStringView mutationTypeName(PrDomMutationType type) {
    switch (type) {
        case PrDomMutationType_Attributes:
            return "attributes";
        case PrDomMutationType_CharacterData:
            return "characterData";
        default:
            return "childList";
    }
}

// Returns a new static NodeList of the nodes that a mutation record added or removed.
PrJsValue recordNodes(DomJs* binding, PrDomMutationRecord* record, bool added) {
    PrDomNodeList* list = prDomNodeListCreate();
    if (added)
        prDomMutationRecordAddedNodes(record, list);
    else
        prDomMutationRecordRemovedNodes(record, list);
    Collection* collection = allocZeroed<Collection>();
    collection->kind = CollectionKind_StaticNodeList;
    collection->list = list;
    collection->node = prDomMutationRecordTarget(record);
    collection->binding = binding;
    return prJsObjectValue(prJsWrap(binding->realm, &kDomJsNodeListClass, collection));
}

// Takes the observer's pending records and returns them as an array of MutationRecord objects. Each record's addedNodes
// and removedNodes lists are created once and stored on its wrapper ([SameObject]).
PrJsObject* takeRecords(DomJs* binding, PrDomMutationObserver* observer) {
    PrJsObject* records = prJsObjectCreateArray(binding->realm);
    for (;;) {
        PrDomMutationRecord* record = prDomMutationRecordCreate();
        if (!prDomMutationObserverTakeRecord(observer, record)) {
            prDomMutationRecordDestroy(record);
            break;
        }
        PrJsObject* wrapper = prJsWrap(binding->realm, &kMutationRecordClass, record);
        prJsWrapperSetInternal(wrapper, kInternalAddedNodes, recordNodes(binding, record, true));
        prJsWrapperSetInternal(wrapper, kInternalRemovedNodes, recordNodes(binding, record, false));
        prJsArrayPush(records, prJsObjectValue(wrapper));
    }
    return records;
}

template <uint32_t Internal>
bool recordList(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    if (self(call, &kMutationRecordClass) == nullptr)
        return false;
    return prJsCallReturn(call, prJsWrapperInternal(prJsCallThisWrapper(call), Internal));
}

bool observerTakeRecords(void* PR_NULLABLE context, PrJsCall* call) {
    PrDomMutationObserver* observer = thisObserver(call);
    return observer != nullptr && prJsCallReturn(call, prJsObjectValue(takeRecords(bindingOf(context), observer)));
}

void observerInvoke(void* PR_NULLABLE context, PrDomMutationObserver* observer) {
    DomJs* binding = bindingOf(context);
    uint32_t scope = prJsScopeBegin(binding->heap);
    PrJsObject* wrapper = prJsWrap(binding->realm, &kMutationObserverClass, observer);
    PrJsValue callback = prJsWrapperInternal(wrapper, kInternalCallback);
    PrJsValue args[2] = {prJsObjectValue(takeRecords(binding, observer)), prJsObjectValue(wrapper)};
    PrJsRealm* realm = callbackRealm(binding, callback);
    if (!prJsCall(binding->realm, callback, args[1], args, 2, nullptr))
        reportCallbackException(binding, realm);
    prJsScopeEnd(binding->heap, scope);
}

// ---------------------------------------------------------------------------------------------------------------------
// DOMImplementation and DocumentType

// The traits of the interface types that generated members take and return (webidl_js_binding.h).
struct DocumentTypeTraits : WebIdlJsTraits {
    using Native = PrDomDocumentType*;
    static const PrJsHostClass* hostClass() {
        return &kDocumentTypeClass;
    }
    static PrDomDocumentType* fromHandle(void* handle) {
        return prDomDocumentTypeQuery(targetOf(handle));
    }
    static PrJsValue toValue(void* PR_NULLABLE context, PrDomDocumentType* PR_NULLABLE doctype) {
        return nodeValue(bindingOf(context), prDomDocumentTypeAsNode(doctype));
    }
};

struct DocumentTraits : WebIdlJsTraits {
    using Native = PrDomDocument*;
    static const PrJsHostClass* hostClass() {
        return &kDomJsDocumentClass;
    }
    static PrDomDocument* fromHandle(void* handle) {
        return prDomDocumentQuery(targetOf(handle));
    }
    static PrJsValue toValue(void* PR_NULLABLE context, PrDomDocument* PR_NULLABLE document) {
        return nodeValue(bindingOf(context), prDomDocumentAsNode(document));
    }
    static void release(PrDomDocument* document) {
        prDomDocumentRelease(document);
    }
};

struct ImplementationTraits : WebIdlJsTraits {
    using Native = PrDomImplementation*;
    static const PrJsHostClass* hostClass() {
        return &kImplementationClass;
    }
    static PrDomImplementation* fromHandle(void* handle) {
        return prDomDocumentImplementation(implementationOf(handle)->document);
    }
};

struct NodeTraits : WebIdlJsTraits {
    using Native = PrDomNode*;
    static constexpr const PrJsHostClass* hostClass() {
        return &kDomJsNodeClass;
    }
    static PrDomNode* fromHandle(void* handle) {
        return nodeOf(handle);
    }
    static void* toHandle(PrDomNode* node) {
        return prDomNodeAsEventTarget(node);
    }
    static PrJsValue toValue(void* PR_NULLABLE context, PrDomNode* PR_NULLABLE node) {
        return nodeValue(bindingOf(context), node);
    }
    static void release(PrDomNode* node) {
        prDomNodeRelease(node);
    }
};

struct ElementTraits : WebIdlJsTraits {
    using Native = PrDomElement*;
    static const PrJsHostClass* hostClass() {
        return &kDomJsElementClass;
    }
    static PrDomElement* fromHandle(void* handle) {
        return prDomElementQuery(targetOf(handle));
    }
    static PrJsValue toValue(void* PR_NULLABLE context, PrDomElement* PR_NULLABLE element) {
        return nodeValue(bindingOf(context), prDomElementAsNode(element));
    }
};

struct EventTraits : WebIdlJsTraits {
    using Native = PrDomEvent*;
    static const PrJsHostClass* hostClass() {
        return &kDomJsEventClass;
    }
    static PrDomEvent* fromHandle(void* handle) {
        return static_cast<PrDomEvent*>(handle);
    }
    static PrJsValue toValue(void* PR_NULLABLE context, PrDomEvent* event) {
        return prJsObjectValue(prJsWrap(bindingOf(context)->realm, eventClassOf(bindingOf(context), event), event));
    }
    static void release(PrDomEvent* event) {
        prDomEventRelease(event);
    }
};

struct EventTargetTraits : WebIdlJsTraits {
    using Native = PrDomEventTarget*;
    static const PrJsHostClass* hostClass() {
        return &kDomJsEventTargetClass;
    }
    static PrDomEventTarget* fromHandle(void* handle) {
        return targetOf(handle);
    }
    static PrJsValue toValue(void* PR_NULLABLE context, PrDomEventTarget* PR_NULLABLE target) {
        return wrapValue(bindingOf(context), target);
    }
};

// Event.initEvent(type, bubbles, cancelable). The two flags are optional (dom/#dom-event-initevent).
void eventInitEvent(PrDomEvent* event, PrStringView type, bool bubbles, bool cancelable) {
    prDomEventInitEvent(event, type, bubbles, cancelable);
}

// Traits for NodeIterator and TreeWalker. If a filter throws, the traversal stops with the exception pending, and the
// method rethrows that exception unchanged.
struct TraversalErrors {
    static bool throwStatus(PrJsCall* call, PrStatus status) {
        if (prJsExceptionPending(prJsRealmHeap(prJsCallRealm(call))))
            return false;
        return webIdlJsThrowStatus(call, status);
    }
};

struct NodeIteratorTraits : TraversalErrors {
    using Native = PrDomNodeIterator*;
    static const PrJsHostClass* hostClass() {
        return &kNodeIteratorClass;
    }
    static PrDomNodeIterator* fromHandle(void* handle) {
        return static_cast<PrDomNodeIterator*>(handle);
    }
};

struct TreeWalkerTraits : TraversalErrors {
    using Native = PrDomTreeWalker*;
    static const PrJsHostClass* hostClass() {
        return &kTreeWalkerClass;
    }
    static PrDomTreeWalker* fromHandle(void* handle) {
        return static_cast<PrDomTreeWalker*>(handle);
    }
};

// Runs a script filter (dom/#concept-node-filter). The filter is a function or an object with an acceptNode method, and
// its result is converted to an unsigned short. If the filter throws, the traversal stops and the exception stays
// pending for the method that started the traversal.
PrDomNodeFilterResult filterInvoke(void* PR_NULLABLE context, PrDomNode* node) {
    FilterContext* filter = static_cast<FilterContext*>(context);
    DomJs* binding = filter->binding;
    PrJsRealm* realm = binding->realm;
    PrJsValue value = prJsWrapperInternal(filter->wrapper, kInternalFilter);
    PrJsValue argument = nodeValue(binding, node);
    PrJsValue function = value;
    PrJsValue receiver = prJsUndefined();
    PrJsValue answer = prJsUndefined();
    double number = 0;
    bool callable = prJsValueIsCallable(value);
    if (!callable) {
        receiver = value;
        if (!prJsValueProperty(realm, value, "acceptNode", &function))
            return PrDomNodeFilterResult_Abandon;
        if (!prJsValueIsCallable(function)) {
            prJsThrowError(realm, PrJsErrorKind_TypeError, "a NodeFilter has an acceptNode method");
            return PrDomNodeFilterResult_Abandon;
        }
    }
    if (!prJsCall(realm, function, receiver, &argument, 1, &answer) || !prJsValueToNumber(realm, answer, &number))
        return PrDomNodeFilterResult_Abandon;
    double integer = 0;
    webIdlJsToInteger(realm, prJsNumber(number), 16, false, &integer);
    return PrDomNodeFilterResult(integer);
}

// Document.createNodeIterator() and, if Walker is true, Document.createTreeWalker()
// (dom/#dom-document-createnodeiterator, dom/#dom-document-createtreewalker).
template <bool Walker>
bool documentCreateTraversal(void* PR_NULLABLE context, PrJsCall* call) {
    DomJs* binding = bindingOf(context);
    PrJsRealm* realm = prJsCallRealm(call);
    if (thisDocument(call) == nullptr)
        return false;
    PrDomNode* root = prDomJsNodeFromValue(prJsCallArg(call, 0));
    if (root == nullptr)
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "the argument is not a Node");
    double show = double(kPrDomNodeShowAll);
    if (!prJsValueIsUndefined(prJsCallArg(call, 1)) && !webIdlJsToInteger(realm, prJsCallArg(call, 1), 32, false, &show))
        return false;
    PrJsValue value = prJsCallArg(call, 2);
    bool hasFilter = !prJsValueIsNull(value) && !prJsValueIsUndefined(value);
    if (hasFilter && prJsValueObject(value) == nullptr)
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "a NodeFilter is an object or a function");
    FilterContext* filterContext = nullptr;
    PrDomNodeFilter filter = {};
    if (hasFilter) {
        filterContext = allocZeroed<FilterContext>();
        filterContext->binding = binding;
        filter = {
            .invoke = filterInvoke,
            .context = filterContext,
            .release = [](void* PR_NULLABLE data) { prMemoryFree(data); },
        };
    }
    void* traversal = nullptr;
    if (Walker)
        traversal = prDomTreeWalkerCreate(root, uint32_t(show), hasFilter ? &filter : nullptr);
    else
        traversal = prDomNodeIteratorCreate(root, uint32_t(show), hasFilter ? &filter : nullptr);
    PrJsObject* wrapper = prJsWrap(binding->realm, Walker ? &kTreeWalkerClass : &kNodeIteratorClass, traversal);
    if (filterContext != nullptr)
        filterContext->wrapper = wrapper;
    prJsWrapperSetInternal(wrapper, kInternalFilter, hasFilter ? value : prJsNull());
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

// Returns the traversal's filter, which its wrapper stores.
template <const PrJsHostClass* Class>
bool traversalFilter(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    if (self(call, Class) == nullptr)
        return false;
    return prJsCallReturn(call, prJsWrapperInternal(prJsCallThisWrapper(call), kInternalFilter));
}

// NodeIterator.detach(), which does nothing (dom/#dom-nodeiterator-detach).
void nodeIteratorDetach(PrDomNodeIterator*) {}

struct TokenListTraits : WebIdlJsTraits {
    using Native = PrDomTokenList*;
    static const PrJsHostClass* hostClass() {
        return &kTokenListClass;
    }
    static PrDomTokenList* fromHandle(void* handle) {
        return static_cast<PrDomTokenList*>(collectionOf(handle)->list);
    }
};

struct MutationRecordTraits : WebIdlJsTraits {
    using Native = PrDomMutationRecord*;
    static const PrJsHostClass* hostClass() {
        return &kMutationRecordClass;
    }
    static PrDomMutationRecord* fromHandle(void* handle) {
        return static_cast<PrDomMutationRecord*>(handle);
    }
};

struct ShadowRootTraits : WebIdlJsTraits {
    using Native = PrDomShadowRoot*;
    static const PrJsHostClass* hostClass() {
        return &kDomJsShadowRootClass;
    }
    static PrDomShadowRoot* fromHandle(void* handle) {
        return prDomShadowRootQuery(targetOf(handle));
    }
    static PrJsValue toValue(void* PR_NULLABLE context, PrDomShadowRoot* PR_NULLABLE shadow) {
        return nodeValue(bindingOf(context), prDomShadowRootAsNode(shadow));
    }
};

// DOMTokenList.toggle(token, force). `force` is optional (dom/#dom-domtokenlist-toggle).
bool tokenListToggle(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomTokenList* list = thisTokenList(call);
    PrStringView token = {};
    if (list == nullptr || !argText(call, 0, &token))
        return false;
    bool given = !prJsValueIsUndefined(prJsCallArg(call, 1));
    bool force = prJsValueToBoolean(prJsCallArg(call, 1));
    bool present = false;
    PrStatus status = prDomTokenListToggle(list, token, given ? &force : nullptr, &present);
    return status == PrStatus_Ok ? prJsCallReturn(call, prJsBool(present)) : webIdlJsThrowStatus(call, status);
}

// DOMTokenList.supports(token). Throws a TypeError if the attribute defines no supported tokens
// (dom/#dom-domtokenlist-supports).
bool tokenListSupports(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomTokenList* list = thisTokenList(call);
    PrStringView token = {};
    if (list == nullptr || !argText(call, 0, &token))
        return false;
    bool supported = false;
    PrStatus status = prDomTokenListSupports(list, token, &supported);
    if (status == PrStatus_WrongType)
        return prJsThrowError(prJsCallRealm(call), PrJsErrorKind_TypeError, "the attribute has no supported tokens");
    return status == PrStatus_Ok ? prJsCallReturn(call, prJsBool(supported)) : webIdlJsThrowStatus(call, status);
}

PrStringView mutationRecordType(PrDomMutationRecord* record) {
    return mutationTypeName(prDomMutationRecordType(record));
}

// Element.attachShadow(init) (dom/#dom-element-attachshadow). The init dictionary must have a mode.
bool elementAttachShadow(void* PR_NULLABLE context, PrJsCall* call) {
    PrDomElement* element = thisElement(call);
    if (element == nullptr)
        return false;
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsValue init = prJsCallArg(call, 0);
    if (prJsValueObject(init) == nullptr)
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "a ShadowRootInit is an object");
    PrJsValue mode = prJsUndefined();
    PrJsValue assignment = prJsUndefined();
    PrStringView modeText = {};
    PrStringView assignmentText = {};
    PrDomShadowRootInit desc = prDomShadowRootInitDefault(PrDomShadowRootMode_Open);
    // The members in order (webidl/#es-dictionary), each converted as it is read: a required one throws for undefined,
    // and an enumeration's for a value that is none of its own.
    bool ok = boolProperty(realm, init, "clonable", &desc.clonable, nullptr) &&
        boolProperty(realm, init, "delegatesFocus", &desc.delegatesFocus, nullptr) &&
        prJsValueProperty(realm, init, "mode", &mode);
    if (ok && prJsValueIsUndefined(mode))
        ok = prJsThrowError(realm, PrJsErrorKind_TypeError, "a ShadowRootInit has a mode");
    ok = ok && prJsValueToString(realm, mode, &modeText);
    if (ok && modeText == "closed")
        desc.mode = PrDomShadowRootMode_Closed;
    else if (ok && modeText != "open")
        ok = prJsThrowError(realm, PrJsErrorKind_TypeError, "a ShadowRootMode is open or closed");
    ok = ok && boolProperty(realm, init, "serializable", &desc.serializable, nullptr) &&
        prJsValueProperty(realm, init, "slotAssignment", &assignment) &&
        (prJsValueIsUndefined(assignment) || prJsValueToString(realm, assignment, &assignmentText));
    if (ok && assignmentText == "manual")
        desc.slotAssignment = PrDomSlotAssignmentMode_Manual;
    else if (ok && assignmentText.data != nullptr && assignmentText != "named")
        ok = prJsThrowError(realm, PrJsErrorKind_TypeError, "a SlotAssignmentMode is named or manual");
    if (!ok)
        return false;
    PrDomShadowRoot* shadow = nullptr;
    PrStatus status = prDomElementAttachShadow(element, &desc, &shadow);
    if (status != PrStatus_Ok)
        return webIdlJsThrowStatus(call, status);
    return prJsCallReturn(call, nodeValue(bindingOf(context), prDomShadowRootAsNode(shadow)));
}

PrStringView shadowRootMode(PrDomShadowRoot* shadow) {
    return prDomShadowRootMode(shadow) == PrDomShadowRootMode_Closed ? "closed" : "open";
}

PrStringView shadowRootSlotAssignment(PrDomShadowRoot* shadow) {
    return prDomShadowRootSlotAssignment(shadow) == PrDomSlotAssignmentMode_Manual ? "manual" : "named";
}

struct CharacterDataTraits : WebIdlJsTraits {
    using Native = PrDomCharacterData*;
    static const PrJsHostClass* hostClass() {
        return &kCharacterDataClass;
    }
    static PrDomCharacterData* fromHandle(void* handle) {
        return prDomCharacterDataQuery(targetOf(handle));
    }
};

struct TextTraits : WebIdlJsTraits {
    using Native = PrDomText*;
    static const PrJsHostClass* hostClass() {
        return &kTextClass;
    }
    static PrDomText* fromHandle(void* handle) {
        return prDomTextQuery(targetOf(handle));
    }
    static PrJsValue toValue(void* PR_NULLABLE context, PrDomText* PR_NULLABLE text) {
        return nodeValue(bindingOf(context), prDomTextAsNode(text));
    }
    static void release(PrDomText* text) {
        prDomNodeRelease(prDomTextAsNode(text));
    }
};

struct CommentTraits : WebIdlJsTraits {
    using Native = PrDomComment*;
    static PrJsValue toValue(void* PR_NULLABLE context, PrDomComment* PR_NULLABLE comment) {
        return nodeValue(bindingOf(context), prDomCommentAsNode(comment));
    }
    static void release(PrDomComment* comment) {
        prDomNodeRelease(prDomCommentAsNode(comment));
    }
};

struct ProcessingInstructionTraits : WebIdlJsTraits {
    using Native = PrDomProcessingInstruction*;
    static const PrJsHostClass* hostClass() {
        return &kProcessingInstructionClass;
    }
    static PrDomProcessingInstruction* fromHandle(void* handle) {
        return prDomProcessingInstructionQuery(targetOf(handle));
    }
    static PrJsValue toValue(void* PR_NULLABLE context, PrDomProcessingInstruction* PR_NULLABLE instruction) {
        return nodeValue(bindingOf(context), prDomProcessingInstructionAsNode(instruction));
    }
    static void release(PrDomProcessingInstruction* instruction) {
        prDomNodeRelease(prDomProcessingInstructionAsNode(instruction));
    }
};

struct AttrTraits : WebIdlJsTraits {
    using Native = PrDomAttr*;
    static const PrJsHostClass* hostClass() {
        return &kAttrClass;
    }
    static PrDomAttr* fromHandle(void* handle) {
        return prDomAttrQuery(targetOf(handle));
    }
    static PrJsValue toValue(void* PR_NULLABLE context, PrDomAttr* PR_NULLABLE attr) {
        return nodeValue(bindingOf(context), prDomAttrAsNode(attr));
    }
    static void release(PrDomAttr* attr) {
        prDomNodeRelease(prDomAttrAsNode(attr));
    }
};

struct DocumentFragmentTraits : WebIdlJsTraits {
    using Native = PrDomDocumentFragment*;
    static const PrJsHostClass* hostClass() {
        return &kDomJsDocumentFragmentClass;
    }
    static PrDomDocumentFragment* fromHandle(void* handle) {
        return prDomDocumentFragmentQuery(targetOf(handle));
    }
    static PrJsValue toValue(void* PR_NULLABLE context, PrDomDocumentFragment* PR_NULLABLE fragment) {
        return nodeValue(bindingOf(context), prDomDocumentFragmentAsNode(fragment));
    }
    static void release(PrDomDocumentFragment* fragment) {
        prDomNodeRelease(prDomDocumentFragmentAsNode(fragment));
    }
};

// Traits for ranges. RangeTraits<&kDomJsAbstractRangeClass> accepts both live and static ranges, for AbstractRange's
// members. RangeTraits<&kRangeClass> accepts only live ranges, for Range's members.
template <const PrJsHostClass* Class>
struct RangeTraits : WebIdlJsTraits {
    using Native = PrDomRange*;
    static const PrJsHostClass* hostClass() {
        return Class;
    }
    static PrDomRange* fromHandle(void* handle) {
        return static_cast<PrDomRange*>(handle);
    }
    static PrJsValue toValue(void* PR_NULLABLE context, PrDomRange* range) {
        return prJsObjectValue(wrapRange(bindingOf(context), range));
    }
    static void release(PrDomRange* range) {
        prDomRangeRelease(range);
    }
};

using AbstractRangeTraits = RangeTraits<&kDomJsAbstractRangeClass>;
using LiveRangeTraits = RangeTraits<&kRangeClass>;

// Adapters for Node's tree mutations (dom/#dom-node-insertbefore and the methods after it). Each one returns the node
// that it inserts or removes.
PrStatus nodeInsertBefore(PrDomNode* parent, PrDomNode* node, PrDomNode* PR_NULLABLE child, PrDomNode** out) {
    *out = node;
    return prDomNodeInsertBefore(parent, node, child);
}

PrStatus nodeAppendChild(PrDomNode* parent, PrDomNode* node, PrDomNode** out) {
    *out = node;
    return prDomNodeAppendChild(parent, node);
}

PrStatus nodeReplaceChild(PrDomNode* parent, PrDomNode* node, PrDomNode* child, PrDomNode** out) {
    *out = child;
    return prDomNodeReplaceChild(parent, node, child);
}

PrStatus nodeRemoveChild(PrDomNode* parent, PrDomNode* child, PrDomNode** out) {
    *out = child;
    return prDomNodeRemoveChild(parent, child);
}

bool nodeIsSameNode(PrDomNode* node, PrDomNode* PR_NULLABLE other) {
    return node == other;
}

// getRootNode(options), whose options say whether to cross shadow roots (dom/#dom-node-getrootnode).
bool nodeGetRootNode(void* PR_NULLABLE context, PrJsCall* call) {
    PrDomNode* node = thisNode(call);
    if (node == nullptr)
        return false;
    bool composed = false;
    PrJsValue options = prJsCallArg(call, 0);
    if (!prJsValueIsUndefined(options) && !prJsValueIsNull(options) &&
            !boolProperty(prJsCallRealm(call), options, "composed", &composed, nullptr))
        return false;
    return prJsCallReturn(call, nodeValue(bindingOf(context), prDomNodeGetRootNode(node, composed)));
}

// Runs a ParentNode or ChildNode method whose arguments are nodes or strings, (Node or DOMString)...
// (dom/#convert-nodes-into-a-node).
using NodesFn = PrStatus (*)(PrDomNode* node, const PrDomNodeOrString* PR_NULLABLE nodes, uint32_t count);

template <NodesFn Fn>
bool nodesOrStrings(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomNode* node = thisNode(call);
    if (node == nullptr)
        return false;
    uint32_t count = prJsCallArgCount(call);
    RawArray<PrDomNodeOrString> items{};
    items.resize(count);
    bool ok = true;
    for (uint32_t i = 0; i < count && ok; ++i) {
        items.data[i] = {.node = prDomJsNodeFromValue(prJsCallArg(call, i)), .string = {}};
        if (items.data[i].node == nullptr)
            ok = argText(call, i, &items.data[i].string);
    }
    PrStatus status = ok ? Fn(node, items.data, items.count) : PrStatus_Ok;
    items.reset();
    return ok && (status == PrStatus_Ok || webIdlJsThrowStatus(call, status));
}

// ParentNode.children. The collection is created once and stored on the node's wrapper ([SameObject]).
bool nodeChildren(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomNode* node = thisNode(call);
    if (node == nullptr)
        return false;
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    return prJsCallReturn(call, sameCollection(wrapper, kInternalChildren, CollectionKind_HtmlCollection,
        [](PrDomNode* parent) -> void* { return prDomHtmlCollectionCreateChildren(parent); }, node));
}

// getElementsByTagName() and getElementsByClassName() of a document or an element. Each call returns a new collection.
using CollectionFn = PrDomHtmlCollection* (*)(PrDomNode* root, PrStringView text);

// Returns a new HTMLCollection wrapper of `list`, a collection under `node`.
bool newHtmlCollection(DomJs* binding, PrJsCall* call, PrDomNode* node, PrDomHtmlCollection* list) {
    Collection* collection = allocZeroed<Collection>();
    collection->kind = CollectionKind_HtmlCollection;
    collection->list = list;
    collection->node = node;
    collection->binding = binding;
    return prJsCallReturn(call, prJsObjectValue(prJsWrap(binding->realm, &kDomJsHtmlCollectionClass, collection)));
}

template <CollectionFn Fn>
bool nodeElementsBy(void* PR_NULLABLE context, PrJsCall* call) {
    PrDomNode* node = thisNode(call);
    PrStringView text = {};
    if (node == nullptr || !argText(call, 0, &text))
        return false;
    return newHtmlCollection(bindingOf(context), call, node, Fn(node, text));
}

// getElementsByTagNameNS() of a document or an element, whose namespace is a nullable DOMString, which undefined leaves
// null. Each call returns a new collection.
bool nodeElementsByTagNameNs(void* PR_NULLABLE context, PrJsCall* call) {
    PrDomNode* node = thisNode(call);
    PrJsValue space = prJsCallArg(call, 0);
    PrStringView spaceText = {};
    PrStringView localName = {};
    if (node == nullptr || !(prJsValueIsNull(space) || prJsValueIsUndefined(space) || argText(call, 0, &spaceText)) ||
            !argText(call, 1, &localName))
        return false;
    return newHtmlCollection(bindingOf(context), call, node,
        prDomHtmlCollectionCreateByTagNameNs(node, spaceText, localName));
}

// Element.attributes. The NamedNodeMap is created once and stored on the element's wrapper ([SameObject]).
bool elementAttributes(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomElement* element = thisElement(call);
    if (element == nullptr)
        return false;
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    return prJsCallReturn(call, sameCollection(wrapper, kInternalAttributes, CollectionKind_NamedNodeMap,
        [](PrDomNode*) -> void* { return nullptr; }, prDomElementAsNode(element)));
}

struct NamedNodeMapTraits : WebIdlJsTraits {
    using Native = PrDomElement*;
    static const PrJsHostClass* hostClass() {
        return &kNamedNodeMapClass;
    }
    static PrDomElement* fromHandle(void* handle) {
        return prDomElementQuery(prDomNodeAsEventTarget(collectionOf(handle)->node));
    }
};

PrDomAttr* PR_NULLABLE namedNodeMapItem(PrDomElement* element, uint32_t index) {
    return prDomElementAttributeAt(element, index);
}

// Element.getAttributeNames(): returns a new array of the attribute names (dom/#dom-element-getattributenames).
bool elementGetAttributeNames(void* PR_NULLABLE context, PrJsCall* call) {
    DomJs* binding = bindingOf(context);
    PrDomElement* element = thisElement(call);
    if (element == nullptr)
        return false;
    uint32_t count = prDomElementGetAttributeNames(element, nullptr, 0);
    RawArray<PrRawString> names{};
    names.resize(count);
    prDomElementGetAttributeNames(element, names.data, count);
    PrJsObject* array = prJsObjectCreateArray(binding->realm);
    for (uint32_t i = 0; i < count; ++i) {
        prJsArrayPush(array, textValue(binding, prRawStringView(&names.data[i])));
        prRawStringReset(&names.data[i]);
    }
    names.reset();
    return prJsCallReturn(call, prJsObjectValue(array));
}

// Element.toggleAttribute(qualifiedName, force). `force` is optional (dom/#dom-element-toggleattribute).
bool elementToggleAttribute(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomElement* element = thisElement(call);
    PrStringView name = {};
    if (element == nullptr || !argText(call, 0, &name))
        return false;
    bool given = !prJsValueIsUndefined(prJsCallArg(call, 1));
    bool force = prJsValueToBoolean(prJsCallArg(call, 1));
    bool present = false;
    PrStatus status = prDomElementToggleAttribute(element, name, given ? &force : nullptr, &present);
    return status == PrStatus_Ok ? prJsCallReturn(call, prJsBool(present)) : webIdlJsThrowStatus(call, status);
}

PrStatus elementInsertAdjacentElement(PrDomElement* target, PrStringView where, PrDomElement* element,
        PrDomElement* PR_NULLABLE* PR_NONNULL out) {
    PrDomInsertPosition position = 0;
    PrStatus status = prDomInsertPositionParse(where, &position);
    return status == PrStatus_Ok ? prDomElementInsertAdjacentElement(target, position, element, out) : status;
}

PrStatus elementInsertAdjacentText(PrDomElement* element, PrStringView where, PrStringView data) {
    PrDomInsertPosition position = 0;
    PrStatus status = prDomInsertPositionParse(where, &position);
    return status == PrStatus_Ok ? prDomElementInsertAdjacentText(element, position, data) : status;
}

PrStatus elementRemoveAttributeNode(PrDomElement* element, PrDomAttr* attr, PrDomAttr** out) {
    *out = attr;
    return prDomElementRemoveAttributeNode(element, attr);
}

PrStatus documentAdoptNode(PrDomDocument* document, PrDomNode* node, PrDomNode** out) {
    *out = node;
    return prDomDocumentAdoptNode(document, node);
}

// Document.compatMode: "BackCompat" in quirks mode, otherwise "CSS1Compat" (dom/#dom-document-compatmode).
PrStringView documentCompatMode(PrDomDocument* document) {
    return prDomDocumentQuirks(document) ? "BackCompat" : "CSS1Compat";
}

bool attrSpecified(PrDomAttr*) {
    return true;
}

// Returns the document of the window in which a node constructor runs. Constructors such as new Text() create their
// nodes in that document (dom/#dom-text-text).
PrDomDocument* PR_NULLABLE windowDocument(PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsValue document = prJsUndefined();
    if (!prJsValueProperty(realm, prJsObjectValue(prJsRealmGlobal(realm)), "document", &document))
        return nullptr;
    PrDomNode* node = prDomJsNodeFromValue(document);
    PrDomDocument* owner = node != nullptr ? prDomDocumentQuery(prDomNodeAsEventTarget(node)) : nullptr;
    if (owner == nullptr)
        prJsThrowError(realm, PrJsErrorKind_TypeError, "the constructor needs a window's document");
    return owner;
}

// The constructors of Text, Comment and DocumentFragment. Each creates its node in the window's document.
template <typename Make>
bool constructNode(void* PR_NULLABLE context, PrJsCall* call, Make make) {
    if (!prJsCallIsConstruct(call))
        return prJsThrowError(prJsCallRealm(call), PrJsErrorKind_TypeError, "a constructor must be called with new");
    PrDomDocument* document = windowDocument(call);
    PrStringView data = "";
    if (document == nullptr || (!prJsValueIsUndefined(prJsCallArg(call, 0)) && !argText(call, 0, &data)))
        return false;
    PrDomNode* node = make(document, data);
    return madeNode(bindingOf(context), call, node);
}

bool textConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    return constructNode(context, call, [](PrDomDocument* document, PrStringView data) {
        return prDomTextAsNode(prDomTextCreate(document, data));
    });
}

bool commentConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    return constructNode(context, call, [](PrDomDocument* document, PrStringView data) {
        return prDomCommentAsNode(prDomCommentCreate(document, data));
    });
}

bool fragmentConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    return constructNode(context, call, [](PrDomDocument* document, PrStringView) {
        return prDomDocumentFragmentAsNode(prDomDocumentFragmentCreate(document));
    });
}

// Constructs an XML document with the same origin as the window's document (dom/#dom-document-document).
bool documentConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    if (!prJsCallIsConstruct(call))
        return prJsThrowError(prJsCallRealm(call), PrJsErrorKind_TypeError, "Document must be called with new");
    PrDomDocument* window = windowDocument(call);
    if (window == nullptr)
        return false;
    PrDomDocument* document = nullptr;
    PrStatus status = prDomDocumentCreateXml(prDomDocumentImplementation(window), "", "", nullptr, &document);
    if (status != PrStatus_Ok)
        return webIdlJsThrowStatus(call, status);
    return madeNode(bindingOf(context), call, prDomDocumentAsNode(document));
}

// Document.createEvent(interface): creates an uninitialized event of the named interface, created now on the realm's
// clock (dom/#dom-document-createevent).
bool documentCreateEvent(void* PR_NULLABLE context, PrJsCall* call) {
    DomJs* binding = bindingOf(context);
    PrStringView interface = {};
    if (thisDocument(call) == nullptr || !argText(call, 0, &interface))
        return false;
    PrDomEventKind kind = PrDomEventKind_Event;
    if (!prDomEventKindFromInterface(interface, &kind))
        return webIdlJsThrowStatus(call, PrStatus_NotSupported);
    PrDomEvent* event = nullptr;
    PrClockTime now = prClockNow(prJsRealmClock(binding->realm));
    PrStatus status = prDomEventCreateUninitialized(kind, now, &event);
    if (status != PrStatus_Ok)
        return webIdlJsThrowStatus(call, status);
    prJsCallReturn(call, prJsObjectValue(prJsWrap(binding->realm, eventClassOf(binding, event), event)));
    prDomEventRelease(event);
    return true;
}

// The steps of the members that are not one call of the DOM's.
template <PrDomRangeSide Side>
PrStatus rangeSetBeside(PrDomRange* range, PrDomNode* node) {
    return prDomRangeSetBeside(range, Side, node);
}

PrStatus rangeCompareBoundaryPoints(PrDomRange* range, uint16_t how, PrDomRange* source, int16_t* out) {
    if (how > PrDomRangeHow_EndToStart)
        return PrStatus_NotSupported;
    int8_t order = 0;
    PrStatus status = prDomRangeCompareBoundaryPoints(range, PrDomRangeHow(how), source, &order);
    *out = order;
    return status;
}

PrStatus rangeComparePoint(PrDomRange* range, PrDomNode* node, uint32_t offset, int16_t* out) {
    int8_t order = 0;
    PrStatus status = prDomRangeComparePoint(range, node, offset, &order);
    *out = order;
    return status;
}

// detach() does nothing (dom/#dom-range-detach).
void rangeDetach(PrDomRange*) {}

// new Range() is a range collapsed at the start of the window's document (dom/#dom-range-range).
bool rangeConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "Range must be called with new");
    PrDomDocument* owner = globalDocument(bindingOf(context));
    if (owner == nullptr)
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "Range needs a window's document");
    PrDomRange* range = prDomRangeCreate(owner);
    prJsCallReturn(call, LiveRangeTraits::toValue(context, range));
    prDomRangeRelease(range);
    return true;
}

// dom/#dom-staticrange-staticrange, from a StaticRangeInit, whose members are all required and are read in
// lexicographic order (webidl/#js-dictionary).
bool staticRangeConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "StaticRange must be called with new");
    PrJsValue init = prJsCallArg(call, 0);
    if (prJsValueObject(init) == nullptr && !prJsValueIsUndefined(init) && !prJsValueIsNull(init))
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "The init is not a dictionary");
    // endContainer, endOffset, startContainer, startOffset.
    constexpr PrStringView kMembers[] = {"endContainer", "endOffset", "startContainer", "startOffset"};
    PrDomNode* containers[2] = {};
    uint32_t offsets[2] = {};
    for (uint32_t i = 0; i < countOf(kMembers); ++i) {
        PrJsValue value = prJsUndefined();
        if (prJsValueObject(init) != nullptr && !prJsValueProperty(realm, init, kMembers[i], &value))
            return false;
        if (prJsValueIsUndefined(value))
            return prJsThrowError(realm, PrJsErrorKind_TypeError, "A StaticRangeInit needs all of its members");
        uint32_t end = i < 2 ? 1 : 0;
        if (i % 2 == 0) {
            containers[end] = prDomJsNodeFromValue(value);
            if (containers[end] == nullptr)
                return prJsThrowError(realm, PrJsErrorKind_TypeError, "A container is not a Node");
        } else if (!prJsValueToUint32(realm, value, &offsets[end])) {
            return false;
        }
    }
    PrDomRange* range = nullptr;
    PrStatus status = prDomRangeCreateStatic(containers[0], offsets[0], containers[1], offsets[1], &range);
    if (status != PrStatus_Ok)
        return webIdlJsThrowStatus(call, status);
    prJsCallReturn(call, prJsObjectValue(wrapRange(bindingOf(context), range)));
    prDomRangeRelease(range);
    return true;
}

// document.implementation, made once for the document's wrapper.
bool documentImplementation(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomDocument* document = thisDocument(call);
    if (document == nullptr)
        return false;
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    PrJsValue kept = jsSameObject(wrapper, kInternalImplementation, [&](PrJsRealm* home) {
        Implementation* implementation = allocZeroed<Implementation>();
        implementation->document = document;
        prDomDocumentRetain(document);
        return prJsObjectValue(prJsWrap(home, &kImplementationClass, implementation));
    });
    return prJsCallReturn(call, kept);
}

// hasFeature() is always true (dom/#dom-domimplementation-hasfeature).
bool implementationHasFeature(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    return prJsCallThisHandle(call, &kImplementationClass) != nullptr && prJsCallReturn(call, prJsBool(true));
}

constexpr PrJsMember kImplementationMembers[] = {
    jsOperation("createDocumentType", 3,
        jsBind<prDomDocumentTypeCreate, DocumentTypeTraits, ImplementationTraits, idl::DomString, idl::DomString,
        idl::DomString>),
    jsOperation("createDocument", 2,
        jsBind<prDomDocumentCreateXml, JsNew<DocumentTraits>, NamespaceErrors<ImplementationTraits>,
        idl::Nullable<idl::DomString>, idl::NullToEmptyString, idl::Nullable<DocumentTypeTraits>>),
    jsOperation("createHTMLDocument", 0,
        jsBind<prDomDocumentCreateHtml, JsNew<DocumentTraits>, ImplementationTraits, idl::Optional<idl::DomString>>),
    jsOperation("hasFeature", 0, implementationHasFeature),
};

constexpr PrJsMember kAbstractRangeMembers[] = {
    jsAttribute("startContainer", jsBind<prDomRangeStartContainer, NodeTraits, AbstractRangeTraits>),
    jsAttribute("startOffset", jsBind<prDomRangeStartOffset, idl::UnsignedLong, AbstractRangeTraits>),
    jsAttribute("endContainer", jsBind<prDomRangeEndContainer, NodeTraits, AbstractRangeTraits>),
    jsAttribute("endOffset", jsBind<prDomRangeEndOffset, idl::UnsignedLong, AbstractRangeTraits>),
    jsAttribute("collapsed", jsBind<prDomRangeCollapsed, idl::Boolean, AbstractRangeTraits>),
};

constexpr PrJsMember kRangeMembers[] = {
    jsAttribute("commonAncestorContainer", jsBind<prDomRangeCommonAncestorContainer, NodeTraits, LiveRangeTraits>),
    jsOperation("setStart", 2, jsBind<prDomRangeSetStart, JsUndefined, LiveRangeTraits, NodeTraits, idl::UnsignedLong>),
    jsOperation("setEnd", 2, jsBind<prDomRangeSetEnd, JsUndefined, LiveRangeTraits, NodeTraits, idl::UnsignedLong>),
    jsOperation("setStartBefore", 1,
        jsBind<rangeSetBeside<PrDomRangeSide_StartBefore>, JsUndefined, LiveRangeTraits, NodeTraits>),
    jsOperation("setStartAfter", 1,
        jsBind<rangeSetBeside<PrDomRangeSide_StartAfter>, JsUndefined, LiveRangeTraits, NodeTraits>),
    jsOperation("setEndBefore", 1,
        jsBind<rangeSetBeside<PrDomRangeSide_EndBefore>, JsUndefined, LiveRangeTraits, NodeTraits>),
    jsOperation("setEndAfter", 1,
        jsBind<rangeSetBeside<PrDomRangeSide_EndAfter>, JsUndefined, LiveRangeTraits, NodeTraits>),
    jsOperation("collapse", 0, jsBind<prDomRangeCollapse, JsUndefined, LiveRangeTraits, idl::Boolean>),
    jsOperation("selectNode", 1, jsBind<prDomRangeSelectNode, JsUndefined, LiveRangeTraits, NodeTraits>),
    jsOperation("selectNodeContents", 1,
        jsBind<prDomRangeSelectNodeContents, JsUndefined, LiveRangeTraits, NodeTraits>),
    jsConstant("START_TO_START", PrDomRangeHow_StartToStart),
    jsConstant("START_TO_END", PrDomRangeHow_StartToEnd),
    jsConstant("END_TO_END", PrDomRangeHow_EndToEnd),
    jsConstant("END_TO_START", PrDomRangeHow_EndToStart),
    jsOperation("compareBoundaryPoints", 2,
        jsBind<rangeCompareBoundaryPoints, idl::Short, LiveRangeTraits, idl::UnsignedShort, LiveRangeTraits>),
    jsOperation("deleteContents", 0, jsBind<prDomRangeDeleteContents, JsUndefined, LiveRangeTraits>),
    jsOperation("extractContents", 0,
        jsBind<prDomRangeExtractContents, JsNew<DocumentFragmentTraits>, LiveRangeTraits>),
    jsOperation("cloneContents", 0, jsBind<prDomRangeCloneContents, JsNew<DocumentFragmentTraits>, LiveRangeTraits>),
    jsOperation("insertNode", 1, jsBind<prDomRangeInsertNode, JsUndefined, LiveRangeTraits, NodeTraits>),
    jsOperation("surroundContents", 1, jsBind<prDomRangeSurroundContents, JsUndefined, LiveRangeTraits, NodeTraits>),
    jsOperation("cloneRange", 0, jsBind<prDomRangeCloneRange, JsNew<LiveRangeTraits>, LiveRangeTraits>),
    jsOperation("detach", 0, jsBind<rangeDetach, JsUndefined, LiveRangeTraits>),
    jsOperation("isPointInRange", 2,
        jsBind<prDomRangeIsPointInRange, idl::Boolean, LiveRangeTraits, NodeTraits, idl::UnsignedLong>),
    jsOperation("comparePoint", 2,
        jsBind<rangeComparePoint, idl::Short, LiveRangeTraits, NodeTraits, idl::UnsignedLong>),
    jsOperation("intersectsNode", 1, jsBind<prDomRangeIntersectsNode, idl::Boolean, LiveRangeTraits, NodeTraits>),
    jsOperation("toString", 0, jsBind<prDomRangeToString, idl::DomString, LiveRangeTraits>),
};

constexpr PrJsMember kDocumentTypeMembers[] = {
    jsAttribute("name", jsBind<prDomDocumentTypeName, idl::DomString, DocumentTypeTraits>),
    jsAttribute("publicId", jsBind<prDomDocumentTypePublicId, idl::DomString, DocumentTypeTraits>),
    jsAttribute("systemId", jsBind<prDomDocumentTypeSystemId, idl::DomString, DocumentTypeTraits>),
};

// ---------------------------------------------------------------------------------------------------------------------
// Selection

// The class of Selection wrappers. A document's selection lives as long as the document. The wrapper holds a reference
// to the document and uses the document's tree as its opaque root.
//
// The selection refers to its range only weakly, so the wrapper keeps the range alive: it stores the range's wrapper in
// internal slot kInternalSelectionRange. Every member that can change the range updates that slot.
constexpr const PrJsHostClass& kSelectionClass = kDomJsSelectionClass;

struct SelectionTraits : WebIdlJsTraits {
    using Native = PrDomSelection*;
    static const PrJsHostClass* hostClass() {
        return &kSelectionClass;
    }
    static PrDomSelection* fromHandle(void* handle) {
        return static_cast<PrDomSelection*>(handle);
    }
};

// Stores the wrapper of the selection's current range in the selection's wrapper, or clears the slot if the selection
// has no range. A range that has no wrapper yet is of the selection's realm.
void holdSelectionRange(PrJsObject* wrapper, PrDomSelection* selection) {
    PrDomRange* range = prDomSelectionRange(selection);
    PrJsRealm* realm = prJsWrapperRealm(wrapper);
    PR_ASSERT(realm != nullptr);
    PrJsValue value = range != nullptr ? prJsObjectValue(prJsWrap(realm, &kRangeClass, range)) : prJsUndefined();
    prJsWrapperSetInternal(wrapper, kInternalSelectionRange, value);
}

// A Selection member that can replace the selection's range. `Fn` receives the selection, the arguments converted as
// `Args`, and a new range, which `Fn` may make the selection's range. Afterward the wrapper stores whatever range the
// selection has.
template <auto Fn, typename... Args>
bool selectionChange(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomSelection* selection = static_cast<PrDomSelection*>(self(call, &kSelectionClass));
    if (selection == nullptr)
        return false;
    PrDomRange* fresh = prDomRangeCreate(prDomSelectionDocument(selection));
    auto steps = [&](auto... values) {
        PrStatus status = Fn(selection, values..., fresh);
        holdSelectionRange(prJsCallThisWrapper(call), selection);
        return status == PrStatus_Ok || webIdlJsThrowStatus(call, status);
    };
    bool ok = js_binding::Convert<Args...>::run(call, 0, steps);
    prDomRangeRelease(fresh);
    return ok;
}

// Adapters for the C functions that selectionChange calls, for members that ignore the new range or that return no
// status.
PrStatus selectionAddRange(PrDomSelection* selection, PrDomRange* range, PrDomRange*) {
    prDomSelectionAddRange(selection, range);
    return PrStatus_Ok;
}

PrStatus selectionRemoveRange(PrDomSelection* selection, PrDomRange* range, PrDomRange*) {
    return prDomSelectionRemoveRange(selection, range);
}

PrStatus selectionRemoveAllRanges(PrDomSelection* selection, PrDomRange*) {
    prDomSelectionRemoveAllRanges(selection);
    return PrStatus_Ok;
}

PrStatus selectionDeleteFromDocument(PrDomSelection* selection, PrDomRange*) {
    prDomSelectionDeleteFromDocument(selection);
    return PrStatus_Ok;
}

PrStringView selectionType(PrDomSelection* selection) {
    constexpr PrStringView kTypes[] = {"None", "Caret", "Range"};
    return kTypes[prDomSelectionType(selection)];
}

PrStringView selectionDirection(PrDomSelection* selection) {
    constexpr PrStringView kDirections[] = {"none", "forward", "backward"};
    return kDirections[prDomSelectionDirection(selection)];
}

// Selection.modify() depends on rendered layout, which the DOM does not have, so it always aborts and does nothing
// (selection-api/#dom-selection-modify).
void selectionModify(PrDomSelection*, PrStringView, PrStringView, PrStringView) {}

// Selection.getComposedRanges(). The shadow roots come from a GetComposedRangesOptions dictionary, or from the
// arguments themselves (selection-api/#dom-selection-getcomposedranges).
bool selectionGetComposedRanges(void* PR_NULLABLE context, PrJsCall* call) {
    DomJs* binding = bindingOf(context);
    PrDomSelection* selection = static_cast<PrDomSelection*>(self(call, &kSelectionClass));
    if (selection == nullptr)
        return false;
    PrJsRealm* realm = prJsCallRealm(call);
    RawArray<PrDomShadowRoot* PR_NONNULL> roots;
    auto add = [&](PrJsValue value) {
        void* handle = prJsValueHandle(value, &kDomJsShadowRootClass);
        if (handle == nullptr)
            return jsThrowNotObject(call, kDomJsShadowRootClass.name);
        roots.push(prDomShadowRootQuery(targetOf(handle)));
        return true;
    };
    PrJsValue first = prJsCallArg(call, 0);
    bool ok = true;
    if (prJsValueHandle(first, &kDomJsShadowRootClass) != nullptr) {
        for (uint32_t i = 0; ok && i < prJsCallArgCount(call); ++i)
            ok = add(prJsCallArg(call, i));
    } else if (!prJsValueIsUndefined(first) && !prJsValueIsNull(first)) {
        // The options' shadowRoots, a sequence<ShadowRoot>, whose items convert as it iterates.
        PrJsValue list = prJsUndefined();
        ok = prJsValueProperty(realm, first, "shadowRoots", &list);
        if (ok && !prJsValueIsUndefined(list)) {
            ok = prJsValueSequence(realm, list, [](void* PR_NULLABLE adding, PrJsValue value) {
                return (*static_cast<decltype(add)*>(adding))(value);
            }, &add);
        }
    }
    PrDomRange* range = nullptr;
    uint32_t count = ok ? prDomSelectionComposedRanges(selection, roots.data, roots.count, &range) : 0;
    roots.reset();
    if (!ok)
        return false;
    PrJsObject* ranges = prJsObjectCreateArray(binding->realm);
    if (count != 0) {
        prJsArrayPush(ranges, prJsObjectValue(prJsWrap(binding->realm, &kStaticRangeClass, range)));
        prDomRangeRelease(range);
    }
    return prJsCallReturn(call, prJsObjectValue(ranges));
}

// ---------------------------------------------------------------------------------------------------------------------
// Interfaces

// A node's attribute whose value is a node or null, with its getter's fast form (PrJsHandleGetter).
template <auto Fn>
constexpr PrJsMember nodeAttribute(PrStringView name) {
    return jsHandleAttribute(name, jsBind<Fn, idl::Nullable<NodeTraits>, NodeTraits>,
        &kJsHandleGetter<Fn, NodeTraits, NodeTraits>);
}

constexpr PrJsMember kEventTargetMembers[] = {
    jsOperation("addEventListener", 2, addEventListener),
    jsOperation("removeEventListener", 2, removeEventListener),
    jsOperation("dispatchEvent", 1, dispatchEvent),
};
constexpr PrJsClassDesc kEventTarget = {
    .name = "EventTarget",
    .hostClass = &kDomJsEventTargetClass,
    .constructor = eventTargetConstruct,
    .members = kEventTargetMembers,
    .memberCount = countOf(kEventTargetMembers),
};

constexpr PrJsMember kEventMembers[] = {
    jsAttribute("type", jsBind<prDomEventType, idl::DomString, EventTraits>),
    jsAttribute("target", jsBind<prDomEventTarget, idl::Nullable<EventTargetTraits>, EventTraits>),
    jsAttribute("srcElement", jsBind<prDomEventTarget, idl::Nullable<EventTargetTraits>, EventTraits>),
    jsAttribute("currentTarget", jsBind<prDomEventCurrentTarget, idl::Nullable<EventTargetTraits>, EventTraits>),
    jsOperation("composedPath", 0, eventComposedPath),
    jsConstant("NONE", PrDomEventPhase_None),
    jsConstant("CAPTURING_PHASE", PrDomEventPhase_Capturing),
    jsConstant("AT_TARGET", PrDomEventPhase_AtTarget),
    jsConstant("BUBBLING_PHASE", PrDomEventPhase_Bubbling),
    jsAttribute("eventPhase", jsBind<prDomEventPhase, idl::UnsignedShort, EventTraits>),
    jsOperation("stopPropagation", 0, jsBind<prDomEventStopPropagation, JsUndefined, EventTraits>),
    jsAttribute("cancelBubble", jsBind<prDomEventCancelBubble, idl::Boolean, EventTraits>,
        jsBindSetter<prDomEventSetCancelBubble, EventTraits, idl::Boolean>),
    jsOperation("stopImmediatePropagation", 0, jsBind<prDomEventStopImmediatePropagation, JsUndefined, EventTraits>),
    jsAttribute("bubbles", jsBind<prDomEventBubbles, idl::Boolean, EventTraits>),
    jsAttribute("cancelable", jsBind<prDomEventCancelable, idl::Boolean, EventTraits>),
    jsAttribute("returnValue", jsBind<prDomEventReturnValue, idl::Boolean, EventTraits>,
        jsBindSetter<prDomEventSetReturnValue, EventTraits, idl::Boolean>),
    jsOperation("preventDefault", 0, jsBind<prDomEventPreventDefault, JsUndefined, EventTraits>),
    jsAttribute("defaultPrevented", jsBind<prDomEventDefaultPrevented, idl::Boolean, EventTraits>),
    jsAttribute("composed", jsBind<prDomEventComposed, idl::Boolean, EventTraits>),
    // [LegacyUnforgeable] (dom/#dom-event-istrusted): no script makes an event pass for the user agent's.
    jsUnforgeableAttribute("isTrusted", jsBind<prDomEventIsTrusted, idl::Boolean, EventTraits>),
    jsAttribute("timeStamp", eventTimeStamp),
    jsOperation("initEvent", 1,
        jsBind<eventInitEvent, JsUndefined, EventTraits, idl::DomString, idl::Boolean, idl::Boolean>),
};

constexpr PrJsMember kCustomEventMembers[] = {
    jsAttribute("detail", customEventDetail),
    jsOperation("initCustomEvent", 1, customEventInit),
};
constexpr PrJsClassDesc kEvent = {
    .name = "Event",
    .hostClass = &kDomJsEventClass,
    .constructor = eventConstruct<false>,
    .length = 1,
    .members = kEventMembers,
    .memberCount = countOf(kEventMembers),
};

constexpr PrJsMember kNodeMembers[] = {
    jsConstant("ELEMENT_NODE", 1),
    jsConstant("ATTRIBUTE_NODE", 2),
    jsConstant("TEXT_NODE", 3),
    jsConstant("CDATA_SECTION_NODE", 4),
    jsConstant("ENTITY_REFERENCE_NODE", 5),
    jsConstant("ENTITY_NODE", 6),
    jsConstant("PROCESSING_INSTRUCTION_NODE", 7),
    jsConstant("COMMENT_NODE", 8),
    jsConstant("DOCUMENT_NODE", 9),
    jsConstant("DOCUMENT_TYPE_NODE", 10),
    jsConstant("DOCUMENT_FRAGMENT_NODE", 11),
    jsConstant("NOTATION_NODE", 12),
    jsAttribute("nodeType", jsBind<prDomNodeType, idl::UnsignedShort, NodeTraits>),
    jsAttribute("nodeName", jsBind<prDomNodeName, idl::DomString, NodeTraits>),
    jsAttribute("baseURI", jsBind<prDomNodeBaseUri, idl::UsvString, NodeTraits>),
    jsAttribute("isConnected", jsBind<prDomNodeIsConnected, idl::Boolean, NodeTraits>),
    jsAttribute("ownerDocument", jsBind<prDomNodeOwnerDocument, idl::Nullable<DocumentTraits>, NodeTraits>),
    jsOperation("getRootNode", 0, nodeGetRootNode),
    nodeAttribute<prDomNodeParentNode>("parentNode"),
    jsAttribute("parentElement", jsBind<prDomNodeParentElement, idl::Nullable<ElementTraits>, NodeTraits>),
    jsOperation("hasChildNodes", 0, jsBind<prDomNodeHasChildNodes, idl::Boolean, NodeTraits>),
    jsAttribute("childNodes", nodeChildNodes),
    nodeAttribute<prDomNodeFirstChild>("firstChild"),
    nodeAttribute<prDomNodeLastChild>("lastChild"),
    nodeAttribute<prDomNodePreviousSibling>("previousSibling"),
    nodeAttribute<prDomNodeNextSibling>("nextSibling"),
    jsAttribute("nodeValue", jsBind<prDomNodeValue, idl::Nullable<idl::DomString>, NodeTraits>,
        jsBindSetter<prDomNodeSetValue, NodeTraits, idl::Nullable<idl::DomString>>),
    jsAttribute("textContent", jsBind<prDomNodeTextContent, idl::Nullable<idl::DomString>, NodeTraits>,
        jsBindSetter<prDomNodeSetTextContent, NodeTraits, idl::Nullable<idl::DomString>>),
    jsOperation("normalize", 0, jsBind<prDomNodeNormalize, JsUndefined, NodeTraits>),
    jsOperation("cloneNode", 0, jsBind<prDomNodeCloneNode, JsNew<NodeTraits>, NodeTraits, idl::Boolean>),
    jsOperation("isEqualNode", 1, jsBind<prDomNodeIsEqualNode, idl::Boolean, NodeTraits, idl::Nullable<NodeTraits>>),
    jsOperation("isSameNode", 1, jsBind<nodeIsSameNode, idl::Boolean, NodeTraits, idl::Nullable<NodeTraits>>),
    jsConstant("DOCUMENT_POSITION_DISCONNECTED", 0x01),
    jsConstant("DOCUMENT_POSITION_PRECEDING", 0x02),
    jsConstant("DOCUMENT_POSITION_FOLLOWING", 0x04),
    jsConstant("DOCUMENT_POSITION_CONTAINS", 0x08),
    jsConstant("DOCUMENT_POSITION_CONTAINED_BY", 0x10),
    jsConstant("DOCUMENT_POSITION_IMPLEMENTATION_SPECIFIC", 0x20),
    jsOperation("compareDocumentPosition", 1,
        jsBind<prDomNodeCompareDocumentPosition, idl::UnsignedShort, NodeTraits, NodeTraits>),
    jsOperation("contains", 1, jsBind<prDomNodeContains, idl::Boolean, NodeTraits, idl::Nullable<NodeTraits>>),
    jsOperation("lookupPrefix", 1,
        jsBind<prDomNodeLookupPrefix, idl::Nullable<idl::DomString>, NodeTraits, idl::Nullable<idl::DomString>>),
    jsOperation("lookupNamespaceURI", 1,
        jsBind<prDomNodeLookupNamespaceUri, idl::Nullable<idl::DomString>, NodeTraits, idl::Nullable<idl::DomString>>),
    jsOperation("isDefaultNamespace", 1,
        jsBind<prDomNodeIsDefaultNamespace, idl::Boolean, NodeTraits, idl::Nullable<idl::DomString>>),
    jsOperation("insertBefore", 2,
        jsBind<nodeInsertBefore, NodeTraits, NodeTraits, NodeTraits, idl::Nullable<NodeTraits>>),
    jsOperation("appendChild", 1, jsBind<nodeAppendChild, NodeTraits, NodeTraits, NodeTraits>),
    jsOperation("replaceChild", 2, jsBind<nodeReplaceChild, NodeTraits, NodeTraits, NodeTraits, NodeTraits>),
    jsOperation("removeChild", 1, jsBind<nodeRemoveChild, NodeTraits, NodeTraits, NodeTraits>),
};
constexpr PrJsClassDesc kCustomEvent = {
    .name = "CustomEvent",
    .parent = "Event",
    .hostClass = &kCustomEventClass,
    .constructor = eventConstruct<true>,
    .length = 1,
    .members = kCustomEventMembers,
    .memberCount = countOf(kCustomEventMembers),
};

constexpr PrJsMember kUiEventMembers[] = {
    jsAttribute("view", jsBind<prDomUiEventView, idl::Nullable<EventTargetTraits>, UiEventTraits>),
    jsAttribute("detail", jsBind<prDomUiEventDetail, idl::Long, UiEventTraits>),
    jsOperation("initUIEvent", 1, uiEventInitUiEvent),
    jsAttribute("which", jsBind<prDomUiEventWhich, idl::UnsignedLong, UiEventTraits>),
};

constexpr PrJsMember kFocusEventMembers[] = {
    jsAttribute("relatedTarget", jsBind<prDomFocusEventRelatedTarget, idl::Nullable<EventTargetTraits>,
        FocusEventTraits>),
};

constexpr PrJsMember kMouseEventMembers[] = {
    jsAttribute("screenX", jsBind<mouseMember<double, &PrDomMouseEventInit::screenX>, idl::Double, MouseEventTraits>),
    jsAttribute("screenY", jsBind<mouseMember<double, &PrDomMouseEventInit::screenY>, idl::Double, MouseEventTraits>),
    jsAttribute("clientX", jsBind<mouseMember<double, &PrDomMouseEventInit::clientX>, idl::Double, MouseEventTraits>),
    jsAttribute("clientY", jsBind<mouseMember<double, &PrDomMouseEventInit::clientY>, idl::Double, MouseEventTraits>),
    jsAttribute("x", jsBind<mouseMember<double, &PrDomMouseEventInit::clientX>, idl::Double, MouseEventTraits>),
    jsAttribute("y", jsBind<mouseMember<double, &PrDomMouseEventInit::clientY>, idl::Double, MouseEventTraits>),
    jsAttribute("ctrlKey", jsBind<mouseModifier<PrDomModifier_Control>, idl::Boolean, MouseEventTraits>),
    jsAttribute("shiftKey", jsBind<mouseModifier<PrDomModifier_Shift>, idl::Boolean, MouseEventTraits>),
    jsAttribute("altKey", jsBind<mouseModifier<PrDomModifier_Alt>, idl::Boolean, MouseEventTraits>),
    jsAttribute("metaKey", jsBind<mouseModifier<PrDomModifier_Meta>, idl::Boolean, MouseEventTraits>),
    jsAttribute("button", jsBind<mouseMember<int16_t, &PrDomMouseEventInit::button>, idl::Short, MouseEventTraits>),
    jsAttribute("buttons",
        jsBind<mouseMember<uint16_t, &PrDomMouseEventInit::buttons>, idl::UnsignedShort, MouseEventTraits>),
    jsAttribute("relatedTarget", jsBind<mouseRelatedTarget, idl::Nullable<EventTargetTraits>, MouseEventTraits>),
    jsAttribute("movementX",
        jsBind<mouseMember<double, &PrDomMouseEventInit::movementX>, idl::Double, MouseEventTraits>),
    jsAttribute("movementY",
        jsBind<mouseMember<double, &PrDomMouseEventInit::movementY>, idl::Double, MouseEventTraits>),
    jsOperation("getModifierState", 1, jsBind<mouseGetModifierState, idl::Boolean, MouseEventTraits, idl::DomString>),
    jsOperation("initMouseEvent", 1, mouseEventInitMouseEvent),
};

constexpr PrJsMember kWheelEventMembers[] = {
    jsConstant("DOM_DELTA_PIXEL", PrDomDeltaMode_Pixel),
    jsConstant("DOM_DELTA_LINE", PrDomDeltaMode_Line),
    jsConstant("DOM_DELTA_PAGE", PrDomDeltaMode_Page),
    jsAttribute("deltaX", jsBind<wheelMember<double, &PrDomWheelEventInit::deltaX>, idl::Double, WheelEventTraits>),
    jsAttribute("deltaY", jsBind<wheelMember<double, &PrDomWheelEventInit::deltaY>, idl::Double, WheelEventTraits>),
    jsAttribute("deltaZ", jsBind<wheelMember<double, &PrDomWheelEventInit::deltaZ>, idl::Double, WheelEventTraits>),
    jsAttribute("deltaMode",
        jsBind<wheelMember<uint32_t, &PrDomWheelEventInit::deltaMode>, idl::UnsignedLong, WheelEventTraits>),
};

constexpr PrJsMember kPointerEventMembers[] = {
    jsAttribute("pointerId",
        jsBind<pointerMember<int32_t, &PrDomPointerEventInit::pointerId>, idl::Long, PointerEventTraits>),
    jsAttribute("width", jsBind<pointerMember<double, &PrDomPointerEventInit::width>, idl::Double, PointerEventTraits>),
    jsAttribute("height",
        jsBind<pointerMember<double, &PrDomPointerEventInit::height>, idl::Double, PointerEventTraits>),
    jsAttribute("pressure", jsBind<pointerFloat<&PrDomPointerEventInit::pressure>, idl::Double, PointerEventTraits>),
    jsAttribute("tangentialPressure",
        jsBind<pointerFloat<&PrDomPointerEventInit::tangentialPressure>, idl::Double, PointerEventTraits>),
    jsAttribute("tiltX", jsBind<pointerMember<int32_t, &PrDomPointerEventInit::tiltX>, idl::Long, PointerEventTraits>),
    jsAttribute("tiltY", jsBind<pointerMember<int32_t, &PrDomPointerEventInit::tiltY>, idl::Long, PointerEventTraits>),
    jsAttribute("twist", jsBind<pointerMember<int32_t, &PrDomPointerEventInit::twist>, idl::Long, PointerEventTraits>),
    jsAttribute("altitudeAngle",
        jsBind<pointerMember<double, &PrDomPointerEventInit::altitudeAngle>, idl::Double, PointerEventTraits>),
    jsAttribute("azimuthAngle",
        jsBind<pointerMember<double, &PrDomPointerEventInit::azimuthAngle>, idl::Double, PointerEventTraits>),
    jsAttribute("pointerType", jsBind<pointerType, idl::DomString, PointerEventTraits>),
    jsAttribute("isPrimary",
        jsBind<pointerMember<bool, &PrDomPointerEventInit::isPrimary>, idl::Boolean, PointerEventTraits>),
    jsAttribute("persistentDeviceId",
        jsBind<pointerMember<int32_t, &PrDomPointerEventInit::persistentDeviceId>, idl::Long, PointerEventTraits>),
    jsOperation("getCoalescedEvents", 0, pointerEvents<prDomPointerEventCoalesced>, PrJsMemberFlag_SecureContext),
    jsOperation("getPredictedEvents", 0, pointerEvents<prDomPointerEventPredicted>),
};

constexpr PrJsMember kTouchEventMembers[] = {
    jsAttribute("touches", jsBind<prDomTouchEventTouches, TouchListTraits, TouchEventTraits>),
    jsAttribute("targetTouches", jsBind<prDomTouchEventTargetTouches, TouchListTraits, TouchEventTraits>),
    jsAttribute("changedTouches", jsBind<prDomTouchEventChangedTouches, TouchListTraits, TouchEventTraits>),
    jsAttribute("altKey", jsBind<touchModifier<PrDomModifier_Alt>, idl::Boolean, TouchEventTraits>),
    jsAttribute("metaKey", jsBind<touchModifier<PrDomModifier_Meta>, idl::Boolean, TouchEventTraits>),
    jsAttribute("ctrlKey", jsBind<touchModifier<PrDomModifier_Control>, idl::Boolean, TouchEventTraits>),
    jsAttribute("shiftKey", jsBind<touchModifier<PrDomModifier_Shift>, idl::Boolean, TouchEventTraits>),
    jsOperation("getModifierState", 1, jsBind<touchGetModifierState, idl::Boolean, TouchEventTraits, idl::DomString>),
};

constexpr PrJsMember kTouchMembers[] = {
    jsAttribute("identifier", jsBind<touchMember<int32_t, &PrDomTouchInit::identifier>, idl::Long, TouchTraits>),
    jsAttribute("target", jsBind<touchTarget, EventTargetTraits, TouchTraits>),
    jsAttribute("screenX", jsBind<touchMember<double, &PrDomTouchInit::screenX>, idl::Double, TouchTraits>),
    jsAttribute("screenY", jsBind<touchMember<double, &PrDomTouchInit::screenY>, idl::Double, TouchTraits>),
    jsAttribute("clientX", jsBind<touchMember<double, &PrDomTouchInit::clientX>, idl::Double, TouchTraits>),
    jsAttribute("clientY", jsBind<touchMember<double, &PrDomTouchInit::clientY>, idl::Double, TouchTraits>),
    jsAttribute("pageX", jsBind<touchMember<double, &PrDomTouchInit::pageX>, idl::Double, TouchTraits>),
    jsAttribute("pageY", jsBind<touchMember<double, &PrDomTouchInit::pageY>, idl::Double, TouchTraits>),
    jsAttribute("radiusX", jsBind<touchFloat<&PrDomTouchInit::radiusX>, idl::Double, TouchTraits>),
    jsAttribute("radiusY", jsBind<touchFloat<&PrDomTouchInit::radiusY>, idl::Double, TouchTraits>),
    jsAttribute("rotationAngle", jsBind<touchFloat<&PrDomTouchInit::rotationAngle>, idl::Double, TouchTraits>),
    jsAttribute("force", jsBind<touchFloat<&PrDomTouchInit::force>, idl::Double, TouchTraits>),
    jsAttribute("altitudeAngle", jsBind<touchFloat<&PrDomTouchInit::altitudeAngle>, idl::Double, TouchTraits>),
    jsAttribute("azimuthAngle", jsBind<touchFloat<&PrDomTouchInit::azimuthAngle>, idl::Double, TouchTraits>),
    jsAttribute("touchType", jsBind<touchType, idl::DomString, TouchTraits>),
};

constexpr PrJsMember kTouchListMembers[] = {
    jsAttribute("length", jsBind<prDomTouchListLength, idl::UnsignedLong, TouchListTraits>),
    jsOperation("item", 1, jsBind<prDomTouchListItem, idl::Nullable<TouchTraits>, TouchListTraits, idl::UnsignedLong>),
};

constexpr PrJsMember kKeyboardEventMembers[] = {
    jsConstant("DOM_KEY_LOCATION_STANDARD", PrDomKeyLocation_Standard),
    jsConstant("DOM_KEY_LOCATION_LEFT", PrDomKeyLocation_Left),
    jsConstant("DOM_KEY_LOCATION_RIGHT", PrDomKeyLocation_Right),
    jsConstant("DOM_KEY_LOCATION_NUMPAD", PrDomKeyLocation_Numpad),
    jsAttribute("key",
        jsBind<keyboardMember<PrStringView, &PrDomKeyboardEventInit::key>, idl::DomString, KeyboardEventTraits>),
    jsAttribute("code",
        jsBind<keyboardMember<PrStringView, &PrDomKeyboardEventInit::code>, idl::DomString, KeyboardEventTraits>),
    jsAttribute("location", jsBind<keyboardMember<uint32_t, &PrDomKeyboardEventInit::location>, idl::UnsignedLong,
        KeyboardEventTraits>),
    jsAttribute("ctrlKey", jsBind<keyboardModifier<PrDomModifier_Control>, idl::Boolean, KeyboardEventTraits>),
    jsAttribute("shiftKey", jsBind<keyboardModifier<PrDomModifier_Shift>, idl::Boolean, KeyboardEventTraits>),
    jsAttribute("altKey", jsBind<keyboardModifier<PrDomModifier_Alt>, idl::Boolean, KeyboardEventTraits>),
    jsAttribute("metaKey", jsBind<keyboardModifier<PrDomModifier_Meta>, idl::Boolean, KeyboardEventTraits>),
    jsAttribute("repeat",
        jsBind<keyboardMember<bool, &PrDomKeyboardEventInit::repeat>, idl::Boolean, KeyboardEventTraits>),
    jsAttribute("isComposing",
        jsBind<keyboardMember<bool, &PrDomKeyboardEventInit::isComposing>, idl::Boolean, KeyboardEventTraits>),
    jsAttribute("charCode", jsBind<keyboardMember<uint32_t, &PrDomKeyboardEventInit::charCode>, idl::UnsignedLong,
        KeyboardEventTraits>),
    jsAttribute("keyCode", jsBind<keyboardMember<uint32_t, &PrDomKeyboardEventInit::keyCode>, idl::UnsignedLong,
        KeyboardEventTraits>),
    jsOperation("getModifierState", 1,
        jsBind<keyboardGetModifierState, idl::Boolean, KeyboardEventTraits, idl::DomString>),
    jsOperation("initKeyboardEvent", 1, keyboardEventInitKeyboardEvent),
};

constexpr PrJsMember kInputEventMembers[] = {
    jsAttribute("data", jsBind<prDomInputEventData, idl::Nullable<idl::DomString>, InputEventTraits>),
    jsAttribute("inputType", jsBind<prDomInputEventInputType, idl::DomString, InputEventTraits>),
    jsAttribute("isComposing", jsBind<prDomInputEventIsComposing, idl::Boolean, InputEventTraits>),
    jsOperation("getTargetRanges", 0, inputEventGetTargetRanges),
};

constexpr PrJsMember kCompositionEventMembers[] = {
    jsAttribute("data", jsBind<prDomCompositionEventData, idl::DomString, CompositionEventTraits>),
    jsOperation("initCompositionEvent", 1, compositionEventInitCompositionEvent),
};

constexpr PrJsMember kClipboardEventMembers[] = {
    jsAttribute("clipboardData",
        jsBind<prDomClipboardEventClipboardData, idl::Nullable<DataTransferTraits>, ClipboardEventTraits>),
};

constexpr PrJsMember kDataTransferMembers[] = {
    jsAttribute("types", dataTransferTypes),
    jsOperation("getData", 1, jsBind<dataTransferGetData, idl::DomString, DataTransferTraits, idl::DomString>),
    jsOperation("setData", 2,
        jsBind<dataTransferSetData, JsUndefined, DataTransferTraits, idl::DomString, idl::DomString>),
    jsOperation("clearData", 0, jsBind<prDomDataTransferClear, JsUndefined, DataTransferTraits>),
};

template <size_t Count>
constexpr PrJsClassDesc eventDesc(const PrJsHostClass* hostClass, PrJsNativeFn constructor,
        const PrJsMember (&members)[Count]) {
    return {
        .name = hostClass->name,
        .parent = hostClass->parent->name,
        .hostClass = hostClass,
        .constructor = constructor,
        .length = 1,
        .members = members,
        .memberCount = uint32_t(Count),
    };
}

constexpr PrJsClassDesc kUiEvent = eventDesc(&kUiEventClass, uiEventConstruct<false>, kUiEventMembers);
constexpr PrJsClassDesc kFocusEvent = eventDesc(&kFocusEventClass, uiEventConstruct<true>, kFocusEventMembers);
constexpr PrJsClassDesc kMouseEvent = eventDesc(&kMouseEventClass, mouseEventConstruct, kMouseEventMembers);
constexpr PrJsClassDesc kWheelEvent = eventDesc(&kWheelEventClass, wheelEventConstruct, kWheelEventMembers);
constexpr PrJsClassDesc kPointerEvent = eventDesc(&kPointerEventClass, pointerEventConstruct, kPointerEventMembers);
constexpr PrJsClassDesc kTouchEvent = eventDesc(&kTouchEventClass, touchEventConstruct, kTouchEventMembers);
constexpr PrJsClassDesc kKeyboardEvent = eventDesc(&kKeyboardEventClass, keyboardEventConstruct, kKeyboardEventMembers);
constexpr PrJsClassDesc kInputEvent = eventDesc(&kInputEventClass, inputEventConstruct, kInputEventMembers);
constexpr PrJsClassDesc kCompositionEvent =
    eventDesc(&kCompositionEventClass, compositionEventConstruct, kCompositionEventMembers);
constexpr PrJsClassDesc kClipboardEvent =
    eventDesc(&kClipboardEventClass, clipboardEventConstruct, kClipboardEventMembers);
constexpr PrJsClassDesc kDataTransfer = {
    .name = "DataTransfer",
    .hostClass = &kDataTransferClass,
    .members = kDataTransferMembers,
    .memberCount = countOf(kDataTransferMembers),
};
constexpr PrJsClassDesc kTouch = {
    .name = "Touch",
    .hostClass = &kTouchClass,
    .constructor = touchConstruct,
    .length = 1,
    .members = kTouchMembers,
    .memberCount = countOf(kTouchMembers),
};
constexpr PrJsClassDesc kTouchList = {
    .name = "TouchList",
    .hostClass = &kTouchListClass,
    .members = kTouchListMembers,
    .memberCount = countOf(kTouchListMembers),
    .flags = PrJsClassFlag_Iterable,
};

constexpr PrJsClassDesc kNode = {
    .name = "Node",
    .parent = "EventTarget",
    .hostClass = &kDomJsNodeClass,
    .members = kNodeMembers,
    .memberCount = countOf(kNodeMembers),
};

constexpr PrJsMember kDocumentMembers[] = {
    jsAttribute("implementation", documentImplementation),
    jsAttribute("URL", jsBind<prDomDocumentUrl, idl::UsvString, DocumentTraits>),
    jsAttribute("documentURI", jsBind<prDomDocumentUrl, idl::UsvString, DocumentTraits>),
    jsAttribute("compatMode", jsBind<documentCompatMode, idl::DomString, DocumentTraits>),
    jsAttribute("characterSet", jsBind<prDomDocumentCharacterSet, idl::DomString, DocumentTraits>),
    jsAttribute("charset", jsBind<prDomDocumentCharacterSet, idl::DomString, DocumentTraits>),
    jsAttribute("inputEncoding", jsBind<prDomDocumentCharacterSet, idl::DomString, DocumentTraits>),
    jsAttribute("contentType", jsBind<prDomDocumentContentType, idl::DomString, DocumentTraits>),
    jsAttribute("doctype", jsBind<prDomDocumentDoctype, idl::Nullable<DocumentTypeTraits>, DocumentTraits>),
    jsAttribute("documentElement", jsBind<prDomDocumentElement, idl::Nullable<ElementTraits>, DocumentTraits>),
    jsOperation("getElementsByTagName", 1, nodeElementsBy<prDomHtmlCollectionCreateByTagName>),
    jsOperation("getElementsByTagNameNS", 2, nodeElementsByTagNameNs),
    jsOperation("getElementsByClassName", 1, nodeElementsBy<prDomHtmlCollectionCreateByClassName>),
    jsOperation("createElement", 1, documentCreateElement),
    jsOperation("createElementNS", 2, documentCreateElementNs),
    jsOperation("createDocumentFragment", 0,
        jsBind<prDomDocumentFragmentCreate, JsNew<DocumentFragmentTraits>, DocumentTraits>),
    jsOperation("createTextNode", 1, jsBind<prDomTextCreate, JsNew<TextTraits>, DocumentTraits, idl::DomString>),
    jsOperation("createCDATASection", 1,
        jsBind<prDomTextCreateCdataSection, JsNew<TextTraits>, DocumentTraits, idl::DomString>),
    jsOperation("createComment", 1, jsBind<prDomCommentCreate, JsNew<CommentTraits>, DocumentTraits, idl::DomString>),
    jsOperation("createProcessingInstruction", 2,
        jsBind<prDomProcessingInstructionCreate, JsNew<ProcessingInstructionTraits>, DocumentTraits, idl::DomString,
        idl::DomString>),
    jsOperation("importNode", 1,
        jsBind<prDomDocumentImportNode, JsNew<NodeTraits>, DocumentTraits, NodeTraits, idl::Boolean>),
    jsOperation("adoptNode", 1, jsBind<documentAdoptNode, NodeTraits, DocumentTraits, NodeTraits>),
    jsOperation("createAttribute", 1, jsBind<prDomAttrCreate, JsNew<AttrTraits>, DocumentTraits, idl::DomString>),
    jsOperation("createAttributeNS", 2,
        jsBind<prDomAttrCreateNs, JsNew<AttrTraits>, NamespaceErrors<DocumentTraits>, idl::Nullable<idl::DomString>,
        idl::DomString>),
    jsOperation("createRange", 0, documentCreateRange),
    jsOperation("createEvent", 1, documentCreateEvent),
    jsOperation("createNodeIterator", 1, documentCreateTraversal<false>),
    jsOperation("createTreeWalker", 1, documentCreateTraversal<true>),
    // The partial interface of HTML (html/#the-document-object).
    jsAttribute("title", jsBind<prDomDocumentTitle, idl::DomString, DocumentTraits>,
        jsBindSetter<prDomDocumentSetTitle, DocumentTraits, idl::DomString>),
    jsAttribute("body", jsBind<prDomDocumentBody, idl::Nullable<ElementTraits>, DocumentTraits>,
        jsBindSetter<prDomDocumentSetBody, DocumentTraits, idl::Nullable<ElementTraits>>),
    jsAttribute("head", jsBind<prDomDocumentHead, idl::Nullable<ElementTraits>, DocumentTraits>),
};
constexpr PrJsClassDesc kDocument = {
    .name = "Document",
    .parent = "Node",
    .hostClass = &kDomJsDocumentClass,
    .constructor = documentConstruct,
    .members = kDocumentMembers,
    .memberCount = countOf(kDocumentMembers),
};

constexpr PrJsClassDesc kDocumentType = {
    .name = "DocumentType",
    .parent = "Node",
    .hostClass = &kDocumentTypeClass,
    .members = kDocumentTypeMembers,
    .memberCount = countOf(kDocumentTypeMembers),
};

constexpr PrJsClassDesc kImplementation = {
    .name = "DOMImplementation",
    .hostClass = &kImplementationClass,
    .members = kImplementationMembers,
    .memberCount = countOf(kImplementationMembers),
};

constexpr PrJsClassDesc kDocumentFragment = {
    .name = "DocumentFragment",
    .parent = "Node",
    .hostClass = &kDomJsDocumentFragmentClass,
    .constructor = fragmentConstruct,
};

// The members of the ChildNode mixin (dom/#interface-childnode), which Element, CharacterData and DocumentType include.
constexpr PrJsMember kChildNodeMembers[] = {
    jsOperation("before", 0, nodesOrStrings<prDomNodeBefore>, PrJsMemberFlag_Unscopable),
    jsOperation("after", 0, nodesOrStrings<prDomNodeAfter>, PrJsMemberFlag_Unscopable),
    jsOperation("replaceWith", 0, nodesOrStrings<prDomNodeReplaceWith>, PrJsMemberFlag_Unscopable),
    jsOperation("remove", 0, jsBind<prDomNodeRemove, JsUndefined, NodeTraits>, PrJsMemberFlag_Unscopable),
};

// The members of the ParentNode mixin (dom/#interface-parentnode), which Document, DocumentFragment and Element
// include.
constexpr PrJsMember kParentNodeMembers[] = {
    jsAttribute("children", nodeChildren),
    jsAttribute("firstElementChild", jsBind<prDomNodeFirstElementChild, idl::Nullable<ElementTraits>, NodeTraits>),
    jsAttribute("lastElementChild", jsBind<prDomNodeLastElementChild, idl::Nullable<ElementTraits>, NodeTraits>),
    jsAttribute("childElementCount", jsBind<prDomNodeChildElementCount, idl::UnsignedLong, NodeTraits>),
    jsOperation("prepend", 0, nodesOrStrings<prDomNodePrepend>, PrJsMemberFlag_Unscopable),
    jsOperation("append", 0, nodesOrStrings<prDomNodeAppend>, PrJsMemberFlag_Unscopable),
    jsOperation("replaceChildren", 0, nodesOrStrings<prDomNodeReplaceChildren>, PrJsMemberFlag_Unscopable),
};

// The members of the NonElementParentNode mixin (dom/#interface-nonelementparentnode), which Document and
// DocumentFragment include.
constexpr PrJsMember kNonElementParentNodeMembers[] = {
    jsOperation("getElementById", 1,
        jsBind<prDomNodeGetElementById, idl::Nullable<ElementTraits>, NodeTraits, idl::DomString>),
};

// The members of the NonDocumentTypeChildNode mixin (dom/#interface-nondocumenttypechildnode), which Element and
// CharacterData include.
constexpr PrJsMember kNonDocumentTypeChildNodeMembers[] = {
    jsAttribute("previousElementSibling",
        jsBind<prDomNodePreviousElementSibling, idl::Nullable<ElementTraits>, NodeTraits>),
    jsAttribute("nextElementSibling", jsBind<prDomNodeNextElementSibling, idl::Nullable<ElementTraits>, NodeTraits>),
};

constexpr PrJsMember kTextMembers[] = {
    jsOperation("splitText", 1, jsBind<prDomTextSplitText, JsNew<TextTraits>, TextTraits, idl::UnsignedLong>),
    jsAttribute("wholeText", jsBind<prDomTextWholeText, idl::DomString, TextTraits>),
    // Slottable (dom/#mixin-slotable)
    jsAttribute("assignedSlot", jsBind<prDomSlottableAssignedSlot, idl::Nullable<ElementTraits>, NodeTraits>),
};

constexpr PrJsMember kProcessingInstructionMembers[] = {
    jsAttribute("target", jsBind<prDomProcessingInstructionTarget, idl::DomString, ProcessingInstructionTraits>),
};

constexpr PrJsMember kNodeIteratorMembers[] = {
    jsAttribute("root", jsBind<prDomNodeIteratorRoot, NodeTraits, NodeIteratorTraits>),
    jsAttribute("referenceNode", jsBind<prDomNodeIteratorReferenceNode, NodeTraits, NodeIteratorTraits>),
    jsAttribute("pointerBeforeReferenceNode",
        jsBind<prDomNodeIteratorPointerBeforeReferenceNode, idl::Boolean, NodeIteratorTraits>),
    jsAttribute("whatToShow", jsBind<prDomNodeIteratorWhatToShow, idl::UnsignedLong, NodeIteratorTraits>),
    jsAttribute("filter", traversalFilter<&kNodeIteratorClass>),
    jsOperation("nextNode", 0, jsBind<prDomNodeIteratorNextNode, idl::Nullable<NodeTraits>, NodeIteratorTraits>),
    jsOperation("previousNode", 0,
        jsBind<prDomNodeIteratorPreviousNode, idl::Nullable<NodeTraits>, NodeIteratorTraits>),
    jsOperation("detach", 0, jsBind<nodeIteratorDetach, JsUndefined, NodeIteratorTraits>),
};

constexpr PrJsMember kTreeWalkerMembers[] = {
    jsAttribute("root", jsBind<prDomTreeWalkerRoot, NodeTraits, TreeWalkerTraits>),
    jsAttribute("whatToShow", jsBind<prDomTreeWalkerWhatToShow, idl::UnsignedLong, TreeWalkerTraits>),
    jsAttribute("filter", traversalFilter<&kTreeWalkerClass>),
    jsAttribute("currentNode", jsBind<prDomTreeWalkerCurrentNode, NodeTraits, TreeWalkerTraits>,
        jsBindSetter<prDomTreeWalkerSetCurrentNode, TreeWalkerTraits, NodeTraits>),
    jsOperation("parentNode", 0, jsBind<prDomTreeWalkerParentNode, idl::Nullable<NodeTraits>, TreeWalkerTraits>),
    jsOperation("firstChild", 0, jsBind<prDomTreeWalkerFirstChild, idl::Nullable<NodeTraits>, TreeWalkerTraits>),
    jsOperation("lastChild", 0, jsBind<prDomTreeWalkerLastChild, idl::Nullable<NodeTraits>, TreeWalkerTraits>),
    jsOperation("previousSibling", 0,
        jsBind<prDomTreeWalkerPreviousSibling, idl::Nullable<NodeTraits>, TreeWalkerTraits>),
    jsOperation("nextSibling", 0, jsBind<prDomTreeWalkerNextSibling, idl::Nullable<NodeTraits>, TreeWalkerTraits>),
    jsOperation("previousNode", 0, jsBind<prDomTreeWalkerPreviousNode, idl::Nullable<NodeTraits>, TreeWalkerTraits>),
    jsOperation("nextNode", 0, jsBind<prDomTreeWalkerNextNode, idl::Nullable<NodeTraits>, TreeWalkerTraits>),
};

// The constants of NodeFilter (dom/#interface-nodefilter).
constexpr PrJsMember kNodeFilterMembers[] = {
    jsConstant("FILTER_ACCEPT", PrDomNodeFilterResult_Accept),
    jsConstant("FILTER_REJECT", PrDomNodeFilterResult_Reject),
    jsConstant("FILTER_SKIP", PrDomNodeFilterResult_Skip),
    jsConstant("SHOW_ALL", kPrDomNodeShowAll),
    jsConstant("SHOW_ELEMENT", PrDomNodeShowFlag_Element),
    jsConstant("SHOW_ATTRIBUTE", PrDomNodeShowFlag_Attribute),
    jsConstant("SHOW_TEXT", PrDomNodeShowFlag_Text),
    jsConstant("SHOW_CDATA_SECTION", PrDomNodeShowFlag_CdataSection),
    jsConstant("SHOW_ENTITY_REFERENCE", PrDomNodeShowFlag_EntityReference),
    jsConstant("SHOW_ENTITY", PrDomNodeShowFlag_Entity),
    jsConstant("SHOW_PROCESSING_INSTRUCTION", PrDomNodeShowFlag_ProcessingInstruction),
    jsConstant("SHOW_COMMENT", PrDomNodeShowFlag_Comment),
    jsConstant("SHOW_DOCUMENT", PrDomNodeShowFlag_Document),
    jsConstant("SHOW_DOCUMENT_TYPE", PrDomNodeShowFlag_DocumentType),
    jsConstant("SHOW_DOCUMENT_FRAGMENT", PrDomNodeShowFlag_DocumentFragment),
    jsConstant("SHOW_NOTATION", PrDomNodeShowFlag_Notation),
};

constexpr PrJsMember kNamedNodeMapMembers[] = {
    jsAttribute("length", collectionLengthGetter<&kNamedNodeMapClass>),
    jsOperation("item", 1, jsBind<namedNodeMapItem, idl::Nullable<AttrTraits>, NamedNodeMapTraits, idl::UnsignedLong>),
    jsOperation("getNamedItem", 1,
        jsBind<prDomElementGetAttributeNode, idl::Nullable<AttrTraits>, NamedNodeMapTraits, idl::DomString>),
    jsOperation("getNamedItemNS", 2,
        jsBind<prDomElementGetAttributeNodeNs, idl::Nullable<AttrTraits>, NamedNodeMapTraits,
        idl::Nullable<idl::DomString>, idl::DomString>),
    jsOperation("setNamedItem", 1,
        jsBind<prDomElementSetAttributeNode, JsNew<AttrTraits>, AttributeErrors<NamedNodeMapTraits>, AttrTraits>),
    jsOperation("setNamedItemNS", 1,
        jsBind<prDomElementSetAttributeNode, JsNew<AttrTraits>, AttributeErrors<NamedNodeMapTraits>, AttrTraits>),
    jsOperation("removeNamedItem", 1,
        jsBind<prDomElementRemoveNamedAttribute, JsNew<AttrTraits>, NamedNodeMapTraits, idl::DomString>),
    jsOperation("removeNamedItemNS", 2,
        jsBind<prDomElementRemoveNamedAttributeNs, JsNew<AttrTraits>, NamedNodeMapTraits,
        idl::Nullable<idl::DomString>, idl::DomString>),
};

constexpr PrJsMember kElementMembers[] = {
    jsAttribute("namespaceURI", jsBind<prDomElementNamespaceUri, idl::Nullable<idl::DomString>, ElementTraits>),
    jsAttribute("prefix", jsBind<prDomElementPrefix, idl::Nullable<idl::DomString>, ElementTraits>),
    jsAttribute("localName", jsBind<prDomElementLocalName, idl::DomString, ElementTraits>),
    jsAttribute("tagName", jsBind<prDomElementTagName, idl::DomString, ElementTraits>),
    jsAttribute("id", jsBind<prDomElementId, idl::DomString, ElementTraits>,
        jsBindSetter<prDomElementSetId, ElementTraits, idl::DomString>),
    jsAttribute("className", jsBind<prDomElementClassName, idl::DomString, ElementTraits>,
        jsBindSetter<prDomElementSetClassName, ElementTraits, idl::DomString>),
    jsAttribute("classList", elementClassList, jsPutForwards<elementClassList, "value">),
    jsAttribute("part", elementPart, jsPutForwards<elementPart, "value">),
    jsAttribute("assignedSlot", jsBind<prDomSlottableAssignedSlot, idl::Nullable<ElementTraits>, NodeTraits>),
    jsAttribute("slot", jsBind<prDomElementSlot, idl::DomString, ElementTraits>,
        jsBindSetter<prDomElementSetSlot, ElementTraits, idl::DomString>),
    jsOperation("hasAttributes", 0, jsBind<prDomElementHasAttributes, idl::Boolean, ElementTraits>),
    jsAttribute("attributes", elementAttributes),
    jsOperation("getAttributeNames", 0, elementGetAttributeNames),
    jsOperation("getAttribute", 1,
        jsBind<prDomElementGetAttribute, idl::Nullable<idl::DomString>, ElementTraits, idl::DomString>),
    jsOperation("getAttributeNS", 2,
        jsBind<prDomElementGetAttributeNs, idl::Nullable<idl::DomString>, ElementTraits, idl::Nullable<idl::DomString>,
        idl::DomString>),
    jsOperation("setAttribute", 2,
        jsBind<prDomElementSetAttribute, JsUndefined, ElementTraits, idl::DomString, idl::DomString>),
    jsOperation("setAttributeNS", 3,
        jsBind<prDomElementSetAttributeNs, JsUndefined, NamespaceErrors<ElementTraits>, idl::Nullable<idl::DomString>,
        idl::DomString, idl::DomString>),
    jsOperation("removeAttribute", 1, jsBind<prDomElementRemoveAttribute, JsUndefined, ElementTraits, idl::DomString>),
    jsOperation("removeAttributeNS", 2,
        jsBind<prDomElementRemoveAttributeNs, JsUndefined, ElementTraits, idl::Nullable<idl::DomString>,
        idl::DomString>),
    jsOperation("toggleAttribute", 1, elementToggleAttribute),
    jsOperation("hasAttribute", 1, jsBind<prDomElementHasAttribute, idl::Boolean, ElementTraits, idl::DomString>),
    jsOperation("hasAttributeNS", 2,
        jsBind<prDomElementHasAttributeNs, idl::Boolean, ElementTraits, idl::Nullable<idl::DomString>, idl::DomString>),
    jsOperation("getAttributeNode", 1,
        jsBind<prDomElementGetAttributeNode, idl::Nullable<AttrTraits>, ElementTraits, idl::DomString>),
    jsOperation("getAttributeNodeNS", 2,
        jsBind<prDomElementGetAttributeNodeNs, idl::Nullable<AttrTraits>, ElementTraits, idl::Nullable<idl::DomString>,
        idl::DomString>),
    jsOperation("setAttributeNode", 1,
        jsBind<prDomElementSetAttributeNode, JsNew<AttrTraits>, AttributeErrors<ElementTraits>, AttrTraits>),
    jsOperation("setAttributeNodeNS", 1,
        jsBind<prDomElementSetAttributeNode, JsNew<AttrTraits>, AttributeErrors<ElementTraits>, AttrTraits>),
    jsOperation("removeAttributeNode", 1, jsBind<elementRemoveAttributeNode, AttrTraits, ElementTraits, AttrTraits>),
    jsOperation("getElementsByTagName", 1, nodeElementsBy<prDomHtmlCollectionCreateByTagName>),
    jsOperation("getElementsByTagNameNS", 2, nodeElementsByTagNameNs),
    jsOperation("getElementsByClassName", 1, nodeElementsBy<prDomHtmlCollectionCreateByClassName>),
    jsOperation("insertAdjacentElement", 2,
        jsBind<elementInsertAdjacentElement, idl::Nullable<ElementTraits>, ElementTraits, idl::DomString,
        ElementTraits>),
    jsOperation("attachShadow", 1, elementAttachShadow),
    jsAttribute("shadowRoot", jsBind<prDomElementShadowRoot, idl::Nullable<ShadowRootTraits>, ElementTraits>),
    jsOperation("insertAdjacentText", 2,
        jsBind<elementInsertAdjacentText, JsUndefined, ElementTraits, idl::DomString, idl::DomString>),
};
constexpr PrJsClassDesc kElement = {
    .name = "Element",
    .parent = "Node",
    .hostClass = &kDomJsElementClass,
    .members = kElementMembers,
    .memberCount = countOf(kElementMembers),
};

constexpr PrJsMember kAttrMembers[] = {
    jsAttribute("namespaceURI", jsBind<prDomAttrNamespaceUri, idl::Nullable<idl::DomString>, AttrTraits>),
    jsAttribute("prefix", jsBind<prDomAttrPrefix, idl::Nullable<idl::DomString>, AttrTraits>),
    jsAttribute("localName", jsBind<prDomAttrLocalName, idl::DomString, AttrTraits>),
    jsAttribute("name", jsBind<prDomAttrName, idl::DomString, AttrTraits>),
    jsAttribute("value", jsBind<prDomAttrValue, idl::DomString, AttrTraits>,
        jsBindSetter<prDomAttrSetValue, AttrTraits, idl::DomString>),
    jsAttribute("ownerElement", jsBind<prDomAttrOwnerElement, idl::Nullable<ElementTraits>, AttrTraits>),
    jsAttribute("specified", jsBind<attrSpecified, idl::Boolean, AttrTraits>),
};
constexpr PrJsClassDesc kAttr = {
    .name = "Attr",
    .parent = "Node",
    .hostClass = &kAttrClass,
    .members = kAttrMembers,
    .memberCount = countOf(kAttrMembers),
};

constexpr PrJsMember kCharacterDataMembers[] = {
    jsAttribute("data", jsBind<prDomCharacterDataData, idl::DomString, CharacterDataTraits>,
        jsBindSetter<prDomCharacterDataSetData, CharacterDataTraits, idl::NullToEmptyString>),
    jsAttribute("length", jsBind<prDomCharacterDataLength, idl::UnsignedLong, CharacterDataTraits>),
    jsOperation("substringData", 2,
        jsBind<prDomCharacterDataSubstringData, idl::DomString, CharacterDataTraits, idl::UnsignedLong,
        idl::UnsignedLong>),
    jsOperation("appendData", 1,
        jsBind<prDomCharacterDataAppendData, JsUndefined, CharacterDataTraits, idl::DomString>),
    jsOperation("insertData", 2,
        jsBind<prDomCharacterDataInsertData, JsUndefined, CharacterDataTraits, idl::UnsignedLong, idl::DomString>),
    jsOperation("deleteData", 2,
        jsBind<prDomCharacterDataDeleteData, JsUndefined, CharacterDataTraits, idl::UnsignedLong, idl::UnsignedLong>),
    jsOperation("replaceData", 3,
        jsBind<prDomCharacterDataReplaceData, JsUndefined, CharacterDataTraits, idl::UnsignedLong, idl::UnsignedLong,
        idl::DomString>),
};
constexpr PrJsClassDesc kCharacterData = {
    .name = "CharacterData",
    .parent = "Node",
    .hostClass = &kCharacterDataClass,
    .members = kCharacterDataMembers,
    .memberCount = countOf(kCharacterDataMembers),
};

constexpr PrJsClassDesc kText = {
    .name = "Text",
    .parent = "CharacterData",
    .hostClass = &kTextClass,
    .constructor = textConstruct,
    .members = kTextMembers,
    .memberCount = countOf(kTextMembers),
};

constexpr PrJsClassDesc kCdataSection = {.name = "CDATASection", .parent = "Text", .hostClass = &kCdataSectionClass};

constexpr PrJsClassDesc kComment = {
    .name = "Comment",
    .parent = "CharacterData",
    .hostClass = &kCommentClass,
    .constructor = commentConstruct,
};

constexpr PrJsClassDesc kProcessingInstruction = {
    .name = "ProcessingInstruction",
    .parent = "CharacterData",
    .hostClass = &kProcessingInstructionClass,
    .members = kProcessingInstructionMembers,
    .memberCount = countOf(kProcessingInstructionMembers),
};

constexpr PrJsClassDesc kNodeIterator = {
    .name = "NodeIterator",
    .hostClass = &kNodeIteratorClass,
    .members = kNodeIteratorMembers,
    .memberCount = countOf(kNodeIteratorMembers),
};

constexpr PrJsClassDesc kTreeWalker = {
    .name = "TreeWalker",
    .hostClass = &kTreeWalkerClass,
    .members = kTreeWalkerMembers,
    .memberCount = countOf(kTreeWalkerMembers),
};

constexpr PrJsClassDesc kNamedNodeMap = {
    .name = "NamedNodeMap",
    .hostClass = &kNamedNodeMapClass,
    .members = kNamedNodeMapMembers,
    .memberCount = countOf(kNamedNodeMapMembers),
};

constexpr PrJsMember kNodeListMembers[] = {
    jsOperation("item", 1, collectionItemMethod<&kDomJsNodeListClass>),
    jsAttribute("length", collectionLengthGetter<&kDomJsNodeListClass>),
};
constexpr PrJsClassDesc kNodeList = {
    .name = "NodeList",
    .hostClass = &kDomJsNodeListClass,
    .members = kNodeListMembers,
    .memberCount = countOf(kNodeListMembers),
    .flags = PrJsClassFlag_Iterable,
};

constexpr PrJsMember kHtmlCollectionMembers[] = {
    jsAttribute("length", collectionLengthGetter<&kDomJsHtmlCollectionClass>),
    jsOperation("item", 1, collectionItemMethod<&kDomJsHtmlCollectionClass>),
    jsOperation("namedItem", 1, collectionNamedItem),
};
constexpr PrJsClassDesc kHtmlCollection = {
    .name = "HTMLCollection",
    .hostClass = &kDomJsHtmlCollectionClass,
    .members = kHtmlCollectionMembers,
    .memberCount = countOf(kHtmlCollectionMembers),
};

constexpr PrJsMember kTokenListMembers[] = {
    jsAttribute("length", collectionLengthGetter<&kTokenListClass>),
    jsOperation("item", 1, collectionItemMethod<&kTokenListClass>),
    jsOperation("contains", 1, jsBind<prDomTokenListContains, idl::Boolean, TokenListTraits, idl::DomString>),
    jsOperation("add", 0, tokenListChange<true>),
    jsOperation("remove", 0, tokenListChange<false>),
    jsOperation("toggle", 1, tokenListToggle),
    jsOperation("replace", 2,
        jsBind<prDomTokenListReplace, idl::Boolean, TokenListTraits, idl::DomString, idl::DomString>),
    jsOperation("supports", 1, tokenListSupports),
    jsAttribute("value", jsBind<prDomTokenListValue, idl::DomString, TokenListTraits>,
        jsBindSetter<prDomTokenListSetValue, TokenListTraits, idl::DomString>),
    jsOperation("toString", 0, jsBind<prDomTokenListValue, idl::DomString, TokenListTraits>),
};

constexpr PrJsMember kMutationRecordMembers[] = {
    jsAttribute("type", jsBind<mutationRecordType, idl::DomString, MutationRecordTraits>),
    jsAttribute("target", jsBind<prDomMutationRecordTarget, NodeTraits, MutationRecordTraits>),
    jsAttribute("addedNodes", recordList<kInternalAddedNodes>),
    jsAttribute("removedNodes", recordList<kInternalRemovedNodes>),
    jsAttribute("previousSibling",
        jsBind<prDomMutationRecordPreviousSibling, idl::Nullable<NodeTraits>, MutationRecordTraits>),
    jsAttribute("nextSibling", jsBind<prDomMutationRecordNextSibling, idl::Nullable<NodeTraits>, MutationRecordTraits>),
    jsAttribute("attributeName",
        jsBind<prDomMutationRecordAttributeName, idl::Nullable<idl::DomString>, MutationRecordTraits>),
    jsAttribute("attributeNamespace",
        jsBind<prDomMutationRecordAttributeNamespace, idl::Nullable<idl::DomString>, MutationRecordTraits>),
    jsAttribute("oldValue", jsBind<prDomMutationRecordOldValue, idl::Nullable<idl::DomString>, MutationRecordTraits>),
};

constexpr PrJsMember kShadowRootMembers[] = {
    jsAttribute("mode", jsBind<shadowRootMode, idl::DomString, ShadowRootTraits>),
    jsAttribute("delegatesFocus", jsBind<prDomShadowRootDelegatesFocus, idl::Boolean, ShadowRootTraits>),
    jsAttribute("slotAssignment", jsBind<shadowRootSlotAssignment, idl::DomString, ShadowRootTraits>),
    jsAttribute("clonable", jsBind<prDomShadowRootClonable, idl::Boolean, ShadowRootTraits>),
    jsAttribute("serializable", jsBind<prDomShadowRootSerializable, idl::Boolean, ShadowRootTraits>),
    jsAttribute("host", jsBind<prDomShadowRootHost, ElementTraits, ShadowRootTraits>),
    jsAttribute("onslotchange", handlerGet<PrDomEventHandler_onslotchange>, handlerSet<PrDomEventHandler_onslotchange>),
};
constexpr PrJsMember kSelectionMembers[] = {
    jsAttribute("anchorNode", jsBind<prDomSelectionAnchorNode, idl::Nullable<NodeTraits>, SelectionTraits>),
    jsAttribute("anchorOffset", jsBind<prDomSelectionAnchorOffset, idl::UnsignedLong, SelectionTraits>),
    jsAttribute("focusNode", jsBind<prDomSelectionFocusNode, idl::Nullable<NodeTraits>, SelectionTraits>),
    jsAttribute("focusOffset", jsBind<prDomSelectionFocusOffset, idl::UnsignedLong, SelectionTraits>),
    jsAttribute("isCollapsed", jsBind<prDomSelectionIsCollapsed, idl::Boolean, SelectionTraits>),
    jsAttribute("rangeCount", jsBind<prDomSelectionRangeCount, idl::UnsignedLong, SelectionTraits>),
    jsAttribute("type", jsBind<selectionType, idl::DomString, SelectionTraits>),
    jsAttribute("direction", jsBind<selectionDirection, idl::DomString, SelectionTraits>),
    jsOperation("getRangeAt", 1, jsBind<prDomSelectionGetRangeAt, LiveRangeTraits, SelectionTraits, idl::UnsignedLong>),
    jsOperation("addRange", 1, selectionChange<selectionAddRange, LiveRangeTraits>),
    jsOperation("removeRange", 1, selectionChange<selectionRemoveRange, LiveRangeTraits>),
    jsOperation("removeAllRanges", 0, selectionChange<selectionRemoveAllRanges>),
    jsOperation("empty", 0, selectionChange<selectionRemoveAllRanges>),
    jsOperation("getComposedRanges", 0, selectionGetComposedRanges),
    jsOperation("collapse", 1, selectionChange<prDomSelectionCollapse, idl::Nullable<NodeTraits>, idl::UnsignedLong>),
    jsOperation("setPosition", 1,
        selectionChange<prDomSelectionCollapse, idl::Nullable<NodeTraits>, idl::UnsignedLong>),
    jsOperation("collapseToStart", 0, selectionChange<prDomSelectionCollapseToStart>),
    jsOperation("collapseToEnd", 0, selectionChange<prDomSelectionCollapseToEnd>),
    jsOperation("extend", 1, selectionChange<prDomSelectionExtend, NodeTraits, idl::UnsignedLong>),
    jsOperation("setBaseAndExtent", 4,
        selectionChange<prDomSelectionSetBaseAndExtent, NodeTraits, idl::UnsignedLong, NodeTraits, idl::UnsignedLong>),
    jsOperation("selectAllChildren", 1, selectionChange<prDomSelectionSelectAllChildren, NodeTraits>),
    jsOperation("modify", 0, jsBind<selectionModify, JsUndefined, SelectionTraits, idl::Optional<idl::DomString>,
        idl::Optional<idl::DomString>, idl::Optional<idl::DomString>>),
    jsOperation("deleteFromDocument", 0, selectionChange<selectionDeleteFromDocument>),
    jsOperation("containsNode", 1,
        jsBind<prDomSelectionContainsNode, idl::Boolean, SelectionTraits, NodeTraits, idl::Boolean>),
};

constexpr PrJsClassDesc kSelection = {
    .name = "Selection",
    .hostClass = &kSelectionClass,
    .members = kSelectionMembers,
    .memberCount = countOf(kSelectionMembers),
};

constexpr PrJsClassDesc kMutationRecord = {
    .name = "MutationRecord",
    .hostClass = &kMutationRecordClass,
    .members = kMutationRecordMembers,
    .memberCount = countOf(kMutationRecordMembers),
};

constexpr PrJsClassDesc kShadowRoot = {
    .name = "ShadowRoot",
    .parent = "DocumentFragment",
    .hostClass = &kDomJsShadowRootClass,
    .members = kShadowRootMembers,
    .memberCount = countOf(kShadowRootMembers),
};

constexpr PrJsClassDesc kTokenList = {
    .name = "DOMTokenList",
    .hostClass = &kTokenListClass,
    .members = kTokenListMembers,
    .memberCount = countOf(kTokenListMembers),
    .flags = PrJsClassFlag_Iterable,
};

constexpr PrJsClassDesc kAbstractRange = {
    .name = "AbstractRange",
    .hostClass = &kDomJsAbstractRangeClass,
    .members = kAbstractRangeMembers,
    .memberCount = countOf(kAbstractRangeMembers),
};

constexpr PrJsClassDesc kRange = {
    .name = "Range",
    .parent = "AbstractRange",
    .hostClass = &kRangeClass,
    .constructor = rangeConstruct,
    .members = kRangeMembers,
    .memberCount = countOf(kRangeMembers),
};

constexpr PrJsClassDesc kStaticRange = {
    .name = "StaticRange",
    .parent = "AbstractRange",
    .hostClass = &kStaticRangeClass,
    .constructor = staticRangeConstruct,
    .length = 1,
};

constexpr PrJsMember kAbortControllerMembers[] = {
    jsAttribute("signal", abortControllerSignal),
    jsOperation("abort", 0, abortControllerAbort),
};
constexpr PrJsClassDesc kAbortController = {
    .name = "AbortController",
    .hostClass = &kAbortControllerClass,
    .constructor = abortControllerConstruct,
    .members = kAbortControllerMembers,
    .memberCount = countOf(kAbortControllerMembers),
};

constexpr PrJsMember kAbortSignalMembers[] = {
    jsStaticOperation("abort", 0, abortSignalAbort),
    jsStaticOperation("any", 1, abortSignalAny),
    jsOperation("throwIfAborted", 0, abortSignalThrowIfAborted),
    jsAttribute("aborted", abortSignalAborted),
    jsAttribute("reason", abortSignalReason),
    jsAttribute("onabort", handlerGet<PrDomEventHandler_onabort>, handlerSet<PrDomEventHandler_onabort>),
};
constexpr PrJsClassDesc kAbortSignal = {
    .name = "AbortSignal",
    .parent = "EventTarget",
    .hostClass = &kAbortSignalClass,
    .members = kAbortSignalMembers,
    .memberCount = countOf(kAbortSignalMembers),
};

constexpr PrJsMember kMutationObserverMembers[] = {
    jsOperation("observe", 1, observerObserve),
    jsOperation("disconnect", 0, observerDisconnect),
    jsOperation("takeRecords", 0, observerTakeRecords),
};
constexpr PrJsClassDesc kMutationObserver = {
    .name = "MutationObserver",
    .hostClass = &kMutationObserverClass,
    .constructor = observerConstruct,
    .length = 1,
    .members = kMutationObserverMembers,
    .memberCount = countOf(kMutationObserverMembers),
};

// The interfaces in the order that the realm defines them, each after the interface that it inherits.
constexpr const PrJsClassDesc* kInterfaces[] = {
    &kEventTarget, &kEvent, &kCustomEvent, &kUiEvent, &kFocusEvent, &kMouseEvent, &kWheelEvent, &kPointerEvent,
    &kTouchEvent, &kTouch, &kTouchList, &kKeyboardEvent, &kInputEvent, &kCompositionEvent, &kClipboardEvent,
    &kDataTransfer, &kNode, &kDocument,
    &kDocumentType, &kImplementation, &kDocumentFragment,
    &kElement, &kAttr,
    &kCharacterData, &kText, &kCdataSection, &kComment, &kProcessingInstruction, &kNamedNodeMap,
    &kNodeIterator, &kTreeWalker, &kMutationRecord, &kShadowRoot, &kSelection, &kNodeList,
    &kHtmlCollection, &kTokenList, &kAbstractRange, &kRange, &kStaticRange, &kAbortController,
    &kAbortSignal,
    &kMutationObserver,
};

void defineInterfaces(DomJs* binding) {
    for (const PrJsClassDesc* interface : kInterfaces)
        prJsRealmDefineClass(binding->realm, interface, binding);
    const PrJsClassDesc nodeFilter = {
        .name = "NodeFilter",
        .members = kNodeFilterMembers,
        .memberCount = countOf(kNodeFilterMembers),
        .flags = PrJsClassFlag_NoPrototype,
    };
    prJsRealmDefineClass(binding->realm, &nodeFilter, binding);
    domJsDefineGeometry(binding->realm, &binding->geometry);
    // Add each mixin's members to the interfaces that include it (dom/#interface-parentnode and the sections after it).
    PrJsRealm* realm = binding->realm;
    const PrStringView parents[] = {"Document", "DocumentFragment", "Element"};
    for (PrStringView parent : parents)
        jsExtendClass(realm, parent, kParentNodeMembers, binding);
    jsExtendClass(realm, "Document", kNonElementParentNodeMembers, binding);
    jsExtendClass(realm, "DocumentFragment", kNonElementParentNodeMembers, binding);
    const PrStringView children[] = {"Element", "CharacterData", "DocumentType"};
    for (PrStringView child : children)
        jsExtendClass(realm, child, kChildNodeMembers, binding);
    jsExtendClass(realm, "Element", kNonDocumentTypeChildNodeMembers, binding);
    jsExtendClass(realm, "CharacterData", kNonDocumentTypeChildNodeMembers, binding);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

struct PrDomJs : DomJs {};

PrDomJs* prDomJsCreate(PrJsRealm* realm, PrDomDocument* PR_NULLABLE document, PrDomJsTimeFromClockFn timeFromClock,
        void* PR_NULLABLE context) {
    PrDomJs* binding = allocZeroed<PrDomJs>();
    binding->realm = realm;
    binding->timeFromClockFn = timeFromClock;
    binding->timeFromClockContext = context;
    // The realm keeps the binding for prDomJsFromRealm. The binding's owner destroys it, as it frees the realm.
    prJsRealmSetData(realm, &kRealmKey, static_cast<DomJs*>(binding), [](void*) {}, nullptr);
    binding->heap = prJsRealmHeap(realm);
    binding->objectPrototype = prJsRealmObjectPrototype(realm);
    binding->document = document;
    uint32_t scope = prJsScopeBegin(binding->heap);
    defineInterfaces(binding);
    if (document != nullptr) {
        prJsObjectDefine(binding->heap, prJsRealmGlobal(realm), "document",
            nodeValue(binding, prDomDocumentAsNode(document)), PrJsAttribute_Enumerable);
    }
    prJsScopeEnd(binding->heap, scope);
    return binding;
}

void prDomJsDestroy(PrDomJs* PR_NULLABLE binding) {
    if (binding != nullptr) {
        binding->targetClassifiers.reset();
        binding->eventClassifiers.reset();
    }
    prMemoryFree(binding);
}

PrDomJs* PR_NULLABLE prDomJsFromRealm(const PrJsRealm* realm) {
    return static_cast<PrDomJs*>(static_cast<DomJs*>(prJsRealmData(realm, &kRealmKey)));
}

PrJsRealm* prDomJsRealm(const PrDomJs* binding) {
    return binding->realm;
}

PrJsObject* prDomJsWrap(PrDomJs* binding, PrDomEventTarget* target) {
    return wrapTarget(binding, target);
}

PrJsObject* PR_NULLABLE prDomJsTargetWrapper(PrDomEventTarget* target) {
    return static_cast<PrJsObject*>(*prDomEventTargetBinding(target));
}

bool prDomJsTargetDropped(PrDomEventTarget* target) {
    return prDomEventTargetDropped(target);
}

PrJsOpaqueRoot prDomJsNodeRoot(PrDomNode* node) {
    return {.identity = prDomNodeTreeRoot(node), .kind = &kTreeRoot};
}

void prDomJsTargetRetain(void* handle) {
    prDomEventTargetRetain(targetOf(handle));
}

void prDomJsTargetRelease(void* handle) {
    prDomEventTargetRelease(targetOf(handle));
}

// Records whether the target's wrapper was freed with state (prDomEventTargetDropped).
void prDomJsTargetFreed(void* handle, bool stateful) {
    prDomEventTargetSetDropped(targetOf(handle), stateful);
}

// A target keeps its wrapper in the DOM's slot for the script binding, so finding it costs no lookup.
void* PR_NULLABLE* PR_NONNULL prDomJsTargetWrapperSlot(void* handle) {
    return prDomEventTargetBinding(targetOf(handle));
}

void prDomJsTargetTrace(void* handle, PrJsTracer* tracer) {
    PrDomEventTarget* target = targetOf(handle);
    prDomEventTargetVisitCallbacks(target, visitListener, visitHandler, tracer);
    // A node gives script its document (ownerDocument), outside its tree as it may be, and a document gives its
    // templates' contents' document. A document whose tree is held keeps its wrapper anyway.
    PrDomNode* node = prDomNodeQuery(target);
    if (node == nullptr)
        return;
    const PrJsHostClass* hostClass = &kDomJsEventTargetClass;
    PrDomDocument* owner = prDomNodeOwnerDocument(node);
    if (owner != nullptr && !prDomNodeTreeHeld(prDomDocumentAsNode(owner)))
        prJsTracerVisitHandle(tracer, hostClass, prDomDocumentAsEventTarget(owner));
    PrDomDocument* document = prDomDocumentQuery(target);
    PrDomDocument* inert = document != nullptr ? prDomDocumentTemplateDocument(document) : nullptr;
    if (inert != nullptr && inert != document)
        prJsTracerVisitHandle(tracer, hostClass, prDomDocumentAsEventTarget(inert));
}

// The opaque root of a target's wrapper, which keeps the wrapper's state alive as long as the target lives. A node's
// root is its tree. A part's root is its owner's. A target that lives as long as its document has the document's tree
// as its root. Any other target is its own root, which stays alive while the target is held.
PrJsOpaqueRoot prDomJsTargetRoot(void* handle) {
    PrDomEventTarget* target = targetOf(handle);
    while (PrDomEventTarget* owner = prDomEventTargetPartOwner(target))
        target = owner;
    if (prDomNodeQuery(target) != nullptr)
        return prDomJsNodeTargetRoot(target);
    PrDomDocument* document = prDomEventTargetLifetimeDocument(target);
    if (document == nullptr)
        return {.identity = target, .kind = &kTargetRoot};
    return prDomJsNodeTargetRoot(prDomNodeAsEventTarget(prDomDocumentAsNode(document)));
}

// A node's wrapper lives by the node's tree.
PrJsOpaqueRoot prDomJsNodeTargetRoot(void* handle) {
    return {.identity = prDomNodeTreeRoot(nodeOf(handle)), .kind = &kTreeRoot};
}

// An event's wrapper holds a reference to it.
void prDomJsEventRetain(void* handle) {
    prDomEventRetain(static_cast<PrDomEvent*>(handle));
}

void prDomJsEventRelease(void* handle) {
    prDomEventRelease(static_cast<PrDomEvent*>(handle));
}

// An event keeps its targets for script, which reads them from it.
void prDomJsEventTrace(void* handle, PrJsTracer* tracer) {
    PrDomEvent* event = static_cast<PrDomEvent*>(handle);
    PrDomEventTarget* targets[] = {prDomEventTarget(event), prDomEventCurrentTarget(event)};
    for (PrDomEventTarget* target : targets) {
        if (target != nullptr)
            prJsTracerVisitHandle(tracer, classOf(target), target);
    }
}

// A range's wrapper holds a reference to it, and keeps its containers for script, which reads them from it.
void prDomJsRangeRetain(void* handle) {
    prDomRangeRetain(static_cast<PrDomRange*>(handle));
}

void prDomJsRangeRelease(void* handle) {
    prDomRangeRelease(static_cast<PrDomRange*>(handle));
}

void prDomJsRangeTrace(void* handle, PrJsTracer* tracer) {
    PrDomRange* range = static_cast<PrDomRange*>(handle);
    prJsTracerVisitHandle(tracer, &kDomJsNodeClass, prDomNodeAsEventTarget(prDomRangeStartContainer(range)));
    prJsTracerVisitHandle(tracer, &kDomJsNodeClass, prDomNodeAsEventTarget(prDomRangeEndContainer(range)));
}

// A collection's wrapper owns it, so it holds no reference of its own.
void prDomJsCollectionRetain(void* handle) {
    (void)handle;
}

void prDomJsCollectionRelease(void* handle) {
    Collection* collection = collectionOf(handle);
    switch (collection->kind) {
        case CollectionKind_NodeList:
        case CollectionKind_StaticNodeList:
            prDomNodeListDestroy(static_cast<PrDomNodeList*>(collection->list));
            break;
        case CollectionKind_HtmlCollection:
            prDomHtmlCollectionDestroy(static_cast<PrDomHtmlCollection*>(collection->list));
            break;
        case CollectionKind_TokenList:
            prDomTokenListDestroy(static_cast<PrDomTokenList*>(collection->list));
            break;
        default:
            break;
    }
    prMemoryFree(collection);
}

PrJsOpaqueRoot prDomJsCollectionRoot(void* handle) {
    return {.identity = prDomNodeTreeRoot(collectionOf(handle)->node), .kind = &kTreeRoot};
}

bool prDomJsCollectionIndexedProperty(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* out) {
    (void)realm;
    Collection* collection = collectionOf(handle);
    if (index >= collectionLength(collection))
        return false;
    *out = collectionItem(collection, index);
    return true;
}

// The named properties of an HTMLCollection (dom/#dom-htmlcollection-nameditem-key), its elements by their ids and
// names, and of a NamedNodeMap (dom/#dom-namednodemap-getnameditem), its element's attributes by their qualified names.
bool prDomJsCollectionNamedProperty(PrJsRealm* realm, void* handle, PrStringView name, PrJsValue* out) {
    (void)realm;
    Collection* collection = collectionOf(handle);
    PrDomNode* node = nullptr;
    if (collection->kind == CollectionKind_HtmlCollection) {
        PrDomElement* element = prDomHtmlCollectionNamedItem(static_cast<PrDomHtmlCollection*>(collection->list), name);
        node = element != nullptr ? prDomElementAsNode(element) : nullptr;
    } else {
        PrDomElement* element = prDomElementQuery(prDomNodeAsEventTarget(collection->node));
        PrDomAttr* attr = prDomElementGetAttributeNode(element, name);
        node = attr != nullptr ? prDomAttrAsNode(attr) : nullptr;
    }
    if (node == nullptr)
        return false;
    *out = nodeValue(collection->binding, node);
    return true;
}

// The supported property names, in order, each once. An HTML element's attribute in an HTML document is named only in
// lowercase (dom/#ref-for-dfn-supported-property-names).
void prDomJsCollectionPropertyNames(PrJsRealm* realm, void* handle, PrJsNameFn add, void* PR_NULLABLE context) {
    (void)realm;
    Collection* collection = collectionOf(handle);
    if (collection->kind == CollectionKind_HtmlCollection) {
        const PrDomHtmlCollection* list = static_cast<const PrDomHtmlCollection*>(collection->list);
        RawArray<PrStringView> names{};
        names.resize(prDomHtmlCollectionNames(list, nullptr, 0));
        prDomHtmlCollectionNames(list, names.data, names.count);
        for (uint32_t i = 0; i < names.count; ++i)
            add(context, names.data[i]);
        names.reset();
        return;
    }
    PrDomElement* element = prDomElementQuery(prDomNodeAsEventTarget(collection->node));
    bool lowercaseOnly = prDomElementIsHtmlInHtmlDocument(element);
    RawArray<PrRawString> seen{};
    for (uint32_t i = 0; i < prDomElementAttributeCount(element); ++i) {
        PrRawString name = prDomAttrName(prDomElementAttributeAt(element, i));
        PrStringView view = prRawStringView(&name);
        bool listed = false;
        for (uint32_t j = 0; j < view.size && lowercaseOnly && !listed; ++j)
            listed = view.data[j] >= 'A' && view.data[j] <= 'Z';
        for (uint32_t j = 0; j < seen.count && !listed; ++j)
            listed = prRawStringView(&seen.data[j]) == view;
        if (listed) {
            prRawStringReset(&name);
            continue;
        }
        add(context, view);
        seen.push(name);
    }
    for (uint32_t i = 0; i < seen.count; ++i)
        prRawStringReset(&seen.data[i]);
    seen.reset();
}

// A static NodeList's wrapper keeps the list's nodes alive.
void prDomJsNodeListTrace(void* handle, PrJsTracer* tracer) {
    Collection* collection = collectionOf(handle);
    if (collection->kind != CollectionKind_StaticNodeList)
        return;
    PrDomNodeList* list = static_cast<PrDomNodeList*>(collection->list);
    for (uint32_t i = 0; i < prDomNodeListLength(list); ++i)
        prJsTracerVisitHandle(tracer, &kDomJsNodeClass, prDomNodeAsEventTarget(prDomNodeListNodeAt(list, i)));
}

PrDomNode* PR_NULLABLE prDomJsNodeFromValue(PrJsValue value) {
    void* handle = prJsValueHandle(value, &kDomJsNodeClass);
    return handle != nullptr ? nodeOf(handle) : nullptr;
}

PrJsObject* prDomJsWrapRange(PrDomJs* binding, PrDomRange* range) {
    return wrapRange(binding, range);
}

PrJsObject* prDomJsWrapTokenList(PrDomJs* binding, PrDomElement* element, PrDomTokenList* list) {
    Collection* wrapped = allocZeroed<Collection>();
    *wrapped = {
        .kind = CollectionKind_TokenList,
        .list = list,
        .node = prDomElementAsNode(element),
        .binding = binding,
    };
    return prJsWrap(binding->realm, &kTokenListClass, wrapped);
}

PrJsObject* prDomJsWrapHtmlCollection(PrDomJs* binding, PrDomHtmlCollection* collection,
        const PrJsHostClass* PR_NULLABLE hostClass) {
    Collection* wrapped = allocZeroed<Collection>();
    *wrapped = {
        .kind = CollectionKind_HtmlCollection,
        .list = collection,
        .node = prDomHtmlCollectionRoot(collection),
        .binding = binding,
    };
    return prJsWrap(binding->realm, hostClass != nullptr ? hostClass : &kDomJsHtmlCollectionClass, wrapped);
}

PrJsObject* prDomJsWrapNodeList(PrDomJs* binding, PrDomNodeList* list, PrDomNode* node,
        const PrJsHostClass* PR_NULLABLE hostClass) {
    Collection* wrapped = allocZeroed<Collection>();
    *wrapped = {.kind = CollectionKind_NodeList, .list = list, .node = node, .binding = binding};
    return prJsWrap(binding->realm, hostClass != nullptr ? hostClass : &kDomJsNodeListClass, wrapped);
}

PrDomHtmlCollection* prDomJsHtmlCollectionFromHandle(void* handle) {
    Collection* collection = collectionOf(handle);
    PR_ASSERT(collection->kind == CollectionKind_HtmlCollection);
    return static_cast<PrDomHtmlCollection*>(collection->list);
}

PrDomNodeList* prDomJsNodeListFromHandle(void* handle) {
    Collection* collection = collectionOf(handle);
    PR_ASSERT(collection->kind == CollectionKind_NodeList || collection->kind == CollectionKind_StaticNodeList);
    return static_cast<PrDomNodeList*>(collection->list);
}

PrJsObject* prDomJsSelection(PrDomJs* binding, PrDomSelection* selection) {
    PrJsObject* wrapper = prJsWrap(binding->realm, &kSelectionClass, selection);
    holdSelectionRange(wrapper, selection);
    return wrapper;
}

void prDomJsAddTargetClassifier(PrDomJs* binding, PrDomJsTargetClassifier classify, void* PR_NULLABLE context) {
    binding->targetClassifiers.add(classify, context);
}

void prDomJsAddEventClassifier(PrDomJs* binding, PrDomJsEventClassifier classify, void* PR_NULLABLE context) {
    binding->eventClassifiers.add(classify, context);
}

PrJsObject* prDomJsWrapEvent(PrDomJs* binding, PrDomEvent* event) {
    return prJsWrap(binding->realm, eventClassOf(binding, event), event);
}

PrDomAbortSignal* PR_NULLABLE prDomJsAbortSignalFromValue(PrJsValue value) {
    void* handle = prJsValueHandle(value, &kAbortSignalClass);
    return handle != nullptr ? prDomAbortSignalQuery(targetOf(handle)) : nullptr;
}

PrJsValue prDomJsAbortSignalReason(PrDomJs* binding, PrDomAbortSignal* signal) {
    return signalReasonOf(binding, signal);
}

PrDomAbortSignal* prDomJsAbortSignal(PrDomJs* binding) {
    PrDomAbortSignal* signal = prDomAbortSignalCreate();
    followSignal(binding, signal);
    return signal;
}

PrJsObject* prDomJsAbortSignalAny(PrDomJs* binding, PrDomAbortSignal* PR_NONNULL const* PR_NULLABLE signals, uint32_t count) {
    return signalAny(binding, signals, count);
}

bool prDomJsEventInitRead(PrJsRealm* realm, PrJsValue dictionary, PrDomEventInit* out) {
    *out = prDomEventInitDefault();
    out->timeStamp = prClockNow(prJsRealmClock(realm));
    if (prJsValueIsUndefined(dictionary) || prJsValueIsNull(dictionary))
        return true;
    if (prJsValueObject(dictionary) == nullptr)
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "an EventInit is an object");
    return boolProperty(realm, dictionary, "bubbles", &out->bubbles, nullptr) &&
        boolProperty(realm, dictionary, "cancelable", &out->cancelable, nullptr) &&
        boolProperty(realm, dictionary, "composed", &out->composed, nullptr);
}

void prDomJsSetGlobalDocumentFn(PrDomJs* binding, PrDomJsGlobalDocumentFn PR_NULLABLE fn, void* PR_NULLABLE context) {
    binding->globalDocumentFn = fn;
    binding->globalDocumentContext = context;
}

void prDomJsSetTargetValueFn(PrDomJs* binding, PrDomJsTargetValueFn PR_NULLABLE fn, void* PR_NULLABLE context) {
    binding->targetValueFn = fn;
    binding->targetValueContext = context;
}

PrDomDocument* PR_NULLABLE prDomJsGlobalDocument(const PrDomJs* binding) {
    return globalDocument(binding);
}

void prDomJsSetDocumentRealmFn(PrDomJs* binding, PrDomJsDocumentRealmFn PR_NULLABLE fn, void* PR_NULLABLE context) {
    binding->documentRealmFn = fn;
    binding->documentRealmContext = context;
}

void prDomJsSetReportFn(PrDomJs* binding, PrDomJsReportFn PR_NULLABLE fn, void* PR_NULLABLE context) {
    binding->reportFn = fn;
    binding->reportContext = context;
}

void prDomJsReportCallbackException(PrDomJs* binding, PrJsValue callback) {
    DomJs* dom = bindingOf(binding);
    // Finding the callback's realm may throw, as a revoked proxy's does, so the callback's exception is set aside for
    // it. One that terminates script goes on terminating, for the binding's realm.
    if (prJsExceptionTerminates(dom->heap)) {
        reportCallbackException(dom, dom->realm);
        return;
    }
    PrJsValue exception = prJsExceptionTake(dom->heap);
    PrJsRealm* realm = callbackRealm(dom, callback);
    prJsThrow(dom->heap, exception);
    reportCallbackException(dom, realm);
}

bool prDomJsEventListener(PrDomJs* binding, PrDomEventTarget* target, PrJsValue callback, PrDomEventListener* out) {
    if (prJsValueObject(callback) == nullptr)
        return false;
    wrapTarget(binding, target);
    *out = listenerCreate(binding, callback);
    return true;
}

void prDomJsEventHandlerCallback(PrDomJs* binding, PrDomEventTarget* target, PrJsValue function,
        PrDomEventHandlerCallback* out) {
    wrapTarget(binding, target);
    *out = handlerCallback(binding, function);
}

void prDomJsDefineEventHandlers(PrDomJs* binding, PrStringView interface, const PrDomEventHandler* handlers, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i)
        defineEventHandler(binding, interface, handlers[i]);
}

void prDomJsDefineEventHandlerMixins(PrDomJs* binding, PrStringView interface, PrDomEventHandlerMixins mixins) {
    for (PrDomEventHandler handler = 0; handler < PrDomEventHandler_Count; ++handler) {
        if ((prDomEventHandlerMixins(handler) & mixins) != 0)
            defineEventHandler(binding, interface, handler);
    }
}

PrJsObject* prDomJsRect(PrDomJs* binding, PrDomRect rect) {
    return domJsRect(binding->realm, rect);
}

PrJsObject* prDomJsRectReadOnly(PrDomJs* binding, PrDomRect rect) {
    return domJsRectReadOnly(binding->realm, rect);
}

PrJsObject* prDomJsRectList(PrDomJs* binding, const PrDomRect* PR_NULLABLE rects, uint32_t count) {
    return domJsRectList(binding->realm, rects, count);
}

void prDomJsSetMatrixParser(PrDomJs* binding, PrDomJsMatrixParseFn PR_NULLABLE parse) {
    binding->geometry.parse = parse;
}

PrJsObject* prDomJsMatrix(PrDomJs* binding, PrDomMatrix matrix) {
    return domJsMatrix(binding->realm, matrix);
}

PrJsObject* prDomJsPoint(PrDomJs* binding, PrDomPoint point) {
    return domJsPoint(binding->realm, point);
}

PrDomMatrix* PR_NULLABLE prDomJsMatrixFromValue(PrJsValue value, bool mutableOnly) {
    return domJsMatrixFromValue(value, mutableOnly);
}

bool prDomJsMatrixCommit(PrJsRealm* realm, PrJsValue value) {
    return domJsMatrixCommit(realm, value);
}

bool prDomJsPointInitRead(PrJsRealm* realm, PrJsValue value, PrDomPoint* out) {
    return domJsPointInitRead(realm, value, out);
}

bool prDomJsMatrix2DInitRead(PrJsRealm* realm, PrJsValue value, PrDomMatrix* out) {
    return domJsMatrix2DInitRead(realm, value, out);
}

bool prDomJsPointFromValue(PrJsValue value, PrDomPoint* out) {
    return domJsPointFromValue(value, out);
}

bool prDomJsRectFromValue(PrJsValue value, PrDomRect* out) {
    return domJsRectFromValue(value, out);
}

PrJsObject* prDomJsPointReflecting(PrJsRealm* realm, PrDomReflected* reflected) {
    return domJsPointReflecting(realm, reflected);
}

PrJsObject* prDomJsRectReflecting(PrJsRealm* realm, PrDomReflected* reflected) {
    return domJsRectReflecting(realm, reflected);
}

PrJsObject* prDomJsMatrixReflecting(PrJsRealm* realm, PrDomReflected* reflected) {
    return domJsMatrixReflecting(realm, reflected);
}

PrDomReflected* PR_NULLABLE prDomJsReflectedFromValue(PrJsValue value) {
    return domJsReflectedFromValue(value);
}

