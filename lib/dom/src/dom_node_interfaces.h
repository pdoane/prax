// The node tree: the interfaces that derive Node directly.
//
// dom - https://dom.spec.whatwg.org/

#pragma once

#include "pr/blob.h"
#include "pr/byte_view.h"
#include "pr/charset_names.h"
#include "pr/compress.h"
#include "pr/dom.h"
#include "pr/layout_style.h"
#include "pr/layout_tree.h"
#include "pr/mime_sniff.h"
#include "pr/string_view.h"

#include "dom/src/dom_attribute.h"
#include "dom/src/dom_node_base.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns the hash by which an attribute is found from its name (DomAttr::hash). For a name known at compile time, the
// hash is computed at compile time.
constexpr uint32_t domAttributeHash(PrStringView name) {
    return uint32_t(perfectHashLower(name.data, name.size, kPerfectHashSeed));
}

// An attribute (dom/#interface-attr).
struct DomAttr : PrDomNode {
    PrRawString name;                    // the local name
    PrRawString value;
    uint32_t hash;                    // domAttributeHash(name), for lookups that fold case and those that do not
    uint8_t prefix;                   // namespace prefix as 1 + its index in DomDocument::prefixes, or 0 for none
};

// An element's local name as a number, for comparing names. For a name that a spec defines as an element of its
// namespace, the number is the PrDomTag. From PrDomTag_Count up, the number is an atom of the document's local names.
typedef uint32_t DomTagId;

// An element (dom/#interface-element).
struct DomElement : PrDomNode {
    PrDomAttr* PR_NULLABLE firstAttribute;   // attributes, in the order they were added
    PrDomAttr* PR_NULLABLE lastAttribute;
    CssElementStyle* PR_NULLABLE style; // HTMLElement and HTMLStyleElement style data
    DomElementState* PR_NULLABLE state;
    uint32_t classes;                 // classes (dom/#concept-class) as a list of the document's, or kDomClassesNone
    DomTagId tag;                     // local name
};

// The base of the nodes that hold data (dom/#interface-characterdata).
struct DomCharacterData : PrDomNode {
    PrRawString data;
};

// A document fragment (dom/#documentfragment).
struct DomDocumentFragment : PrDomNode {
    // The host (dom/#concept-documentfragment-host). This is the template whose contents the fragment is, or the host
    // of a shadow root. The host owns the fragment.
    PrDomElement* PR_NULLABLE host;
};

// A doctype (dom/#interface-documenttype).
struct DomDocumentType : PrDomNode {
    PrRawString name;
    PrRawString publicId;                // the null string if the doctype has none
    PrRawString systemId;                // the null string if the doctype has none
};

// A document's mode (dom/#interface-document).
enum {
    DomQuirks_No,
    DomQuirks_Yes,
    DomQuirks_Limited,
};
typedef uint8_t DomQuirks;

// The purpose of a fetched resource (fetch/#concept-request-destination).
enum {
    DomFetchDestination_Document,
    DomFetchDestination_Frame,      // the document of a frame element
    DomFetchDestination_Iframe,     // the document of an iframe element
    DomFetchDestination_Script,
    DomFetchDestination_Style,
    DomFetchDestination_Image,
    DomFetchDestination_Font,
    DomFetchDestination_Media,
    DomFetchDestination_Object,
    DomFetchDestination_Embed,
    DomFetchDestination_Empty,      // a script's fetch()
    DomFetchDestination_Json,       // a JSON module script
};
typedef uint8_t DomFetchDestination;

// What in a document causes a fetch, for those causes that the document's styles and media know of
// (fetch/#request-initiator-type). The browsing context knows the others.
enum {
    DomFetchInitiator_Other,
    DomFetchInitiator_Css,
    DomFetchInitiator_Link,
    DomFetchInitiator_Audio,
    DomFetchInitiator_Video,
};
typedef uint8_t DomFetchInitiator;

// A fetch that a document asks of its browsing context (html/#create-a-potential-cors-request): the absolute URL of the
// resource, without its fragment, what it is for, the CORS settings that decide its mode and credentials, and what
// caused it. A fetch for an element takes the element's CORS settings attribute. A frame's or an object's document is
// fetched as a navigation, whatever its settings.
struct DomFetchRequest {
    PrStringView url;
    DomFetchDestination destination;
    DomCorsSettings cors;
    DomFetchInitiator initiator;

    // The element's referrerpolicy attribute, or the null view.
    PrStringView referrerPolicy = PrStringView{nullptr, 0};
};

// The result of a fetch: the resource's body and its MIME type, or a network error for a status other than Ok. The body
// is a blob, null for a network error, which a receiver that keeps the bytes retains. The MIME type is the null view if
// none is known. The views are valid during the call that receives the result.
struct DomFetchResult {
    PrStatus status;
    uint16_t responseStatus;        // the response's status (fetch/#concept-response-status), or 0 for a network error
    const PrBlob* PR_NULLABLE body;
    PrStringView contentType;       // the MIME type that the Content-Type headers give, or the null view for none
    PrStringView contentLanguage;   // the Content-Language header, or the null view for none
    PrStringView url;               // the response's URL after redirects, without its fragment, or the null view
    bool opaque;                    // true for an opaque response (fetch/#concept-filtered-response-opaque)
    bool sameOrigin;                // the response's URL has the origin of the document that fetched it
    PrMimeSniffFlags sniffFlags;    // the flags of the response's metadata (mimesniff/#handling-a-resource)
};

// Returns the body of `result` as text, valid during the call that receives the result: the empty view for a body of no
// bytes, and the null view for a network error.
inline PrStringView domFetchText(const DomFetchResult* result) {
    if (result->body == nullptr)
        return PrStringView{nullptr, 0};
    PrByteView bytes = prBlobBytes(result->body);
    if (bytes.data == nullptr)
        return "";
    return PrStringView{reinterpret_cast<const char*>(bytes.data), bytes.size};
}

// Returns true if the fetch received a response whose status is ok (fetch/#ok-status).
inline bool domFetchIsOk(const DomFetchResult* result) {
    return result->status == PrStatus_Ok && result->responseStatus >= 200 && result->responseStatus < 300;
}

// Called once with the result of a fetch.
typedef void (*DomFetchFn)(void* PR_NULLABLE data, const DomFetchResult* result);

// An image that a document's browsing context decodes for a style (DomDocumentHost::decodeImage). One of `image` and
// `variants` is set.
struct DomDecodedImage {
    // The decoded image. The source states the orientation that displays it (PrTextureDesc::orientation).
    const PrTextureSource* PR_NULLABLE image;

    DomImageVariants variants;                  // an SVG image, which draws in the environment of each element
    PrLayoutNaturalSize natural;                // as the image's orientation displays it
};

// What an element's legacy-pre-activation behavior changed (dom/#eventtarget-legacy-pre-activation-behavior), which its
// legacy-canceled-activation behavior restores: a checkbox's checkedness and indeterminacy, and the radio of a radio's
// group that was checked, which the dispatch holds a reference to.
struct DomActivationSaved {
    bool checked;
    bool indeterminate;
    PrDomElement* PR_NULLABLE previous;
};

// The services that a document's browsing context provides for it (html/#fetching-resources, html/#queue-a-task). A
// document with no browsing context has no host, and fetches nothing.
struct DomDocumentHost {
    void* PR_NULLABLE context;

    // The agent whose event loop runs the document's tasks and microtasks (html/#relevant-agent), or null for a host
    // with no event loop, whose documents queue no microtasks.
    PrDomAgent* PR_NULLABLE agent;

    // Fetches what `request` asks for, and calls `done` with `data` and the result. The call to `done` happens during
    // this call if the result is already available, and otherwise in a task once it arrives. The document's load event
    // waits for the fetch, except for a font or media. If the browsing context drops the fetch first, it calls `drop`
    // with `data` instead, if `drop` is given.
    void (*PR_NONNULL fetch)(void* PR_NULLABLE context, const DomFetchRequest* request, DomFetchFn done,
        void* PR_NULLABLE data, void (*PR_NULLABLE drop)(void* PR_NULLABLE data));

    // The codec that decompresses the compressed fonts that the document loads, or null for none.
    const PrCompressCodecSet* PR_NULLABLE compress;

    // Decodes the image `bytes`, which a style names, into what draws it: a decoded image, or an SVG image's variants,
    // with a reference for the caller in either case. `url` is the absolute URL that named the image, whose fragment an
    // SVG image takes its view and the span of its animations from. Writes its natural dimensions, which an SVG image
    // may lack. Returns false if the bytes are not an image that the browsing context decodes. Null if the browsing
    // context decodes no images.
    bool (*PR_NULLABLE decodeImage)(void* PR_NULLABLE context, PrByteView bytes, PrStringView url, DomDecodedImage* out);

    // Returns true if decodeImage decodes images of the MIME type `type`, a string that a style names, as an
    // image-set()'s type() does (css-images-4/#image-set-notation). False for a string that is not a valid MIME type.
    // Null if the browsing context decodes no images.
    bool (*PR_NULLABLE decodesImageType)(void* PR_NULLABLE context, PrStringView type);

    // Brings the document's presentation up to date, as a read of its layout needs: its styles and boxes, the content
    // that the browsing context draws in them, such as that of svg elements, and their layout. Null if the
    // presentation's own update suffices (cssPresentationFlush).
    void (*PR_NULLABLE updatePresentation)(void* PR_NULLABLE context);

    // Writes the extent of the document's viewport in CSS pixels as it is now, and returns true. First brings up to
    // date what decides the extent: for a frame's document, the parent document's layout of the iframe. Returns false
    // if the viewport is the one that the document was last laid out in, as for a document whose viewport the host sets
    // when it paints. Null for a host that always returns false.
    bool (*PR_NULLABLE viewport)(void* PR_NULLABLE context, PrVec2* out);

    // Returns the element of the document around this one whose content this document's browsing context is, as an
    // iframe, if that document is same origin with this one. Returns null if the browsing context is top-level, nothing
    // holds it, or the document around it is of another origin. Null for a host whose documents are all top-level.
    PrDomElement* PR_NULLABLE (*PR_NULLABLE sameOriginContainer)(void* PR_NULLABLE context);

    // Tells the browsing context that the document's sheets that block scripts or rendering have changed. A script that
    // waits for them may then run, or the document's rendering may start.
    void (*PR_NONNULL sheetsChanged)(void* PR_NULLABLE context);

    // Runs `run` with `data` in a task of its own, after the current one. If the task is discarded without running,
    // calls `drop` with `data` instead. If `drop` is null, nothing is done in that case.
    void (*PR_NONNULL queueTask)(void* PR_NULLABLE context, void (*PR_NONNULL run)(void* data),
        void* data, void (*PR_NULLABLE drop)(void* data));

    // Runs `run` in the same way as queueTask, in a task that the document's load event waits for
    // (html/#delay-the-load-event).
    void (*PR_NONNULL queueDelayingTask)(void* PR_NULLABLE context, void (*PR_NONNULL run)(void* data), void* data,
        void (*PR_NULLABLE drop)(void* data));

    // Compiles `body` into the callback of the event handler `handler` of `target`
    // (html/#getting-the-current-value-of-the-event-handler). `body` is the text of the event handler content attribute
    // of `element`. `out` holds one reference to the callback. Returns false, with the error reported, if `body` does
    // not compile.
    bool (*PR_NONNULL compile)(void* PR_NULLABLE context, PrDomEventTarget* target,
        PrDomElement* element, PrDomEventHandler handler, PrStringView body, PrDomEventHandlerCallback* out);

    // Called when an element for which domEmbeds is true is connected or disconnected, with the null view for
    // `attribute`, or when the element's attribute `attribute` changes.
    void (*PR_NONNULL embedChanged)(void* PR_NULLABLE context, PrDomElement* element, PrStringView attribute);

    // Called when an element for which domEmbeds is true is removed from `oldParent`, where `oldNext` followed it, or
    // null if it was the last child (dom/#concept-node-remove-ext). Null for a host whose content does not depend on
    // its siblings.
    void (*PR_NULLABLE embedRemoved)(void* PR_NULLABLE context, PrDomElement* element, PrDomNode* oldParent,
        PrDomNode* PR_NULLABLE oldNext);

    // Called after an element for which domEmbeds is true moves into the host's document (dom/#concept-node-adopt-ext).
    // Null for a host whose content does not depend on adoption.
    void (*PR_NULLABLE embedAdopted)(void* PR_NULLABLE context, PrDomElement* element);

    // Called after an element for which domEmbeds is true moves out of the host's document, which another document
    // adopted it into, so that the host lets go of what it keeps for the element. Null for a host that keeps nothing
    // for such elements.
    void (*PR_NULLABLE embedAdoptedAway)(void* PR_NULLABLE context, PrDomElement* element);

    // Prepares a script element that is not parser-inserted (html/#prepare-the-script-element), as its post-connection
    // steps do: once an insertion that connects it ends, when its children change while it is connected, and when its
    // source attribute is set while it is connected (html/#script-processing-model). Null for a host that runs no
    // scripts.
    void (*PR_NULLABLE prepareScript)(void* PR_NULLABLE context, PrDomElement* element);

    // Returns the states among `wanted` that the element is in, as the application knows them. Null if the application
    // reports no states.
    PrDomHostState (*PR_NULLABLE elementState)(void* PR_NULLABLE context, const PrDomElement* element, PrDomHostState wanted);

    // Returns true if the element has activation behavior (dom/#eventtarget-activation-behavior), which a click
    // dispatched at it or at a descendant runs. Null if no element has activation behavior.
    bool (*PR_NULLABLE activates)(void* PR_NULLABLE context, const PrDomElement* element);

    // Runs the element's activation behavior for `event`, which is a click that was dispatched at the element or at a
    // descendant and that nothing canceled.
    void (*PR_NULLABLE activate)(void* PR_NULLABLE context, PrDomElement* element, PrDomEvent* event);

    // Run the legacy-pre-activation behavior of an element that a click is about to activate, before the click's
    // listeners, writing what it changed to `saved`, and the legacy-canceled-activation behavior, which restores
    // `saved` if a listener canceled the click (dom/#concept-event-dispatch). Null if no element has them.
    void (*PR_NULLABLE preActivate)(void* PR_NULLABLE context, PrDomElement* element, DomActivationSaved* saved);
    void (*PR_NULLABLE cancelActivation)(void* PR_NULLABLE context, PrDomElement* element, const DomActivationSaved* saved);
};

// The type of a document (dom/#concept-document-type).
enum {
    DomDocumentKind_Xml,
    DomDocumentKind_Html,
};
typedef uint8_t DomDocumentKind;

// The readiness of a document (html/#current-document-readiness).
enum {
    DomReadiness_Complete,      // a document that no parser is loading
    DomReadiness_Loading,
    DomReadiness_Interactive,
};
typedef uint8_t DomReadiness;

// A subscriber of a document (dom_hooks.h): the changes that it follows, and the context that it takes.
struct DomDocumentSubscriber {
    const DomDocumentHooks* PR_NULLABLE hooks;
    void* PR_NULLABLE context;
};

// The number of subscribers that a document has room for: CSS, HTML, HTML's render-blocking element set, SVG, MathML,
// the document's presentation, and what SVG draws in the presentation.
constexpr uint32_t kDomDocumentSubscribers = 7;

// The number of entries of DomDocumentHooks (DomHook_Count).
constexpr uint32_t kDomDocumentHooks = 26;

// The document that a node was made in, while the node belongs to another. Script finds the node's realm by it
// (html/#concept-relevant-realm), which adoption does not change.
struct DomCreation {
    PrDomNode* node;
    PrDomDocument* document;            // which the record holds a reference to
};

// A document's records of the documents that its nodes with DomNode::madeElsewhere were made in.
struct DomCreations {
    RawArray<DomCreation> creations;
    HashIndex index;                    // `creations` by prHashPointer of the node
};

// A document (dom/#interface-document).
struct DomDocument : PrDomNode {
    PrUrl* url;                       // dom/#concept-document-url

    // html/#concept-document-about-base-url: the base URL that an about:srcdoc or about:blank document falls back to,
    // its container's or its creator's as it began, or null.
    PrUrl* PR_NULLABLE aboutBaseUrl;

    // The content type (dom/#concept-document-content-type). It is an external string if the engine names the type, and
    // otherwise a copy of the type that a load or a caller gave.
    PrRawString contentType;

    // The sources of the default language (html/#pragma-set-default-language): the tag that the last content-language
    // pragma set, and the first tag of the Content-Language header that the document was loaded with. Each is the null
    // string if nothing gave one.
    PrRawString languagePragma;

    PrRawString languageHeader;

    PrDomNode* PR_NULLABLE detached;                            // roots of the document's other trees

    // The inert document that holds the contents of this document's templates, created by the first template
    // (html/#appropriate-template-contents-owner-document). The document holds a reference to it. An inert document
    // names itself, and holds no reference.
    PrDomDocument* PR_NULLABLE templateDocument;

    // The document that this inert document holds template contents for, uncounted, which clears this when it goes.
    PrDomDocument* PR_NULLABLE templateOwner;

    DomDocumentSubscriber subscribers[kDomDocumentSubscribers]; // what follows its changes (dom_hooks.h)
    CssRoot* PR_NULLABLE style;
    DomIds* PR_NULLABLE ids;           // created by the first connected element with an ID
    DomClasses* PR_NULLABLE classes;   // classes of the elements, created by the first class attribute
    AtomTable* PR_NULLABLE localNames; // local names of elements that no tag names, created by the first such name

    // The selector lists that the document's queries parsed, created on first use (css_selector_match.h).
    mutable CssSelectorCache* PR_NULLABLE selectors;

    // The environment of the browsing context, which the document's media queries are evaluated against.
    const CssMediaEnvironment* PR_NULLABLE media;

    // The Window of the document. An event reaches the Window after the document (html/#the-window-object).
    PrDomEventTarget* PR_NULLABLE global;

    // The clock of the document's relevant global, whose times the events that the engine creates for the document
    // carry (dom/#dom-event-timestamp), or null for a document that takes its global's from another (domDocumentNow). A
    // discarded document keeps it, as script still reaches the document through its former window.
    const PrClock* PR_NULLABLE clock;

    // For a document that DOMImplementation or DOMParser made, the document whose origin it has
    // (html/#concept-document-origin), or null. The document holds a reference to it.
    PrDomDocument* PR_NULLABLE originDocument;

    const DomDocumentHost* PR_NULLABLE host;
    AtomTable* PR_NULLABLE namespaces;                 // URLs of the namespaces from PrDomNamespace_Other on, if any
    AtomTable* PR_NULLABLE prefixes;                   // prefixes that the document's attributes have, if any
    RawArray<PrDomNode* PR_NONNULL> holds;             // nodes that the engine holds (domNodeHold), each listed once
    RawArray<PrDomElement* PR_NONNULL> formAttributed; // listed elements with a form attribute (dom_control.h)
    DomMutationObservers* PR_NULLABLE observers;       // created by the first registration
    DomSlots* PR_NULLABLE slots;                       // created by the first shadow root
    DomCreations* PR_NULLABLE creations;               // created by the first node adopted from another document
    DomUses* PR_NULLABLE uses;                         // created by the first connected use element (dom_use.h)

    // Returns the href that animations give a use element, which it references in place of its own, or the null view
    // (dom_use.h). Null while no animations follow the document.
    PrStringView (*PR_NULLABLE animatedHref)(const PrDomElement* use);
    DomResources* PR_NULLABLE resources;               // created by the first reference to another document
                                                       // (dom_resource.h)
    PrDomRange* PR_NULLABLE ranges;                    // live ranges (dom/#concept-live-range), kept current by the
                                                       // document's mutations
    struct PrDomNodeIterator* PR_NULLABLE iterators;   // the iterators whose root is in the document
    PrDomSelection* PR_NULLABLE selection;             // created on first access

    // The registry of the document's window (dom/#document-custom-element-registry).
    const PrDomCustomElementRegistry* PR_NULLABLE customElements;

    // The focused area of the document (html/#focused-area-of-the-document) if it is an element, or null if it is the
    // viewport.
    PrDomElement* PR_NULLABLE focused;

    // The sequential focus navigation starting point (html/#sequential-focus-navigation-starting-point), or null if it
    // is unset. It is an element, or the position just after an element in tree order if `navigationStartAfter` is set.
    // Focus moves it to the element focused, and a press to the element pressed. When the tree loses the node that
    // holds it, the starting point moves to where that node was, after the element that preceded the node.
    PrDomElement* PR_NULLABLE navigationStart;

    // The elements with an autofocus attribute inserted into the document, in order, which its top-level document has
    // yet to flush (html/#autofocus-candidates). An element that leaves the document leaves the list. The top-level
    // document gathers the candidates of its frames' documents with its own.
    RawArray<PrDomElement* PR_NONNULL> autofocusCandidates;

    // The top layer (css-position-4/#document-top-layer), last on top, and those of its elements that are pending
    // removal (css-position-4/#pending-top-layer-removals), in the order of their requests. Each is connected
    // (dom_top_layer.h).
    RawArray<PrDomElement* PR_NONNULL> topLayer;
    RawArray<PrDomElement* PR_NONNULL> topLayerRemovals;

    PrDomElement* PR_NULLABLE hovered;  // connected element that the user designates (html/#selector-hover)
    PrDomElement* PR_NULLABLE active;   // connected element being activated (html/#selector-active)
    PrDomElement* PR_NULLABLE target;   // connected element that the URL's fragment indicates (html/#target-element)

    // Changed by each change to the children of the document's nodes, to the attributes of its elements, and to which
    // nodes it has (domTreeChanged). Live collections and lists of its nodes answer from their caches until the version
    // changes. Every version is new to the process, so that no document's version is ever one that a cache saw.
    uint64_t treeVersion;

    DomDocumentKind kind;
    DomReadiness readiness;
    PrCharset charset;                      // dom/#concept-document-encoding
    uint32_t throwOnDynamicMarkupInsertion; // html/#throw-on-dynamic-markup-insertion-counter
    uint32_t unloadCounter;                 // html/#unload-counter
    uint32_t baseElements;                  // number of connected HTML base elements, including those in shadow trees

    // True if the focused element shows that it has the focus (selectors-4/#the-focus-visible-pseudo).
    bool focusVisible;

    // True if the last input that the document took was a press, and false after a key.
    bool pressInput;

    bool autofocusProcessed;    // html/#autofocus-processed-flag, for a top-level document
    bool pageShowing;           // html/#page-showing
    bool unloadHidden;          // unloading hid the document (html/#unload-a-document), whatever its context shows
    bool navigationStartAfter;  // the starting point is just after `navigationStart`, where a removed node was

    // True if the document has created an HTML option or selectedcontent element. From then on, changes to its trees
    // run the steps of those elements (dom_select.h).
    bool options;

    // True if the document has created a form-associated element or a form. From then on, changes to its trees run the
    // steps of controls (dom_control.h).
    bool controls;

    // True if the document has created an HTML details element. From then on, insertions into its trees run the details
    // elements' insertion steps (html/#the-details-element).
    bool details;

    // True if the document has created an SVG animation element: animate, set, animateMotion or animateTransform. From
    // then on, insertions into its trees look for them (svg_animate.h).
    bool animations;

    DomQuirks quirks;
    uint8_t referrerPolicy;     // referrer-policy/#referrer-policies, by the values of PrFetchReferrerPolicy

    // By DomHook, the bits of the subscribers that have the entry (dom_hooks.h).
    uint8_t followers[kDomDocumentHooks];
};

} // namespace pr_impl

// C opaque types
struct PrDomAttr : pr_impl::DomAttr {};
struct PrDomElement : pr_impl::DomElement {};
struct PrDomCharacterData : pr_impl::DomCharacterData {};
struct PrDomDocumentFragment : pr_impl::DomDocumentFragment {};
struct PrDomDocumentType : pr_impl::DomDocumentType {};
struct PrDomDocument : pr_impl::DomDocument {};
struct PrDomImplementation : PrDomDocument {};

PR_ASSUME_NONNULL_END
