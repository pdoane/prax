// The DOM in lib/js: the interfaces of documents, nodes, events, abort signals, mutation observers, ranges and their
// collections, bound to a realm.
//
// A node's wrapper lives by its tree: its root is the root of the node's tree, so what script stores on any node lasts
// while script reaches any node of the tree, or something besides script holds the tree for script (prDomNodeTreeHeld).
// A tree other than its document's own keeps its document alive, and a DOM object that names a node, as a range does
// its containers, keeps the node's tree alive, both as script's edges, so a cycle through them is garbage. Neither the
// tree's moves nor its counted references concern the binding.

#pragma once

#include "pr/dom.h"
#include "pr/dom_event_handler.h"
#include "pr/dom_geometry.h"
#include "pr/js.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The binding of one realm, which outlives its heap.
typedef struct PrDomJs PrDomJs;

// The internal values of a node's wrapper that the DOM binding keeps (prJsWrapperInternal). Other bindings keep theirs
// from this index on.
PR_CONSTANT uint32_t kPrDomJsInternalCount = 5;

// Returns the milliseconds from the time origin of the realm's global to `time`, a time of the realm's clock
// (prJsRealmClock), coarsened as the global coarsens its times (hr-time-3/#dfn-relative-high-resolution-coarse-time),
// as an event's timeStamp gives it (dom/#dom-event-timestamp). Every global has a time origin, which the library that
// makes the global knows.
typedef double (*PrDomJsTimeFromClockFn)(void* PR_NULLABLE context, PrClockTime time);

// Binds the DOM's interfaces to the realm's global object, and `document` to its document, unless it is null, as it is
// for a window, which presents its own. `timeFromClock` with `context` gives the times of the global
// (PrDomJsTimeFromClockFn). The realm binds DOMException first (prWebIdlJsBind).
PrDomJs* prDomJsCreate(PrJsRealm* realm, PrDomDocument* PR_NULLABLE document, PrDomJsTimeFromClockFn timeFromClock,
    void* PR_NULLABLE context);

// Frees the binding, after its heap is destroyed.
void prDomJsDestroy(PrDomJs* PR_NULLABLE binding);

// The binding of a realm, which prDomJsCreate made for it, or null for a realm that has none.
PrDomJs* PR_NULLABLE prDomJsFromRealm(const PrJsRealm* realm);

// The binding's realm.
PrJsRealm* prDomJsRealm(const PrDomJs* binding);

// The wrapper of an event target, in the current scope. Asserts that the target is not dropped (prDomJsTargetDropped).
PrJsObject* prDomJsWrap(PrDomJs* binding, PrDomEventTarget* target);

// The wrapper that an event target has, of whichever class and realm, or null for one without a wrapper. It makes none
// and keeps it in no scope, so that a collection's tracing may read it.
PrJsObject* PR_NULLABLE prDomJsTargetWrapper(PrDomEventTarget* target);

// Returns true if a collection freed the target's wrapper while it held state, which it does only once nothing holds
// the target for script. Script must not meet such a target again: the DOM holds a node while pending work will give it
// to script (prDomNodeTreeHeld), and giving script a dropped target loses what script stored on it.
bool prDomJsTargetDropped(PrDomEventTarget* target);

// The opaque root of a node's tree, which the handles that the node owns in other libraries live by, as an element's
// style and a style element's sheet do.
PrJsOpaqueRoot prDomJsNodeRoot(PrDomNode* node);

// The hooks of the DOM's wrapper classes (PrJsHostClass), which the classes that dom_js_binding.h defines share with
// the classes that other libraries derive from them, so that each class is a constant that every realm shares.

// An event target's wrapper holds a reference to it, and the target keeps its wrapper in its own slot.
void prDomJsTargetRetain(void* handle);
void prDomJsTargetRelease(void* handle);
void prDomJsTargetFreed(void* handle, bool stateful);
void* PR_NULLABLE* PR_NONNULL prDomJsTargetWrapperSlot(void* handle);

// A target's wrapper keeps the script functions of its listeners and event handlers, and a node's keeps its document.
void prDomJsTargetTrace(void* handle, PrJsTracer* tracer);

// The opaque root of a target's wrapper: a node's tree, a part's owner's root, the tree of the document that a target
// lives as long as, or else the target itself, alive while it is held. A node's wrapper lives by its tree.
PrJsOpaqueRoot prDomJsTargetRoot(void* handle);
PrJsOpaqueRoot prDomJsNodeTargetRoot(void* handle);

// An event's wrapper holds a reference to it, and keeps its targets for script.
void prDomJsEventRetain(void* handle);
void prDomJsEventRelease(void* handle);
void prDomJsEventTrace(void* handle, PrJsTracer* tracer);

// A range's wrapper holds a reference to it, and keeps its containers for script.
void prDomJsRangeRetain(void* handle);
void prDomJsRangeRelease(void* handle);
void prDomJsRangeTrace(void* handle, PrJsTracer* tracer);

// A collection's wrapper owns the collection, which lives by its node's tree. The collection's items are its indexed
// properties, and an HTMLCollection's named items its named properties. A static NodeList's wrapper keeps its nodes.
void prDomJsCollectionRetain(void* handle);
void prDomJsCollectionRelease(void* handle);
PrJsOpaqueRoot prDomJsCollectionRoot(void* handle);
bool prDomJsCollectionIndexedProperty(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* out);
bool prDomJsCollectionNamedProperty(PrJsRealm* realm, void* handle, PrStringView name, PrJsValue* out);
void prDomJsCollectionPropertyNames(PrJsRealm* realm, void* handle, PrJsNameFn add, void* PR_NULLABLE context);
void prDomJsNodeListTrace(void* handle, PrJsTracer* tracer);

// The node whose wrapper `value` is, or null if it is no node's wrapper.
PrDomNode* PR_NULLABLE prDomJsNodeFromValue(PrJsValue value);

// Returns the wrapper of a range, in the current scope: a Range for a live range, and a StaticRange otherwise.
PrJsObject* prDomJsWrapRange(PrDomJs* binding, PrDomRange* range);

// Returns a new DOMTokenList of the binding's realm, in the current scope, whose wrapper owns `list`, which is of
// `element`'s attribute, and lives by the element's tree.
PrJsObject* prDomJsWrapTokenList(PrDomJs* binding, PrDomElement* element, PrDomTokenList* list);

// Returns a new HTMLCollection of the binding's realm, in the current scope, whose wrapper owns `collection` and lives
// by its root's tree, as a collection that another library makes, such as a document's forms, is. Its class is
// `hostClass`, which derives from HTMLCollection's, or HTMLCollection's for null.
PrJsObject* prDomJsWrapHtmlCollection(PrDomJs* binding, PrDomHtmlCollection* collection,
    const PrJsHostClass* PR_NULLABLE hostClass);

// Returns a new NodeList of the binding's realm, in the current scope, whose wrapper owns `list` and lives by `node`'s
// tree, which the list is of. Its class is `hostClass`, which derives from NodeList's, or NodeList's for null.
PrJsObject* prDomJsWrapNodeList(PrDomJs* binding, PrDomNodeList* list, PrDomNode* node,
    const PrJsHostClass* PR_NULLABLE hostClass);

// The collection or the list that the handle of an HTMLCollection's or a NodeList's wrapper owns, of a class that
// derives from theirs.
PrDomHtmlCollection* prDomJsHtmlCollectionFromHandle(void* handle);
PrDomNodeList* prDomJsNodeListFromHandle(void* handle);

// Returns the wrapper of a document's selection, in the current scope. The same wrapper is returned while script holds
// a reference to it or has stored a property on it, as long as the document's tree is alive.
PrJsObject* prDomJsSelection(PrDomJs* binding, PrDomSelection* selection);

// Chooses the class of an event target's new wrapper, given `base`, the DOM's own class for it: a class derived from
// `base`, or null to leave it. A library whose interfaces derive from the DOM's, as HTML's elements and CSS's
// MediaQueryList do, adds one for the binding. The binding asks each in the order it was added, for every new wrapper,
// and takes the first class that one chooses.
typedef const PrJsHostClass* PR_NULLABLE (*PrDomJsTargetClassifier)(void* PR_NULLABLE context, PrDomEventTarget* target,
    const PrJsHostClass* base);
void prDomJsAddTargetClassifier(PrDomJs* binding, PrDomJsTargetClassifier classify, void* PR_NULLABLE context);

// Chooses the class of an event's new wrapper, as a target classifier does for a target's, given the DOM's own class of
// the event's kind. HTML's ErrorEvent and CSS's TransitionEvent are classes that libraries choose.
typedef const PrJsHostClass* PR_NULLABLE (*PrDomJsEventClassifier)(void* PR_NULLABLE context, PrDomEvent* event,
    const PrJsHostClass* base);
void prDomJsAddEventClassifier(PrDomJs* binding, PrDomJsEventClassifier classify, void* PR_NULLABLE context);

// Returns the wrapper of an event, in the current scope.
PrJsObject* prDomJsWrapEvent(PrDomJs* binding, PrDomEvent* event);

// The abort signal that a value is the wrapper of, or null for any other value.
PrDomAbortSignal* PR_NULLABLE prDomJsAbortSignalFromValue(PrJsValue value);

// The reason of an aborted signal (dom/#abortsignal-abort-reason), which the binding keeps on its wrapper, or undefined
// for a signal that has not aborted. The signal's wrapper is made in the binding's realm if it has none.
PrJsValue prDomJsAbortSignalReason(PrDomJs* binding, PrDomAbortSignal* signal);

// Creates a signal that the binding keeps the reason of when it aborts, and returns it with one reference that the
// caller holds, as the signals of a host's own APIs are made, such as AbortSignal.timeout()'s.
PrDomAbortSignal* prDomJsAbortSignal(PrDomJs* binding);

// Creates a signal that follows `signals` (dom/#create-a-dependent-abort-signal), as AbortSignal.any() does, aborted
// already with the reason of the first of them that is, and returns its wrapper, in the current scope. With no signals,
// the signal never aborts.
PrJsObject* prDomJsAbortSignalAny(PrDomJs* binding, PrDomAbortSignal* PR_NONNULL const* PR_NULLABLE signals, uint32_t count);

// Reads an EventInit dictionary (dom/#dictdef-eventinit), which may be undefined or null, as the constructors of the
// interfaces that derive from Event read their own dictionaries' inherited members. Throws a TypeError for a value that
// is not an object.
bool prDomJsEventInitRead(PrJsRealm* realm, PrJsValue dictionary, PrDomEventInit* out);

// The document of the realm's global (html/#concept-document-window): a window's document, which the library that binds
// windows gives through `fn`, or else the document that the binding was created with, which the global's document
// attribute keeps alive. Null if the global has none.
typedef PrDomDocument* PR_NULLABLE (*PrDomJsGlobalDocumentFn)(void* PR_NULLABLE context);
void prDomJsSetGlobalDocumentFn(PrDomJs* binding, PrDomJsGlobalDocumentFn PR_NULLABLE fn, void* PR_NULLABLE context);

// Returns the value that script sees for a target that is not a node, in place of its wrapper, as a Window is seen as
// its browsing context's WindowProxy (html/#windowproxy), or undefined to see the wrapper. The binding asks for each
// such target that it gives script, as an event's target or as the `this` of a listener.
typedef PrJsValue (*PrDomJsTargetValueFn)(void* PR_NULLABLE context, PrDomEventTarget* target);
void prDomJsSetTargetValueFn(PrDomJs* binding, PrDomJsTargetValueFn PR_NULLABLE fn, void* PR_NULLABLE context);
PrDomDocument* PR_NULLABLE prDomJsGlobalDocument(const PrDomJs* binding);

// The realm that a document's wrapper is made in, if the document has none yet: the realm of the document's global
// (html/#concept-relevant-realm), which the library that binds windows gives through `fn`, or null for the realm of the
// binding that wraps it. A node's wrapper is made in its document's wrapper's realm.
typedef PrJsRealm* PR_NULLABLE (*PrDomJsDocumentRealmFn)(void* PR_NULLABLE context, PrDomDocument* document);
void prDomJsSetDocumentRealmFn(PrDomJs* binding, PrDomJsDocumentRealmFn PR_NULLABLE fn, void* PR_NULLABLE context);

// Reports the exception pending in the heap, which a listener, an event handler or a mutation observer's callback
// threw, for the callback's realm (webidl/#call-a-user-objects-operation), as html/#report-an-exception does: the
// library that binds windows gives `fn`, which takes the exception. Without it, the exception is dropped. The dispatch
// or the delivery goes on either way.
typedef void (*PrDomJsReportFn)(void* PR_NULLABLE context, PrJsRealm* realm);
void prDomJsSetReportFn(PrDomJs* binding, PrDomJsReportFn PR_NULLABLE fn, void* PR_NULLABLE context);

// Reports the exception pending in the heap, which `callback` threw, for its realm, as the binding reports what its own
// callbacks throw: for a library whose callbacks the DOM's binding does not call, as CSS's observers are.
void prDomJsReportCallbackException(PrDomJs* binding, PrJsValue callback);

// Writes the event listener that calls `callback`, with one reference, as addEventListener makes it, so that a listener
// that another member adds, as MediaQueryList's addListener does, is the one that addEventListener adds with the same
// callback. `target` is the target that holds it, whose wrapper keeps the callback alive. Returns false, and writes
// nothing, for a callback that is not an object, which names no listener.
bool prDomJsEventListener(PrDomJs* binding, PrDomEventTarget* target, PrJsValue callback, PrDomEventListener* out);

// Writes the callback of an event handler of `target` that calls `function`, with one reference, as a binding that
// compiles an event handler content attribute makes it (html/#getting-the-current-value-of-the-event-handler). The
// target's wrapper keeps the function alive while the target holds the callback.
void prDomJsEventHandlerCallback(PrDomJs* binding, PrDomEventTarget* target, PrJsValue function,
    PrDomEventHandlerCallback* out);

// Defines the event handler IDL attributes `handlers` (html/#event-handler-idl-attributes) on the realm's interface
// `interface`, whose objects are event targets.
void prDomJsDefineEventHandlers(PrDomJs* binding, PrStringView interface, const PrDomEventHandler* handlers, uint32_t count);

// Defines every event handler IDL attribute of the mixins `mixins` on the interface `interface`, which includes them,
// as HTMLElement and Document include GlobalEventHandlers.
void prDomJsDefineEventHandlerMixins(PrDomJs* binding, PrStringView interface, PrDomEventHandlerMixins mixins);

// Returns a new DOMRect of `rect`, and a new DOMRectList of `count` rectangles, in the current scope.
PrJsObject* prDomJsRect(PrDomJs* binding, PrDomRect rect);

// Returns a new DOMRectReadOnly of `rect`, in the current scope, as an observer's entries give their rectangles.
PrJsObject* prDomJsRectReadOnly(PrDomJs* binding, PrDomRect rect);
PrJsObject* prDomJsRectList(PrDomJs* binding, const PrDomRect* PR_NULLABLE rects, uint32_t count);

// Parses a string that DOMMatrix's constructor takes, a transform list in CSS's syntax, into `out`. Returns Syntax for
// one that does not parse. CSS's binding sets the binding's parser, without which no string describes a matrix.
typedef PrStatus (*PrDomJsMatrixParseFn)(PrStringView text, PrDomMatrix* out);
void prDomJsSetMatrixParser(PrDomJs* binding, PrDomJsMatrixParseFn PR_NULLABLE parse);

// Returns a new DOMMatrix of `matrix`, and a new DOMPoint of `point`, in the current scope.
PrJsObject* prDomJsMatrix(PrDomJs* binding, PrDomMatrix matrix);
PrJsObject* prDomJsPoint(PrDomJs* binding, PrDomPoint point);

// The matrix that a DOMMatrix holds, which the caller may change, or that a DOMMatrixReadOnly holds unless
// `mutableOnly`. Null for any other value. A caller that changes it stores the change with prDomJsMatrixCommit.
PrDomMatrix* PR_NULLABLE prDomJsMatrixFromValue(PrJsValue value, bool mutableOnly);

// Stores a change to the matrix of `value` (prDomJsMatrixFromValue), if it reflects a value that another module keeps
// (PrDomReflected). Returns false with a NoModificationAllowedError pending for a value that cannot change.
bool prDomJsMatrixCommit(PrJsRealm* realm, PrJsValue value);

// Reads a DOMPointInit (geometry-1/#dictdef-dompointinit), and the matrix that a DOMMatrix2DInit describes
// (geometry-1/#create-a-dommatrix-from-the-2d-dictionary), whose undefined is the identity. Throw a TypeError for a
// value that is not a dictionary, or for an alias that disagrees with its element.
bool prDomJsPointInitRead(PrJsRealm* realm, PrJsValue value, PrDomPoint* out);
bool prDomJsMatrix2DInitRead(PrJsRealm* realm, PrJsValue value, PrDomMatrix* out);

// Write the point of a DOMPointReadOnly, or the rectangle of a DOMRectReadOnly, of either interface or one that derives
// from it, as an argument of that interface type takes it. Return false for any other value.
bool prDomJsPointFromValue(PrJsValue value, PrDomPoint* out);
bool prDomJsRectFromValue(PrJsValue value, PrDomRect* out);

// Return the DOMPoint, the DOMRect or the DOMMatrix of the realm that reflects `reflected` (PrDomReflected), in the
// current scope, the same object while it lives. The realm has a DOM binding.
PrJsObject* prDomJsPointReflecting(PrJsRealm* realm, PrDomReflected* reflected);
PrJsObject* prDomJsRectReflecting(PrJsRealm* realm, PrDomReflected* reflected);
PrJsObject* prDomJsMatrixReflecting(PrJsRealm* realm, PrDomReflected* reflected);

// The value that a reflecting DOMPoint, DOMRect or DOMMatrix reflects, or null for any other value.
PrDomReflected* PR_NULLABLE prDomJsReflectedFromValue(PrJsValue value);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
