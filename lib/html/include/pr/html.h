// HTML elements, parsing and the Window
//
// html - https://html.spec.whatwg.org/

#pragma once

#include "pr/base.h"
#include "pr/canvas.h"
#include "pr/css.h"
#include "pr/css_presentation.h"
#include "pr/css_view.h"
#include "pr/dom.h"
#include "pr/fetch_blob.h"
#include "pr/raw_string.h"
#include "pr/status.h"
#include "pr/string_view.h"
#include "pr/url.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The interfaces that this header declares, each named for its web interface.
typedef struct PrHtmlElement PrHtmlElement;
typedef struct PrHtmlAnchorElement PrHtmlAnchorElement;
typedef struct PrHtmlAreaElement PrHtmlAreaElement;
typedef struct PrHtmlBaseElement PrHtmlBaseElement;
typedef struct PrHtmlCanvasElement PrHtmlCanvasElement;
typedef struct PrHtmlDialogElement PrHtmlDialogElement;
typedef struct PrHtmlIFrameElement PrHtmlIFrameElement;
typedef struct PrHtmlImageElement PrHtmlImageElement;
typedef struct PrHtmlLinkElement PrHtmlLinkElement;
typedef struct PrHtmlMapElement PrHtmlMapElement;
typedef struct PrHtmlMediaElement PrHtmlMediaElement;
typedef struct PrHtmlTrackList PrHtmlTrackList;
typedef struct PrHtmlMetaElement PrHtmlMetaElement;
typedef struct PrHtmlPictureElement PrHtmlPictureElement;
typedef struct PrHtmlScriptElement PrHtmlScriptElement;
typedef struct PrHtmlSourceElement PrHtmlSourceElement;
typedef struct PrHtmlStyleElement PrHtmlStyleElement;
typedef struct PrHtmlSlotElement PrHtmlSlotElement;
typedef struct PrHtmlTemplateElement PrHtmlTemplateElement;
typedef struct PrHtmlErrorEvent PrHtmlErrorEvent;
typedef struct PrHtmlPromiseRejectionEvent PrHtmlPromiseRejectionEvent;
typedef struct PrHtmlMessageEvent PrHtmlMessageEvent;
typedef struct PrHtmlPageRevealEvent PrHtmlPageRevealEvent;
typedef struct PrHtmlTimerHandler PrHtmlTimerHandler;
typedef struct PrHtmlFrameRequestCallback PrHtmlFrameRequestCallback;
typedef struct PrHtmlIdleRequestCallback PrHtmlIdleRequestCallback;
typedef struct PrHtmlWindow PrHtmlWindow;
typedef struct PrHtmlPreferenceObject PrHtmlPreferenceObject;
typedef struct PrHtmlPerformance PrHtmlPerformance;
typedef struct PrHtmlScreenOrientation PrHtmlScreenOrientation;

// ---------------------------------------------------------------------------------------------------------------------
// DOMParser (html)

// The types that a DOMParser parses, each named for its MIME type (html/#domparsersupportedtype). TextHtml parses HTML,
// and every other type parses XML.
enum {
    PrHtmlDomParserSupportedType_TextHtml,
    PrHtmlDomParserSupportedType_TextXml,
    PrHtmlDomParserSupportedType_ApplicationXml,
    PrHtmlDomParserSupportedType_ApplicationXhtmlXml,
    PrHtmlDomParserSupportedType_ImageSvgXml,
};
typedef uint8_t PrHtmlDomParserSupportedType;

// Creates a document from `source` parsed as `type`, without running its scripts (html/#dom-domparser-parsefromstring).
// The caller holds the one reference. If an XML source is not well-formed, the document holds a parsererror element
// that describes the error. The document has the origin of `creator`, the document of the parser's global, or of no
// document if it is null.
PrDomDocument* prHtmlDomParserParseFromString(PrDomDocument* PR_NULLABLE creator, PrStringView source,
    PrHtmlDomParserSupportedType type);

// ---------------------------------------------------------------------------------------------------------------------
// DOM parsing and serialization (html)
//
// The members that HTML adds to every Element (html/#dom-parsing-and-serialization).

// Writes to `out` the serialization of the children of `node`, an element, a shadow root, a document or a fragment, as
// the fragment serializing algorithm does (html/#fragment-serializing-algorithm-steps): HTML's in an HTML document, and
// otherwise XML's of each child (pr/dom_xml.h), which innerHTML requires to be well-formed
// (html/#dom-element-innerhtml) and a request's body does not. Returns InvalidState, with the null string, for children
// that `requireWellFormed` refuses. The caller resets the string.
PrStatus prHtmlSerializeFragment(const PrDomNode* node, bool requireWellFormed, PrRawString* out);

// Replaces the children of `node` with `markup` parsed as a fragment, as HTML in an HTML document and as XML in any
// other (DOM-Parsing/#dfn-fragment-parsing-algorithm). `node` is an element, a shadow root or a template's contents.
// The context of the parse is the element, the shadow root's host, or the template whose contents they are. Returns
// Syntax, and changes nothing, for XML that is not well-formed, and InvalidState for any other node.
PrStatus prHtmlSetInnerHtml(PrDomNode* node, PrStringView markup);

// Replaces the children of `node`, an element or a shadow root, with `markup` parsed as prHtmlSetInnerHtml parses it,
// but with declarative shadow roots allowed (html/#dom-element-sethtmlunsafe): a template with a shadowrootmode
// attribute attaches a shadow root to its parent. A template's children are its contents.
PrStatus prHtmlSetHtmlUnsafe(PrDomNode* node, PrStringView markup);

// Writes to `out` the serialization of the element itself (html/#dom-element-outerhtml), HTML's in an HTML document and
// otherwise XML's, which must be well-formed: returns InvalidState, with the null string, for one that is not. The
// caller resets the string.
PrStatus prHtmlOuterHtml(const PrDomElement* element, PrRawString* out);

// Replaces the element with `markup` parsed as a fragment in the context of its parent. Returns ReadOnly if the parent
// is a document, and does nothing if the element has no parent.
PrStatus prHtmlSetOuterHtml(PrDomElement* element, PrStringView markup);

// Parses `markup` as a fragment and inserts it at `where` (html/#dom-element-insertadjacenthtml). Returns ReadOnly if
// `where` is outside the element and the element's parent is null or a document. Otherwise returns any failure of the
// mutation algorithms.
PrStatus prHtmlInsertAdjacentHtml(PrDomElement* element, PrDomInsertPosition where, PrStringView markup);

// ---------------------------------------------------------------------------------------------------------------------
// HTMLOrSVGElement (html)
//
// The members that HTML adds to HTML, SVG and MathML elements (html/#htmlorsvgelement).

// The members of FocusOptions (html/#focusoptions). `focusVisible` applies only if `hasFocusVisible` is set.
typedef struct PrHtmlFocusOptions {
    bool preventScroll;
    bool focusVisible;
    bool hasFocusVisible;
} PrHtmlFocusOptions;

// Returns the options that a focus without options uses, with every member false.
static inline PrHtmlFocusOptions prHtmlFocusOptionsDefault(void) {
    PrHtmlFocusOptions value = {};
    return value;
}

// Moves the focus to the element if it is a focusable area, and fires the focus events (html/#dom-focus). Focus that a
// script moves is shown unless `options` says otherwise.
void prHtmlFocus(PrDomElement* element, const PrHtmlFocusOptions* PR_NULLABLE options);

// Removes the focus from the element if it has it, and fires the blur events (html/#dom-blur).
void prHtmlBlur(PrDomElement* element);

// Returns the tabindex attribute as an integer (html/#dom-tabindex). If the attribute is absent or does not parse,
// returns 0 for an element that is focusable by its kind, such as a link or a form control, and -1 for any other
// element. prHtmlSetTabIndex sets the attribute.
int32_t prHtmlTabIndex(const PrDomElement* element);
void prHtmlSetTabIndex(PrDomElement* element, int32_t value);

// ---------------------------------------------------------------------------------------------------------------------
// Document (html)
//
// The members that HTML adds to every Document (html/#the-document-object).

// Returns the window whose document this is, or null if there is none (html/#dom-document-defaultview).
PrHtmlWindow* PR_NULLABLE prHtmlDocumentDefaultView(PrDomDocument* document);

// Returns the effective domain of the document's origin (html/#dom-document-domain), or the empty string for an opaque
// origin or a document with no window. The caller releases the text.
PrRawString prHtmlDocumentDomain(PrDomDocument* document);

// Sets the domain of the document's origin to `value`, parsed as a host (html/#dom-document-domain). Returns NotAllowed
// if the document has no window, is sandboxed from setting its domain, or has no effective domain, or if `value` is
// neither that domain nor a registrable domain suffix of it (html/#is-a-registrable-domain-suffix-of-or-is-equal-to): a
// suffix after a dot that is not within its public suffix.
PrStatus prHtmlDocumentSetDomain(PrDomDocument* document, PrStringView value);

// Returns the URL of the document that navigated to `document`, as its referrer policy left it, or the empty view for
// none (html/#dom-document-referrer).
PrStringView prHtmlDocumentReferrer(PrDomDocument* document);

// Creates a blob URL of `blob` for the window's origin, which lasts until it is revoked or the window closes
// (FileAPI/#dfn-createObjectURL).
PrRawString prHtmlWindowCreateObjectUrl(PrHtmlWindow* window, const PrFetchBlob* blob);

// Revokes `url`, if the window's origin created it (FileAPI/#dfn-revokeObjectURL).
void prHtmlWindowRevokeObjectUrl(PrHtmlWindow* window, PrStringView url);

// Queues `body` to be sent to `url` (beacon/#sec-processing-model). Returns InvalidData for a URL that is not HTTP(S),
// and writes false to `*queued` for a body over the limit that a keepalive fetch has.
PrStatus prHtmlWindowSendBeacon(PrHtmlWindow* window, PrStringView url, PrByteView body, PrStringView contentType, bool* queued);

// Returns the content attribute `name` of the document's body, or the empty string if it has none or its body element
// is not a body, and sets it (html/#dom-document-fgcolor).
PrStringView prHtmlDocumentBodyAttribute(PrDomDocument* document, PrStringView name);
void prHtmlDocumentSetBodyAttribute(PrDomDocument* document, PrStringView name, PrStringView value);

// Returns the script element whose classic script is running (html/#dom-document-currentscript). Returns null if no
// script is running, or if a module script is running.
PrDomElement* PR_NULLABLE prHtmlDocumentCurrentScript(PrDomDocument* document);

// Removes the document's children and listeners (html/#dom-document-open). A script-created parser then parses the
// writes that follow until prHtmlDocumentClose. Returns InvalidState for an XML document. Also returns InvalidState
// while the document's parser constructs a custom element or runs the reactions that follow
// (html/#throw-on-dynamic-markup-insertion-counter). prHtmlDocumentWrite and prHtmlDocumentClose return InvalidState in
// the same cases. Does nothing for a document that is not a browsing context's current document, or while its parser
// runs a script or parses a load.
PrStatus prHtmlDocumentOpen(PrDomDocument* document);

// Parses `text` (html/#dom-document-write). For a script that the document's parser runs, `text` is inserted at the
// parser's read position. Otherwise it is appended to the input that prHtmlDocumentOpen opened. If no input is open and
// no load is under way, the write opens one. Returns InvalidState for an XML document, and does nothing for a document
// that is not a browsing context's current document.
PrStatus prHtmlDocumentWrite(PrDomDocument* document, PrStringView text);

// Ends the input that prHtmlDocumentOpen opened, and the parse of that input (html/#dom-document-close).
PrStatus prHtmlDocumentClose(PrDomDocument* document);

// The readiness of a document (html/#current-document-readiness). A document that no parser loads is Complete.
enum {
    PrHtmlDocumentReadyState_Loading,
    PrHtmlDocumentReadyState_Interactive,
    PrHtmlDocumentReadyState_Complete,
};
typedef uint8_t PrHtmlDocumentReadyState;

// Returns the document's readiness (html/#dom-document-readystate).
PrHtmlDocumentReadyState prHtmlDocumentReadyState(const PrDomDocument* document);

// The collections of a document's elements that HTML names (html/#dom-document-images and the members after it).
enum {
    PrHtmlDocumentCollection_Images,    // img elements
    PrHtmlDocumentCollection_Embeds,    // embed elements, which plugins also returns
    PrHtmlDocumentCollection_Links,     // a and area elements with an href attribute
    PrHtmlDocumentCollection_Forms,     // form elements
    PrHtmlDocumentCollection_Scripts,   // script elements
    PrHtmlDocumentCollection_Anchors,   // a elements with a name attribute
};
typedef uint8_t PrHtmlDocumentCollection;

// Creates a live collection of the document's elements of `kind`, in tree order. The caller destroys it with
// prDomHtmlCollectionDestroy.
PrDomHtmlCollection* prHtmlDocumentCollection(PrDomDocument* document, PrHtmlDocumentCollection kind);

// Returns true if the document is its window's document and has the system focus (html/#dom-document-hasfocus). The
// top-level browsing context is taken to have the system focus. A nested browsing context has it if its parent has it
// and the iframe that contains it is focused in the parent's document.
bool prHtmlDocumentHasFocus(PrDomDocument* document);

// The visibility states of a document (html/#visibility-state).
enum {
    PrHtmlVisibility_Hidden,
    PrHtmlVisibility_Visible,
};
typedef uint8_t PrHtmlVisibility;

// Returns the document's visibility state (html/#dom-document-visibilitystate): its page's, as the host sets it
// (prHtmlPageSetVisibility), or hidden for a document that is not its window's document.
PrHtmlVisibility prHtmlDocumentVisibilityState(const PrDomDocument* document);

// Returns the focused element as `root` sees it (html/#dom-documentorshadowroot-activeelement). `root` is a document or
// a shadow root.
PrDomElement* PR_NULLABLE prHtmlActiveElement(PrDomNode* root);

// Sets the element that the user designates with a pointing device, or null for none. The element, its flat-tree
// ancestors, and the labeled control of any label among them match :hover (html/#selector-hover). The element must be
// connected in `document`. An element removed from the document is no longer designated.
void prHtmlDocumentSetHover(PrDomDocument* document, PrDomElement* PR_NULLABLE element);

// Sets the element being activated, or null for none. The element, its flat-tree ancestors, and the labeled control of
// any label among them match :active (html/#selector-active). The same rules as for prHtmlDocumentSetHover apply to
// `element`.
void prHtmlDocumentSetActive(PrDomDocument* document, PrDomElement* PR_NULLABLE element);

// ---------------------------------------------------------------------------------------------------------------------
// HTMLElement : Element (html)

// An HTMLElement as each interface it inherits from.
PR_HANDLE_UPCAST(HtmlElement, DomElement, Element)
PR_HANDLE_UPCAST(HtmlElement, DomNode, Node)
PR_HANDLE_UPCAST(HtmlElement, DomEventTarget, EventTarget)

// The states of the dir attribute that a script sees (html/#dom-dir). None is the empty string.
enum {
    PrHtmlDir_None,
    PrHtmlDir_Ltr,
    PrHtmlDir_Rtl,
    PrHtmlDir_Auto,
};
typedef uint8_t PrHtmlDir;

// The states of the hidden attribute (html/#attr-hidden).
enum {
    PrHtmlHidden_NotHidden,
    PrHtmlHidden_Hidden,
    PrHtmlHidden_UntilFound,
};
typedef uint8_t PrHtmlHidden;

// Returns `object` as an HTMLElement, or null if it is not one.
PrHtmlElement* PR_NULLABLE prHtmlElementQuery(PrDomEventTarget* PR_NULLABLE object);

// Returns the state of the dir attribute, or None if the attribute names no state (html/#dom-dir). prHtmlElementSetDir
// sets the attribute to `value`.
PrHtmlDir prHtmlElementDir(const PrHtmlElement* element);
void prHtmlElementSetDir(PrHtmlElement* element, PrStringView value);

// Returns the state of the hidden attribute (html/#dom-hidden).
PrHtmlHidden prHtmlElementHidden(const PrHtmlElement* element);

// Sets the hidden attribute to `value`, or removes it for NotHidden (html/#dom-hidden).
void prHtmlElementSetHidden(PrHtmlElement* element, PrHtmlHidden value);

// Returns the text of the element as it is rendered, or its descendants' text if it is not being rendered
// (html/#dom-innertext). This brings the layout up to date.
PrRawString prHtmlElementInnerText(const PrHtmlElement* element);

// Replaces the element's children with `value`: a text node for each run of text, and a br element for each line break
// between them.
void prHtmlElementSetInnerText(PrHtmlElement* element, PrStringView value);

// Replaces the element with what prHtmlElementSetInnerText would make its children, merging adjacent text
// (html/#dom-outertext). Returns NotAllowed if the element has no parent.
PrStatus prHtmlElementSetOuterText(PrHtmlElement* element, PrStringView value);

// Fires a click at the element, as a script's call does (html/#dom-click). Does nothing for a disabled form control, or
// while a click that this call fired at the same element is being dispatched.
void prHtmlElementClick(PrHtmlElement* element);

// The states of the contenteditable attribute (html/#attr-contenteditable).
enum {
    PrHtmlContentEditable_Inherit,
    PrHtmlContentEditable_True,
    PrHtmlContentEditable_False,
    PrHtmlContentEditable_PlaintextOnly,
};
typedef uint8_t PrHtmlContentEditable;

// Returns the keyword of a state, which lives as long as the process (html/#dom-contenteditable).
PrStringView prHtmlContentEditableKeyword(PrHtmlContentEditable state);

// Writes the state that `keyword` names, ASCII case-insensitively, to `out`. Returns false if it names none.
bool prHtmlContentEditableFromKeyword(PrStringView keyword, PrHtmlContentEditable* out);

// Returns the state of the contenteditable attribute, and sets the attribute to the state's keyword, or removes it for
// Inherit.
PrHtmlContentEditable prHtmlElementContentEditable(const PrHtmlElement* element);
void prHtmlElementSetContentEditable(PrHtmlElement* element, PrHtmlContentEditable value);

// Returns true if the element is an editing host or is inside one (html/#dom-iscontenteditable).
bool prHtmlElementIsContentEditable(const PrHtmlElement* element);

// Returns whether the element is draggable, and sets the draggable attribute (html/#dom-draggable). Without a true or
// false attribute, an img element and a hyperlink are draggable.
bool prHtmlElementDraggable(const PrHtmlElement* element);
void prHtmlElementSetDraggable(PrHtmlElement* element, bool value);

// Creates the token list of the rel attribute, with the keywords that the element's interface supports
// (html/#dom-a-rellist). The caller destroys the list.
PrDomTokenList* prHtmlElementRelList(PrHtmlElement* element);

// Creates the token list of the blocking attribute of a link, script or style element (html/#blocking-attribute), whose
// supported token is render. The caller destroys the list.
PrDomTokenList* prHtmlElementBlocking(PrHtmlElement* element);

// Returns the element that the element's offsets are measured from (cssom-view-1/#dom-htmlelement-offsetparent). This
// is its nearest positioned ancestor, or the body. Returns null if the element generates no box, is the root or the
// body, or is fixed.
PrDomElement* PR_NULLABLE prHtmlElementOffsetParent(PrHtmlElement* element);

// Returns the element's border box as its document's render laid it out, before any transform or scroll. The top and
// left are measured from the offset parent's padding box (cssom-view-1/#dom-htmlelement-offsettop). The width and
// height are the extent of the bounds of the element's boxes. Each returns zero if the element generates no box.
int32_t prHtmlElementOffsetTop(PrHtmlElement* element);
int32_t prHtmlElementOffsetLeft(PrHtmlElement* element);
int32_t prHtmlElementOffsetWidth(PrHtmlElement* element);
int32_t prHtmlElementOffsetHeight(PrHtmlElement* element);

// Returns the value of a URL-reflecting attribute (html/#reflecting-content-attributes-in-idl-attributes), which is the
// content attribute `name` parsed against the document base URL. If the attribute does not parse, returns the
// attribute's value. If there is no attribute, returns the empty string.
PrRawString prHtmlElementReflectedUrl(const PrHtmlElement* element, PrStringView name);

// The kinds of integer IDL attribute that reflect a content attribute
// (html/#reflecting-content-attributes-in-idl-attributes).
enum {
    PrHtmlReflectedInteger_Unsigned,        // unsigned long
    PrHtmlReflectedInteger_Positive,        // unsigned long limited to only positive numbers
    PrHtmlReflectedInteger_NonNegative,     // long limited to only non-negative numbers
    PrHtmlReflectedInteger_Long,            // long
};
typedef uint8_t PrHtmlReflectedInteger;

// Returns the value of an integer IDL attribute of `kind` that reflects the content attribute `name`: the attribute
// parsed as an integer, or `fallback` if there is no attribute, it does not parse, or its integer is outside the kind's
// range. Every kind's range ends at 2147483647, and only a Long's starts below zero.
int64_t prHtmlElementReflectedInteger(const PrHtmlElement* element, PrStringView name, PrHtmlReflectedInteger kind,
    int64_t fallback);

// Sets the content attribute that prHtmlElementReflectedInteger reads to `value`, or to `fallback` for a value outside
// the kind's range. Returns OutOfRange, and sets nothing, for a negative value of a NonNegative attribute or zero for a
// Positive one.
PrStatus prHtmlElementSetReflectedInteger(PrHtmlElement* element, PrStringView name, PrHtmlReflectedInteger kind,
    int64_t value, int64_t fallback);

// ---------------------------------------------------------------------------------------------------------------------
// DOMStringMap (html)
//
// An element's custom data attributes (html/#custom-data-attribute), by the names that script uses for them
// (html/#domstringmap). Such a name is the attribute's name without its data- prefix, with each hyphen before an ASCII
// lowercase letter removed and the letter uppercased.

// Writes up to `capacity` names of the element's custom data attributes to `items`, in the order of its attributes
// (html/#concept-domstringmap-pairs). Returns the total number of names.
uint32_t prHtmlDatasetNames(const PrDomElement* element, PrRawString* PR_NULLABLE items, uint32_t capacity);

// Returns the value of the attribute that `name` refers to, or the null view if the element has no such attribute.
PrStringView prHtmlDatasetGet(const PrDomElement* element, PrStringView name);

// Sets the attribute that `name` refers to. Returns Syntax if a hyphen comes before an ASCII lowercase letter in
// `name`, and InvalidData if the attribute's name is not a valid attribute local name.
PrStatus prHtmlDatasetSet(PrDomElement* element, PrStringView name, PrStringView value);

// Removes the attribute that `name` refers to, if the element has it.
void prHtmlDatasetDelete(PrDomElement* element, PrStringView name);

// ---------------------------------------------------------------------------------------------------------------------
// HTMLDialogElement : HTMLElement (html)

// An HTMLDialogElement as each interface it inherits from.
PR_HANDLE_UPCAST(HtmlDialogElement, HtmlElement, HtmlElement)
PR_HANDLE_UPCAST(HtmlDialogElement, DomElement, Element)
PR_HANDLE_UPCAST(HtmlDialogElement, DomNode, Node)
PR_HANDLE_UPCAST(HtmlDialogElement, DomEventTarget, EventTarget)

// Returns `object` as an HTMLDialogElement, or null if it is not one.
PrHtmlDialogElement* PR_NULLABLE prHtmlDialogElementQuery(PrDomEventTarget* PR_NULLABLE object);

// Returns true if the open attribute is present (html/#dom-dialog-open). prHtmlDialogElementSetOpen adds or removes it.
bool prHtmlDialogElementOpen(const PrHtmlDialogElement* element);
void prHtmlDialogElementSetOpen(PrHtmlDialogElement* element, bool value);

// Returns the dialog's return value, which is the empty string until something sets it (html/#dom-dialog-returnvalue).
PrStringView prHtmlDialogElementReturnValue(const PrHtmlDialogElement* element);
void prHtmlDialogElementSetReturnValue(PrHtmlDialogElement* element, PrStringView value);

// Opens the dialog as a non-modal dialog (html/#dom-dialog-show). Returns InvalidState if the dialog is open and modal.
PrStatus prHtmlDialogElementShow(PrHtmlDialogElement* element);

// Opens the dialog as a modal dialog (html/#dom-dialog-showmodal). Returns InvalidState if the dialog is open and not
// modal, or is not connected.
PrStatus prHtmlDialogElementShowModal(PrHtmlDialogElement* element);

// Closes an open dialog, and fires close in a separate task (html/#close-the-dialog). Sets the return value to `result`
// unless `result` is the null view.
void prHtmlDialogElementClose(PrHtmlDialogElement* element, PrStringView result);

// Fires cancel at an open dialog, and closes it with `result` if no listener canceled the event
// (html/#dom-dialog-requestclose).
void prHtmlDialogElementRequestClose(PrHtmlDialogElement* element, PrStringView result);

// ---------------------------------------------------------------------------------------------------------------------
// Navigable containers (html/#navigable-container)
//
// An iframe, object or embed element can show the document of a browsing context, which the browsing context of the
// element's document owns. These functions return null for any other element.

// Returns the window of the browsing context that the element shows (html/#content-window), or null if it shows none.
PrHtmlWindow* PR_NULLABLE prHtmlElementContentWindow(PrHtmlElement* element);

// Returns the document of that window (html/#concept-bcc-content-document). Returns null if there is no window. It also
// returns null if the document and the element's document are not same origin-domain.
PrDomDocument* PR_NULLABLE prHtmlElementContentDocument(PrHtmlElement* element);

// Returns the content document if it was loaded as an SVG image, with the MIME type image/svg+xml
// (html/#dom-media-getsvgdocument). Returns null otherwise.
PrDomDocument* PR_NULLABLE prHtmlElementSvgDocument(PrHtmlElement* element);

// ---------------------------------------------------------------------------------------------------------------------
// HTMLIFrameElement : HTMLElement (html)

// An HTMLIFrameElement as each interface it inherits from.
PR_HANDLE_UPCAST(HtmlIFrameElement, HtmlElement, HtmlElement)
PR_HANDLE_UPCAST(HtmlIFrameElement, DomElement, Element)
PR_HANDLE_UPCAST(HtmlIFrameElement, DomNode, Node)
PR_HANDLE_UPCAST(HtmlIFrameElement, DomEventTarget, EventTarget)

// Returns `object` as an HTMLIFrameElement, or null if it is not one.
PrHtmlIFrameElement* PR_NULLABLE prHtmlIFrameElementQuery(PrDomEventTarget* PR_NULLABLE object);

// Creates the token list of the sandbox attribute, whose supported tokens are its keywords (html/#dom-iframe-sandbox).
// The caller destroys the list.
PrDomTokenList* prHtmlIFrameElementSandbox(PrHtmlIFrameElement* element);

// ---------------------------------------------------------------------------------------------------------------------
// HTMLImageElement : HTMLElement (html)
//
// An image loads when its source changes, and fires a load or error event in a separate task.

// A promise that a method of an element returns, such as play() (html/#dom-media-play) or decode()
// (html/#dom-img-decode). The element settles the promise once. It resolves the promise if `rejection` is the null
// view. Otherwise it rejects the promise with the DOMException that `rejection` names. The element releases the promise
// after it settles it. If the element is destroyed first, it releases the promise without settling it.
typedef struct PrHtmlPromise {
    void* PR_NULLABLE context;
    void (*PR_NONNULL settle)(void* PR_NULLABLE context, PrStringView rejection);
    void (*PR_NONNULL release)(void* PR_NULLABLE context);
} PrHtmlPromise;

// An HTMLImageElement as each interface it inherits from.
PR_HANDLE_UPCAST(HtmlImageElement, HtmlElement, HtmlElement)
PR_HANDLE_UPCAST(HtmlImageElement, DomElement, Element)
PR_HANDLE_UPCAST(HtmlImageElement, DomNode, Node)
PR_HANDLE_UPCAST(HtmlImageElement, DomEventTarget, EventTarget)

// Returns `object` as an HTMLImageElement, or null if it is not one.
PrHtmlImageElement* PR_NULLABLE prHtmlImageElementQuery(PrDomEventTarget* PR_NULLABLE object);

// Returns the state of the current request (html/#current-request).
PrDomImageState prHtmlImageElementState(const PrHtmlImageElement* element);

// Returns true if the image has no source, or if its current request is completely available or broken
// (html/#dom-img-complete).
bool prHtmlImageElementComplete(const PrHtmlImageElement* element);

// Returns the URL of the current request, or the empty string if there is none (html/#dom-img-currentsrc).
PrStringView prHtmlImageElementCurrentSrc(const PrHtmlImageElement* element);

// Returns the natural size (html/#dom-img-naturalwidth), or zero if the image is not available or has no natural size.
uint32_t prHtmlImageElementNaturalWidth(const PrHtmlImageElement* element);
uint32_t prHtmlImageElementNaturalHeight(const PrHtmlImageElement* element);

// Returns the rendered size if the image is rendered, and otherwise its natural size (html/#dom-img-width).
uint32_t prHtmlImageElementWidth(const PrHtmlImageElement* element);
uint32_t prHtmlImageElementHeight(const PrHtmlImageElement* element);

// Sets the width or height content attribute, as a reflected non-negative integer.
void prHtmlImageElementSetWidth(PrHtmlImageElement* element, uint32_t value);
void prHtmlImageElementSetHeight(PrHtmlImageElement* element, uint32_t value);

// Decodes the image (html/#dom-img-decode). Resolves `promise` once the current request is completely available and its
// image has decoded. Rejects `promise` with an EncodingError if the request is broken or changes. If the decode fails
// after the image's dimensions were read, the image becomes broken and fires an error event (PrHtmlHost::textures).
void prHtmlImageElementDecode(PrHtmlImageElement* element, const PrHtmlPromise* promise);

// ---------------------------------------------------------------------------------------------------------------------
// HTMLOrSVGImageElement (html/#htmlorsvgimageelement)
//
// An img element or an SVG image element, whose image the browsing context of its document loads.

// Returns true if `element` is an img element or an SVG image element.
bool prHtmlOrSvgImageElementIs(const PrDomElement* element);

// Returns the state of the element's current request (html/#current-request).
PrDomImageState prHtmlOrSvgImageElementState(const PrDomElement* element);

// Writes the image of the current request, as its orientation displays it, as a source that a canvas context draws
// (html/#canvasimagesource), with one reference to the image for the caller. The source is not origin-clean if the
// image is CORS-cross-origin. Returns false, and writes no image, if the request has no decoded image, as for an image
// that is not completely available.
bool prHtmlOrSvgImageElementImageSource(PrDomElement* element, PrCanvasImageSource* out);

// ---------------------------------------------------------------------------------------------------------------------
// HTMLCanvasElement : HTMLElement (html)
//
// A canvas element shows the bitmap of its rendering context (pr/canvas.h), as the context has drawn it at each
// rendering update. Its context renders with its window's canvas renderer (PrHtmlHost::canvas), and draws nothing in a
// document without a window.

// An HTMLCanvasElement as each interface it inherits from.
PR_HANDLE_UPCAST(HtmlCanvasElement, HtmlElement, HtmlElement)
PR_HANDLE_UPCAST(HtmlCanvasElement, DomElement, Element)
PR_HANDLE_UPCAST(HtmlCanvasElement, DomNode, Node)
PR_HANDLE_UPCAST(HtmlCanvasElement, DomEventTarget, EventTarget)

// Returns `object` as an HTMLCanvasElement, or null if it is not one.
PrHtmlCanvasElement* PR_NULLABLE prHtmlCanvasElementQuery(PrDomEventTarget* PR_NULLABLE object);

// Get and set the width and height content attributes, which reflect with the defaults 300 and 150
// (html/#dom-canvas-width). Setting either resizes the bitmap of a 2D context and resets the context. Setting returns
// InvalidState, and leaves the attribute, for a placeholder canvas.
uint32_t prHtmlCanvasElementWidth(const PrHtmlCanvasElement* element);
uint32_t prHtmlCanvasElementHeight(const PrHtmlCanvasElement* element);
PrStatus prHtmlCanvasElementSetWidth(PrHtmlCanvasElement* element, uint32_t value);
PrStatus prHtmlCanvasElementSetHeight(PrHtmlCanvasElement* element, uint32_t value);

// The kind of rendering context that a canvas has (html/#concept-canvas-context-mode): none, a 2D context, or none
// because an OffscreenCanvas draws for it.
enum {
    PrHtmlCanvasContextMode_None,
    PrHtmlCanvasContextMode_2d,
    PrHtmlCanvasContextMode_Placeholder,
};
typedef uint8_t PrHtmlCanvasContextMode;

// Returns the kind of rendering context that the canvas has.
PrHtmlCanvasContextMode prHtmlCanvasElementContextMode(const PrHtmlCanvasElement* element);

// Writes the canvas's 2D rendering context, which the canvas owns, creating it with `settings` if the canvas has no
// context (html/#dom-canvas-getcontext). Null `settings` means the defaults. Writes null for a canvas with a context of
// another kind, and returns InvalidState, writing null, for a placeholder canvas.
PrStatus prHtmlCanvasElementGetContext2D(PrHtmlCanvasElement* element, const PrCanvasSettings* PR_NULLABLE settings,
    PrCanvas* PR_NULLABLE* PR_NONNULL out);

// Writes a data: URL of the bitmap serialized as an image of the MIME type `type`, or as PNG if the window's codec does
// not encode that type (html/#dom-canvas-todataurl). A bitmap without pixels is "data:,". Returns NotAllowed, and
// writes the null string, if the bitmap is not origin-clean.
PrStatus prHtmlCanvasElementToDataUrl(PrHtmlCanvasElement* element, PrStringView type, PrRawString* out);

// Writes the bitmap as a source that a context draws (html/#canvasimagesource), with one reference to its image for the
// caller. A canvas without a context has a transparent bitmap of its size. Returns false, and writes no image, for a
// bitmap without pixels.
bool prHtmlCanvasElementImageSource(PrHtmlCanvasElement* element, PrCanvasImageSource* out);

// What checking the usability of an image argument (html/#check-the-usability-of-the-image-argument) finds: a source
// that draws, one that draws nothing, so that the call does nothing, one that is broken, for which the call throws an
// InvalidStateError, or a target that is no CanvasImageSource (html/#canvasimagesource), for which it throws a
// TypeError.
enum {
    PrHtmlImageUsability_Good,
    PrHtmlImageUsability_Bad,
    PrHtmlImageUsability_Broken,
    PrHtmlImageUsability_NotSource,
};
typedef uint8_t PrHtmlImageUsability;

// Returns true if `target` is a CanvasImageSource (html/#canvasimagesource), as the conversion of a canvas context's
// image argument checks before the call's other arguments convert, which may change its usability.
bool prHtmlIsCanvasImageSource(PrDomEventTarget* PR_NULLABLE target);

// Checks `target` as an image argument of a canvas context's call, and for a good one, writes its source with one
// reference to its image for the caller. A video element draws nothing yet.
PrHtmlImageUsability prHtmlCanvasImageSourceCheck(PrDomEventTarget* PR_NULLABLE target, PrCanvasImageSource* out);

// ---------------------------------------------------------------------------------------------------------------------
// HTMLAnchorElement and HTMLAreaElement : HTMLElement, with HTMLHyperlinkElementUtils (html)

// An HTMLAnchorElement or an HTMLAreaElement as each interface it inherits from.
PR_HANDLE_UPCAST(HtmlAnchorElement, HtmlElement, HtmlElement)
PR_HANDLE_UPCAST(HtmlAnchorElement, DomElement, Element)
PR_HANDLE_UPCAST(HtmlAnchorElement, DomNode, Node)
PR_HANDLE_UPCAST(HtmlAnchorElement, DomEventTarget, EventTarget)
PR_HANDLE_UPCAST(HtmlAreaElement, HtmlElement, HtmlElement)
PR_HANDLE_UPCAST(HtmlAreaElement, DomElement, Element)
PR_HANDLE_UPCAST(HtmlAreaElement, DomNode, Node)
PR_HANDLE_UPCAST(HtmlAreaElement, DomEventTarget, EventTarget)

// Returns `object` as an HTMLAnchorElement or an HTMLAreaElement, or null if it is not one.
PrHtmlAnchorElement* PR_NULLABLE prHtmlAnchorElementQuery(PrDomEventTarget* PR_NULLABLE object);
PrHtmlAreaElement* PR_NULLABLE prHtmlAreaElementQuery(PrDomEventTarget* PR_NULLABLE object);

// Returns true if the element is a hyperlink, whose URL the functions below read and write: an HTML a or area element,
// or a MathML or SVG a element.
bool prHtmlElementIsHyperlink(const PrDomElement* element);

// Returns a component of the URL of a hyperlink, which is an HTML a or area element
// (html/#api-for-a-and-area-elements), or a MathML or SVG a element, which have the same members
// (mathml-core/#the-a-element, SVG2/linking.html#InterfaceSVGAElement). The URL is the element's href attribute, or an
// SVG a element's xlink:href if it has no href, parsed against the document base URL. If the attribute does not parse,
// `PrUrlComponent_Href` is the attribute's value, or the empty string if there is no attribute,
// `PrUrlComponent_Protocol` is ":", and every other component is the empty string.
PrRawString prHtmlHyperlinkComponent(const PrDomElement* element, PrUrlComponent component);

// Sets a component of the URL of a hyperlink. `PrUrlComponent_Href` sets the href attribute. Any other component
// changes the URL as the URL interface's setter does, and then sets the href attribute to the URL. Does nothing if the
// href attribute does not parse. Returns ReadOnly for `PrUrlComponent_Origin`.
PrStatus prHtmlHyperlinkSetComponent(PrDomElement* element, PrUrlComponent component, PrStringView value);

// ---------------------------------------------------------------------------------------------------------------------
// HTMLBaseElement : HTMLElement (html)

// An HTMLBaseElement as each interface it inherits from.
PR_HANDLE_UPCAST(HtmlBaseElement, HtmlElement, HtmlElement)
PR_HANDLE_UPCAST(HtmlBaseElement, DomElement, Element)
PR_HANDLE_UPCAST(HtmlBaseElement, DomNode, Node)
PR_HANDLE_UPCAST(HtmlBaseElement, DomEventTarget, EventTarget)

// Returns `object` as an HTMLBaseElement, or null if it is not one.
PrHtmlBaseElement* PR_NULLABLE prHtmlBaseElementQuery(PrDomEventTarget* PR_NULLABLE object);

// Returns the href attribute parsed against the document's URL, or the attribute's value if it does not parse
// (html/#dom-base-href). A missing attribute is the empty string.
PrRawString prHtmlBaseElementHref(const PrHtmlBaseElement* element);

// ---------------------------------------------------------------------------------------------------------------------
// HTMLLinkElement : HTMLElement (html)

// An HTMLLinkElement as each interface it inherits from.
PR_HANDLE_UPCAST(HtmlLinkElement, HtmlElement, HtmlElement)
PR_HANDLE_UPCAST(HtmlLinkElement, DomElement, Element)
PR_HANDLE_UPCAST(HtmlLinkElement, DomNode, Node)
PR_HANDLE_UPCAST(HtmlLinkElement, DomEventTarget, EventTarget)

// Returns `object` as an HTMLLinkElement, or null if it is not one.
PrHtmlLinkElement* PR_NULLABLE prHtmlLinkElementQuery(PrDomEventTarget* PR_NULLABLE object);

// Returns the style sheet that the link loaded, or null if it has none.
PrCssStyleSheet* PR_NULLABLE prHtmlLinkElementSheet(PrHtmlLinkElement* element);

// ---------------------------------------------------------------------------------------------------------------------
// HTMLMetaElement : HTMLElement (html)

// An HTMLMetaElement as each interface it inherits from.
PR_HANDLE_UPCAST(HtmlMetaElement, HtmlElement, HtmlElement)
PR_HANDLE_UPCAST(HtmlMetaElement, DomElement, Element)
PR_HANDLE_UPCAST(HtmlMetaElement, DomNode, Node)
PR_HANDLE_UPCAST(HtmlMetaElement, DomEventTarget, EventTarget)

// Returns `object` as an HTMLMetaElement, or null if it is not one.
PrHtmlMetaElement* PR_NULLABLE prHtmlMetaElementQuery(PrDomEventTarget* PR_NULLABLE object);

// ---------------------------------------------------------------------------------------------------------------------
// HTMLPictureElement : HTMLElement (html)

// An HTMLPictureElement as each interface it inherits from.
PR_HANDLE_UPCAST(HtmlPictureElement, HtmlElement, HtmlElement)
PR_HANDLE_UPCAST(HtmlPictureElement, DomElement, Element)
PR_HANDLE_UPCAST(HtmlPictureElement, DomNode, Node)
PR_HANDLE_UPCAST(HtmlPictureElement, DomEventTarget, EventTarget)

// Returns `object` as an HTMLPictureElement, or null if it is not one.
PrHtmlPictureElement* PR_NULLABLE prHtmlPictureElementQuery(PrDomEventTarget* PR_NULLABLE object);

// ---------------------------------------------------------------------------------------------------------------------
// HTMLSourceElement : HTMLElement (html)

// An HTMLSourceElement as each interface it inherits from.
PR_HANDLE_UPCAST(HtmlSourceElement, HtmlElement, HtmlElement)
PR_HANDLE_UPCAST(HtmlSourceElement, DomElement, Element)
PR_HANDLE_UPCAST(HtmlSourceElement, DomNode, Node)
PR_HANDLE_UPCAST(HtmlSourceElement, DomEventTarget, EventTarget)

// Returns `object` as an HTMLSourceElement, or null if it is not one.
PrHtmlSourceElement* PR_NULLABLE prHtmlSourceElementQuery(PrDomEventTarget* PR_NULLABLE object);

// ---------------------------------------------------------------------------------------------------------------------
// HTMLMediaElement : HTMLElement (html)
//
// The interface of the video and audio elements (html/#htmlvideoelement, html/#htmlaudioelement). The engine plays a
// media resource as a timeline, which the host's media codec reads (PrHtmlHost::media). A resource is supported if the
// codec reads it. Its media data is available as soon as it is fetched. A video element shows the frame at its playback
// position, where the codec decodes frames, or else its poster frame. The host's mixer plays its audio
// (PrHtmlHost::mixer), and its timeline follows that audio while it plays. A media element plays only if its document
// is its window's document.

// An HTMLMediaElement as each interface it inherits from.
PR_HANDLE_UPCAST(HtmlMediaElement, HtmlElement, HtmlElement)
PR_HANDLE_UPCAST(HtmlMediaElement, DomElement, Element)
PR_HANDLE_UPCAST(HtmlMediaElement, DomNode, Node)
PR_HANDLE_UPCAST(HtmlMediaElement, DomEventTarget, EventTarget)

// Returns `object` as an HTMLMediaElement, or null if it is not one.
PrHtmlMediaElement* PR_NULLABLE prHtmlMediaElementQuery(PrDomEventTarget* PR_NULLABLE object);

// Returns true if the media element is a video element, and false if it is an audio element.
bool prHtmlMediaElementIsVideo(const PrHtmlMediaElement* element);

// Creates an audio element in `document` that preloads automatically, whose source is `src` unless it is the null view,
// with one reference for the caller (html/#dom-audio).
PrHtmlMediaElement* prHtmlMediaElementCreateAudio(PrDomDocument* document, PrStringView src);

// The network states of a media element (html/#dom-media-networkstate).
enum {
    PrHtmlMediaNetworkState_Empty,
    PrHtmlMediaNetworkState_Idle,
    PrHtmlMediaNetworkState_Loading,
    PrHtmlMediaNetworkState_NoSource,
};
typedef uint8_t PrHtmlMediaNetworkState;

// The ready states of a media element (html/#dom-media-readystate).
enum {
    PrHtmlMediaReadyState_HaveNothing,
    PrHtmlMediaReadyState_HaveMetadata,
    PrHtmlMediaReadyState_HaveCurrentData,
    PrHtmlMediaReadyState_HaveFutureData,
    PrHtmlMediaReadyState_HaveEnoughData,
};
typedef uint8_t PrHtmlMediaReadyState;

// The error codes of a media element (html/#dom-mediaerror-code), and None for no error.
enum {
    PrHtmlMediaError_None,
    PrHtmlMediaError_Aborted,
    PrHtmlMediaError_Network,
    PrHtmlMediaError_Decode,
    PrHtmlMediaError_SrcNotSupported,
};
typedef uint8_t PrHtmlMediaError;

// How likely a media element is to play a type (html/#canplaytyperesult).
enum {
    PrHtmlCanPlay_No,
    PrHtmlCanPlay_Maybe,
    PrHtmlCanPlay_Probably,
};
typedef uint8_t PrHtmlCanPlay;

// The time ranges of a media element (html/#timeranges).
enum {
    PrHtmlMediaRanges_Buffered,
    PrHtmlMediaRanges_Played,
    PrHtmlMediaRanges_Seekable,
};
typedef uint8_t PrHtmlMediaRanges;

// Returns the code of the element's error, or None if there is no error (html/#dom-media-error).
PrHtmlMediaError prHtmlMediaElementError(const PrHtmlMediaElement* element);

// Returns the message of the element's error, or the empty string (html/#dom-mediaerror-message).
PrStringView prHtmlMediaElementErrorMessage(const PrHtmlMediaElement* element);

// Returns the URL of the current media resource, or the empty string if there is none (html/#dom-media-currentsrc).
PrStringView prHtmlMediaElementCurrentSrc(const PrHtmlMediaElement* element);

// Returns the element's network state and ready state.
PrHtmlMediaNetworkState prHtmlMediaElementNetworkState(const PrHtmlMediaElement* element);
PrHtmlMediaReadyState prHtmlMediaElementReadyState(const PrHtmlMediaElement* element);

// Resets the element and selects a media resource again (html/#dom-media-load).
void prHtmlMediaElementLoad(PrHtmlMediaElement* element);

// Returns how likely the element is to play a resource of the MIME type `type`, as its window's media codec answers
// (html/#dom-navigator-canplaytype).
PrHtmlCanPlay prHtmlMediaElementCanPlayType(const PrHtmlMediaElement* element, PrStringView type);

// Returns true if the element is seeking.
bool prHtmlMediaElementSeeking(const PrHtmlMediaElement* element);

// Returns the playback position in seconds (html/#dom-media-currenttime). prHtmlMediaElementSetCurrentTime and
// prHtmlMediaElementFastSeek seek to `seconds`.
double prHtmlMediaElementCurrentTime(PrHtmlMediaElement* element);
void prHtmlMediaElementSetCurrentTime(PrHtmlMediaElement* element, double seconds);
void prHtmlMediaElementFastSeek(PrHtmlMediaElement* element, double seconds);

// Returns the length of the media resource in seconds, or NaN if it is not known (html/#dom-media-duration).
double prHtmlMediaElementDuration(const PrHtmlMediaElement* element);

// prHtmlMediaElementPaused returns true if playback is paused, and prHtmlMediaElementEnded returns true if playback has
// ended.
bool prHtmlMediaElementPaused(const PrHtmlMediaElement* element);
bool prHtmlMediaElementEnded(PrHtmlMediaElement* element);

// Returns the rate that playback starts at, which is 1 at first (html/#dom-media-defaultplaybackrate).
double prHtmlMediaElementDefaultPlaybackRate(const PrHtmlMediaElement* element);
void prHtmlMediaElementSetDefaultPlaybackRate(PrHtmlMediaElement* element, double rate);

// Returns the rate that playback runs at, as a multiple of normal speed (html/#dom-media-playbackrate).
double prHtmlMediaElementPlaybackRate(const PrHtmlMediaElement* element);

// Sets the playback rate. Returns NotSupported for a rate that the element cannot play at.
PrStatus prHtmlMediaElementSetPlaybackRate(PrHtmlMediaElement* element, double rate);

// Returns true if playback at another rate keeps the audio's pitch (html/#dom-media-preservespitch).
bool prHtmlMediaElementPreservesPitch(const PrHtmlMediaElement* element);
void prHtmlMediaElementSetPreservesPitch(PrHtmlMediaElement* element, bool preserves);

// Writes up to `capacity` of the ranges of `which` to `starts` and `ends`, in seconds. Returns the total number of
// ranges.
uint32_t prHtmlMediaElementRanges(PrHtmlMediaElement* element, PrHtmlMediaRanges which,
    double* PR_NULLABLE starts, double* PR_NULLABLE ends, uint32_t capacity);

// Starts playback, and takes ownership of `promise` (html/#dom-media-play). A failure that the element reports settles
// the promise immediately. The element reports NotSupported if its source is not supported.
void prHtmlMediaElementPlay(PrHtmlMediaElement* element, const PrHtmlPromise* promise);

// Pauses playback (html/#dom-media-pause).
void prHtmlMediaElementPause(PrHtmlMediaElement* element);

// Returns the volume, from 0 to 1 (html/#dom-media-volume).
double prHtmlMediaElementVolume(const PrHtmlMediaElement* element);

// Sets the volume. Returns OutOfRange for a volume outside [0, 1].
PrStatus prHtmlMediaElementSetVolume(PrHtmlMediaElement* element, double volume);

// Returns true if the audio is muted (html/#dom-media-muted). Muting is independent of the volume.
bool prHtmlMediaElementMuted(const PrHtmlMediaElement* element);
void prHtmlMediaElementSetMuted(PrHtmlMediaElement* element, bool muted);

// Returns the natural size of the video, or zero if it is not known (html/#dom-video-videowidth and
// html/#dom-video-videoheight).
uint32_t prHtmlMediaElementVideoWidth(const PrHtmlMediaElement* element);
uint32_t prHtmlMediaElementVideoHeight(const PrHtmlMediaElement* element);

// The kinds of a media element's tracks.
enum {
    PrHtmlTrackKind_Text,       // html/#text-track
    PrHtmlTrackKind_Audio,      // html/#audiotrack
    PrHtmlTrackKind_Video,      // html/#videotrack
};
typedef uint8_t PrHtmlTrackKind;

// Returns the list of the element's tracks of `kind` (html/#dom-media-texttracks, html/#dom-media-audiotracks,
// html/#dom-media-videotracks). The list is a part of the element: it lives as long as the element, and a reference to
// it is a reference to the element.
PrHtmlTrackList* prHtmlMediaElementTracks(PrHtmlMediaElement* element, PrHtmlTrackKind kind);

// ---------------------------------------------------------------------------------------------------------------------
// TextTrackList, AudioTrackList and VideoTrackList : EventTarget (html)
//
// A media element's tracks of one kind (html/#texttracklist, html/#audiotracklist, html/#videotracklist). The list
// fires addtrack and removetrack as the element's tracks change, and change as a track is enabled, selected or its mode
// changes.

// A track list as the interface it inherits from.
PR_HANDLE_UPCAST(HtmlTrackList, DomEventTarget, EventTarget)

// Returns `object` as a track list, or null if it is not one.
PrHtmlTrackList* PR_NULLABLE prHtmlTrackListQuery(PrDomEventTarget* PR_NULLABLE object);

// Returns the kind of the tracks that the list holds.
PrHtmlTrackKind prHtmlTrackListKind(const PrHtmlTrackList* list);

// Returns the number of tracks in the list.
uint32_t prHtmlTrackListLength(const PrHtmlTrackList* list);

// Returns the index of the selected track of a list of video tracks, or -1 if none is selected
// (html/#dom-videotracklist-selectedindex).
int32_t prHtmlTrackListSelectedIndex(const PrHtmlTrackList* list);

// ---------------------------------------------------------------------------------------------------------------------
// HTMLSlotElement : HTMLElement (html)
//
// A slot (dom/#concept-slot). The slottables of its shadow root are assigned to it by its name or by a script
// (html/#the-slot-element).

// An HTMLSlotElement as each interface it inherits from.
PR_HANDLE_UPCAST(HtmlSlotElement, HtmlElement, HtmlElement)
PR_HANDLE_UPCAST(HtmlSlotElement, DomElement, Element)
PR_HANDLE_UPCAST(HtmlSlotElement, DomNode, Node)
PR_HANDLE_UPCAST(HtmlSlotElement, DomEventTarget, EventTarget)

// Returns `object` as an HTMLSlotElement, or null if it is not one.
PrHtmlSlotElement* PR_NULLABLE prHtmlSlotElementQuery(PrDomEventTarget* PR_NULLABLE object);

// Writes up to `capacity` of the nodes assigned to the slot to `items` (html/#dom-slot-assignednodes). If `flatten` is
// set, each slot among them is replaced by its own assigned nodes, and a slot with none by its fallback content
// (dom/#find-flattened-slotables). Returns the total number of nodes.
uint32_t prHtmlSlotElementAssignedNodes(PrHtmlSlotElement* element, bool flatten, PrDomNode* PR_NONNULL* PR_NULLABLE items,
    uint32_t capacity);

// Sets the nodes that a manually assigning shadow root assigns to the slot (html/#dom-slot-assign). Each node must be
// an element or a text node. A node is removed from any other slot that it was assigned to.
void prHtmlSlotElementAssign(PrHtmlSlotElement* element, PrDomNode* const PR_NONNULL* PR_NULLABLE nodes, uint32_t count);

// ---------------------------------------------------------------------------------------------------------------------
// HTMLScriptElement : HTMLElement (html)

// An HTMLScriptElement as each interface it inherits from.
PR_HANDLE_UPCAST(HtmlScriptElement, HtmlElement, HtmlElement)
PR_HANDLE_UPCAST(HtmlScriptElement, DomElement, Element)
PR_HANDLE_UPCAST(HtmlScriptElement, DomNode, Node)
PR_HANDLE_UPCAST(HtmlScriptElement, DomEventTarget, EventTarget)

// Returns `object` as an HTMLScriptElement, or null if it is not one.
PrHtmlScriptElement* PR_NULLABLE prHtmlScriptElementQuery(PrDomEventTarget* PR_NULLABLE object);

// html/#dom-script-async: true if the element is async because script created it and nothing has said otherwise
// (html/#script-force-async), or because it has an async attribute. Setting it makes the attribute say.
bool prHtmlScriptElementAsync(const PrHtmlScriptElement* element);
void prHtmlScriptElementSetAsync(PrHtmlScriptElement* element, bool value);

// html/#dom-script-text: the element's child text content, which setting replaces with one text node.
PrRawString prHtmlScriptElementText(const PrHtmlScriptElement* element);
void prHtmlScriptElementSetText(PrHtmlScriptElement* element, PrStringView value);

// html/#dom-script-supports: true for the types of script that the engine runs, "classic" and "module".
bool prHtmlScriptElementSupports(PrStringView type);

// ---------------------------------------------------------------------------------------------------------------------
// HTMLStyleElement : HTMLElement (html)

// An HTMLStyleElement as each interface it inherits from.
PR_HANDLE_UPCAST(HtmlStyleElement, HtmlElement, HtmlElement)
PR_HANDLE_UPCAST(HtmlStyleElement, DomElement, Element)
PR_HANDLE_UPCAST(HtmlStyleElement, DomNode, Node)
PR_HANDLE_UPCAST(HtmlStyleElement, DomEventTarget, EventTarget)

// Returns `object` as an HTMLStyleElement, or null if it is not one.
PrHtmlStyleElement* PR_NULLABLE prHtmlStyleElementQuery(PrDomEventTarget* PR_NULLABLE object);

// ---------------------------------------------------------------------------------------------------------------------
// HTMLTemplateElement : HTMLElement (html)

// An HTMLTemplateElement as each interface it inherits from.
PR_HANDLE_UPCAST(HtmlTemplateElement, HtmlElement, HtmlElement)
PR_HANDLE_UPCAST(HtmlTemplateElement, DomElement, Element)
PR_HANDLE_UPCAST(HtmlTemplateElement, DomNode, Node)
PR_HANDLE_UPCAST(HtmlTemplateElement, DomEventTarget, EventTarget)

// Returns `object` as an HTMLTemplateElement, or null if it is not one.
PrHtmlTemplateElement* PR_NULLABLE prHtmlTemplateElementQuery(PrDomEventTarget* PR_NULLABLE object);

// Returns the template contents (html/#template-contents), which the element's document owns.
PrDomDocumentFragment* prHtmlTemplateElementContent(PrHtmlTemplateElement* element);

// Writes the state of the shadowrootmode attribute to `out` (html/#dom-template-shadowrootmode). Returns false if the
// attribute names neither open nor closed.
bool prHtmlTemplateElementShadowRootMode(const PrHtmlTemplateElement* element, PrDomShadowRootMode* out);

// Returns the shadowrootslotassignment attribute, limited to its known values
// (html/#dom-template-shadowrootslotassignment). Returns Named for a missing or invalid attribute.
PrDomSlotAssignmentMode prHtmlTemplateElementShadowRootSlotAssignment(const PrHtmlTemplateElement* element);

// ---------------------------------------------------------------------------------------------------------------------
// ErrorEvent : Event (html)

// An ErrorEvent as the interface it inherits from.
PR_HANDLE_UPCAST(HtmlErrorEvent, DomEvent, Event)

// The members of ErrorEventInit (html/#erroreventinit): the error's message, the URL of the script it occurred in, and
// its line and column there.
typedef struct PrHtmlErrorEventInit {
    PrDomEventInit event;
    PrStringView message;
    PrStringView filename;
    uint32_t lineno;
    uint32_t colno;
} PrHtmlErrorEventInit;

// Returns an init with every member false, empty or zero.
static inline PrHtmlErrorEventInit prHtmlErrorEventInitDefault(void) {
    PrHtmlErrorEventInit value = {.event = prDomEventInitDefault(), .message = PR_SV(""), .filename = PR_SV("")};
    return value;
}

// Returns `object` as an ErrorEvent, or null if it is not one.
PrHtmlErrorEvent* PR_NULLABLE prHtmlErrorEventQuery(PrDomEvent* PR_NULLABLE object);

// Creates an ErrorEvent of `type`. The caller holds the one reference. The event copies the strings of `init`.
PrHtmlErrorEvent* prHtmlErrorEventCreate(PrStringView type, const PrHtmlErrorEventInit* init);

// Returns the members that the event was initialized with (PrHtmlErrorEventInit).
PrStringView prHtmlErrorEventMessage(const PrHtmlErrorEvent* event);
PrStringView prHtmlErrorEventFilename(const PrHtmlErrorEvent* event);
uint32_t prHtmlErrorEventLineno(const PrHtmlErrorEvent* event);
uint32_t prHtmlErrorEventColno(const PrHtmlErrorEvent* event);

// ---------------------------------------------------------------------------------------------------------------------
// MessageEvent : Event (html)
//
// An event carries its data as the bytes that a script serialized the message to (html/#structuredserialize). The data
// of an event without bytes is a value of the caller's language, which the binding holds. The source names a window but
// does not keep it alive.

// A MessageEvent as the interface it inherits from.
PR_HANDLE_UPCAST(HtmlMessageEvent, DomEvent, Event)

// The members of MessageEventInit (html/#messageeventinit), without the data and the ports. `origin` is the origin of
// the sender, `lastEventId` the ID of the last event of a server-sent event stream, and `source` the window that sent
// the message.
typedef struct PrHtmlMessageEventInit {
    PrDomEventInit event;
    PrStringView origin;
    PrStringView lastEventId;
    PrDomEventTarget* PR_NULLABLE source;
} PrHtmlMessageEventInit;

// Returns an init with every member false or empty, and no source.
static inline PrHtmlMessageEventInit prHtmlMessageEventInitDefault(void) {
    PrHtmlMessageEventInit value = {.event = prDomEventInitDefault(), .origin = PR_SV(""), .lastEventId = PR_SV("")};
    return value;
}

// Returns `object` as a MessageEvent, or null if it is not one.
PrHtmlMessageEvent* PR_NULLABLE prHtmlMessageEventQuery(PrDomEvent* PR_NULLABLE object);

// Creates a MessageEvent of `type` that carries no bytes. The caller holds the one reference. The event copies the
// strings of `init`.
PrHtmlMessageEvent* prHtmlMessageEventCreate(PrStringView type, const PrHtmlMessageEventInit* init);

// Returns the bytes that the message was serialized to, or the null view if the event carries none.
PrStringView prHtmlMessageEventSerializedData(const PrHtmlMessageEvent* event);

// Returns the members that the event was initialized with (PrHtmlMessageEventInit).
PrStringView prHtmlMessageEventOrigin(const PrHtmlMessageEvent* event);
PrStringView prHtmlMessageEventLastEventId(const PrHtmlMessageEvent* event);
PrDomEventTarget* PR_NULLABLE prHtmlMessageEventSource(PrHtmlMessageEvent* event);

// ---------------------------------------------------------------------------------------------------------------------
// PageRevealEvent : Event (html)
//
// The event that fires when a navigation reveals a document. Its view transition is always null.

// A PageRevealEvent as the interface it inherits from.
PR_HANDLE_UPCAST(HtmlPageRevealEvent, DomEvent, Event)

// Returns `object` as a PageRevealEvent, or null if it is not one.
PrHtmlPageRevealEvent* PR_NULLABLE prHtmlPageRevealEventQuery(PrDomEvent* PR_NULLABLE object);

// Creates a PageRevealEvent of `type`. The caller holds the one reference.
PrHtmlPageRevealEvent* prHtmlPageRevealEventCreate(PrStringView type, const PrDomEventInit* init);

// ---------------------------------------------------------------------------------------------------------------------
// PromiseRejectionEvent : Event (html)
//
// The caller holds the promise and the reason, which are values of the caller's language.

// A PromiseRejectionEvent as the interface it inherits from.
PR_HANDLE_UPCAST(HtmlPromiseRejectionEvent, DomEvent, Event)

// Returns `object` as a PromiseRejectionEvent, or null if it is not one.
PrHtmlPromiseRejectionEvent* PR_NULLABLE prHtmlPromiseRejectionEventQuery(PrDomEvent* PR_NULLABLE object);

// Creates a PromiseRejectionEvent of `type`. The caller holds the one reference.
PrHtmlPromiseRejectionEvent* prHtmlPromiseRejectionEventCreate(PrStringView type, const PrDomEventInit* init);

// ---------------------------------------------------------------------------------------------------------------------
// TimerHandler (html)

// Called when the timer fires.
typedef void (*PrHtmlTimerHandlerFn)(void* PR_NULLABLE context);

// The function that a timer calls, with its context. A timer keeps a copy of its handler, and calls `retain` and
// `release` on the copy's context if they are given.
struct PrHtmlTimerHandler {
    PrHtmlTimerHandlerFn invoke;
    void* PR_NULLABLE context;
    void (*PR_NULLABLE retain)(void* PR_NULLABLE context);
    void (*PR_NULLABLE release)(void* PR_NULLABLE context);
};

// ---------------------------------------------------------------------------------------------------------------------
// FrameRequestCallback (html)

// Called at a rendering opportunity. `now` is the time of the frame, on the same clock as prHtmlPerformanceNow.
typedef void (*PrHtmlFrameRequestFn)(void* PR_NULLABLE context, double now);

// The function that an animation frame request calls, with its context. A request keeps a copy of its callback, and
// calls `retain` and `release` on the copy's context if they are given.
struct PrHtmlFrameRequestCallback {
    PrHtmlFrameRequestFn invoke;
    void* PR_NULLABLE context;
    void (*PR_NULLABLE retain)(void* PR_NULLABLE context);
    void (*PR_NULLABLE release)(void* PR_NULLABLE context);
};

// ---------------------------------------------------------------------------------------------------------------------
// IdleRequestCallback (requestidlecallback)

// Called in an idle period that ends at `deadline`, on the window's clock, or with `didTimeout` true if the request's
// timeout passed first.
typedef void (*PrHtmlIdleRequestFn)(void* PR_NULLABLE context, PrClockTime deadline, bool didTimeout);

// The function that an idle request calls, with its context. A request keeps a copy of its callback, and calls `retain`
// and `release` on the copy's context if they are given.
struct PrHtmlIdleRequestCallback {
    PrHtmlIdleRequestFn invoke;
    void* PR_NULLABLE context;
    void (*PR_NULLABLE retain)(void* PR_NULLABLE context);
    void (*PR_NULLABLE release)(void* PR_NULLABLE context);
};

// ---------------------------------------------------------------------------------------------------------------------
// PreferenceObject : EventTarget (mediaqueries)
//
// A user preference that a script can override (mediaqueries-5/#auto-pref). A query then sees the overridden value of
// its media feature. The window owns its preference objects.

// The preferences that a script can override, each named for its prefers- media feature.
enum {
    PrHtmlPreference_ColorScheme,
    PrHtmlPreference_Contrast,
    PrHtmlPreference_ReducedMotion,
    PrHtmlPreference_ReducedTransparency,
    PrHtmlPreference_ReducedData,
    PrHtmlPreference_Count,
};
typedef uint8_t PrHtmlPreference;

// The values of the preferences' media features, each named by its keyword, and None for no value.
enum {
    PrHtmlPreferenceValue_None,
    PrHtmlPreferenceValue_Light,
    PrHtmlPreferenceValue_Dark,
    PrHtmlPreferenceValue_NoPreference,
    PrHtmlPreferenceValue_More,
    PrHtmlPreferenceValue_Less,
    PrHtmlPreferenceValue_Custom,
    PrHtmlPreferenceValue_Reduce,
    PrHtmlPreferenceValue_Count,
};
typedef uint8_t PrHtmlPreferenceValue;

// Returns the keyword of `value`, or the empty string for None. The text lives as long as the process.
PrStringView prHtmlPreferenceValueName(PrHtmlPreferenceValue value);

// Returns the value whose keyword is `text`, or None if `text` matches no keyword.
PrHtmlPreferenceValue prHtmlPreferenceValueFromName(PrStringView text);

// A PreferenceObject as the interface it inherits from.
PR_HANDLE_UPCAST(HtmlPreferenceObject, DomEventTarget, EventTarget)

// Returns `object` as a PreferenceObject, or null if it is not one.
PrHtmlPreferenceObject* PR_NULLABLE prHtmlPreferenceObjectQuery(PrDomEventTarget* PR_NULLABLE object);

// Returns the override, or None if there is none.
PrHtmlPreferenceValue prHtmlPreferenceObjectOverride(const PrHtmlPreferenceObject* preference);

// Returns the value that a query sees, which is the override if there is one.
PrHtmlPreferenceValue prHtmlPreferenceObjectValue(const PrHtmlPreferenceObject* preference);

// Writes up to `capacity` of the values that an override may take to `items`. Returns the total number of values.
uint32_t prHtmlPreferenceObjectValidValues(const PrHtmlPreferenceObject* preference,
    PrHtmlPreferenceValue* PR_NULLABLE items, uint32_t capacity);

// Removes any override and fires change (mediaqueries-5/#dom-preferenceobject-clearoverride).
void prHtmlPreferenceObjectClearOverride(PrHtmlPreferenceObject* preference);

// Overrides the preference with `value` and fires change, or clears the override for None
// (mediaqueries-5/#dom-preferenceobject-requestoverride). Returns InvalidData for a value that is not one of the valid
// values, and changes nothing.
PrStatus prHtmlPreferenceObjectRequestOverride(PrHtmlPreferenceObject* preference, PrHtmlPreferenceValue value);

// ---------------------------------------------------------------------------------------------------------------------
// Performance : EventTarget (hr-time)
//
// The clock of a window's scripts, which the window owns. Its times are milliseconds since the window's time origin
// (hr-time-3/#sec-time-origin). A new document resets the origin.

// A Performance as the interface it inherits from.
PR_HANDLE_UPCAST(HtmlPerformance, DomEventTarget, EventTarget)

// Returns `object` as a Performance, or null if it is not one.
PrHtmlPerformance* PR_NULLABLE prHtmlPerformanceQuery(PrDomEventTarget* PR_NULLABLE object);

// Returns the current time, coarsened (hr-time-3/#dfn-coarsen-time) (hr-time-3/#dom-performance-now).
double prHtmlPerformanceNow(const PrHtmlPerformance* performance);

// Returns `time`, a time of the window's clock (PrHtmlHost::clock), as a time of the Performance, coarsened
// (hr-time-3/#dfn-relative-high-resolution-coarse-time), as an event's timeStamp gives the time of its creation.
double prHtmlPerformanceTimeFromClock(const PrHtmlPerformance* performance, PrClockTime time);

// Returns the milliseconds from `origin` to `time`, both of one clock, coarsened as a global that is not cross-origin
// isolated coarsens its times (hr-time-3/#dfn-relative-high-resolution-coarse-time): for a global that is not a window,
// whose time origin is `origin`.
double prHtmlRelativeCoarseTime(PrClockTime origin, PrClockTime time);

// Returns the time origin, in milliseconds since the Unix epoch (hr-time-3/#dom-performance-timeorigin).
double prHtmlPerformanceTimeOrigin(const PrHtmlPerformance* performance);

// ---------------------------------------------------------------------------------------------------------------------
// ScreenOrientation : EventTarget (screen-orientation)
//
// The orientation of a window's screen (screen-orientation/#screenorientation-interface), which the window owns. The
// screen's current orientation is its natural one, so the type follows the screen's extent and the angle is zero. The
// window fires change at the orientation in the rendering update after the type changes
// (screen-orientation/#dfn-screen-orientation-change-steps). A document cannot lock the orientation.

// The orientations of a screen (screen-orientation/#dom-orientationtype).
enum {
    PrHtmlOrientationType_PortraitPrimary,
    PrHtmlOrientationType_PortraitSecondary,
    PrHtmlOrientationType_LandscapePrimary,
    PrHtmlOrientationType_LandscapeSecondary,
};
typedef uint8_t PrHtmlOrientationType;

// Returns the keyword of `type`, as "landscape-primary". The text lives as long as the process.
PrStringView prHtmlOrientationTypeName(PrHtmlOrientationType type);

// A ScreenOrientation as the interface it inherits from.
PR_HANDLE_UPCAST(HtmlScreenOrientation, DomEventTarget, EventTarget)

// Returns `object` as a ScreenOrientation, or null if it is not one.
PrHtmlScreenOrientation* PR_NULLABLE prHtmlScreenOrientationQuery(PrDomEventTarget* PR_NULLABLE object);

// Returns the screen's orientation (screen-orientation/#dom-screenorientation-type): landscape unless the screen is
// taller than it is wide.
PrHtmlOrientationType prHtmlScreenOrientationType(const PrHtmlScreenOrientation* orientation);

// Returns the screen's rotation from its natural orientation in degrees
// (screen-orientation/#dom-screenorientation-angle).
uint16_t prHtmlScreenOrientationAngle(const PrHtmlScreenOrientation* orientation);

// ---------------------------------------------------------------------------------------------------------------------
// Window : EventTarget (html)

// A Window as the interface it inherits from.
PR_HANDLE_UPCAST(HtmlWindow, DomEventTarget, EventTarget)

// Returns `object` as a Window, or null if it is not one.
PrHtmlWindow* PR_NULLABLE prHtmlWindowQuery(PrDomEventTarget* PR_NULLABLE object);

// Returns the window's document.
PrDomDocument* prHtmlWindowDocument(PrHtmlWindow* window);

// Returns the agent whose event loop runs the window.
PrDomAgent* prHtmlWindowAgent(PrHtmlWindow* window);

// Sets the custom element registry of the window's scripts (html/#dom-window-customelements), or null for none. The
// registry defines the custom elements of each document that the window holds. The window refers to the registry from
// then on.
void prHtmlWindowSetCustomElementRegistry(PrHtmlWindow* window, const PrDomCustomElementRegistry* PR_NULLABLE registry);

// Returns the window's object for `preference`.
PrHtmlPreferenceObject* prHtmlWindowPreference(PrHtmlWindow* window, PrHtmlPreference preference);

// Returns the window's Performance (hr-time-3/#the-performance-attribute).
PrHtmlPerformance* prHtmlWindowPerformance(PrHtmlWindow* window);

// Returns the clock that the window runs on (PrHtmlHost::clock), whose times its timers, frames and events carry.
const PrClock* prHtmlWindowClock(const PrHtmlWindow* window);

// The current time that the window's dates read, in milliseconds since 1970: the system time of the window's clock
// (PrHtmlHost::clock).
double prHtmlWindowCurrentTime(const PrHtmlWindow* window);

// Returns the orientation of the window's screen (screen-orientation/#dom-screen-orientation).
PrHtmlScreenOrientation* prHtmlWindowScreenOrientation(PrHtmlWindow* window);

// Returns the window whose document holds the iframe of this window's browsing context, or null for a top-level
// browsing context (html/#dom-parent).
PrHtmlWindow* PR_NULLABLE prHtmlWindowParent(PrHtmlWindow* window);

// Returns true if `targetOrigin` is one that prHtmlWindowPostMessage takes: "*", "/", or a URL, which a caller checks
// before it serializes the message (html/#window-post-message-steps).
bool prHtmlTargetOriginIsValid(PrStringView targetOrigin);

// Queues a message event at the window from `source` (html/#window-post-message-steps). The event's data is
// `serialized`, the bytes that a script serialized the message to, and it carries `ports`, the ports that the message
// transfers (PrHtmlMessagePort), of which the call takes a reference to each. `targetOrigin` is "*" for any origin, "/"
// for the origin of `source`, or a URL whose origin the window's document must have. The event is dropped if the
// document's origin does not match. Returns Syntax if `targetOrigin` is none of those.
PrStatus prHtmlWindowPostMessage(PrHtmlWindow* window, PrHtmlWindow* source, PrStringView serialized,
    PrDomEventTarget* PR_NONNULL const* PR_NULLABLE ports, uint32_t portCount, PrStringView targetOrigin);

// Returns true if the documents of two windows have the same origin (html/#same-origin), or the same origin-domain
// (html/#same-origin-domain), which document.domain changes and which decides what script may reach. Distinct opaque
// origins differ.
bool prHtmlWindowIsSameOrigin(const PrHtmlWindow* a, const PrHtmlWindow* b);
bool prHtmlWindowIsSameOriginDomain(const PrHtmlWindow* a, const PrHtmlWindow* b);

// Returns true if scripting is disabled for the window (html/#concept-environment-noscript), as a frame's is that a
// sandbox without allow-scripts holds: no script of its own runs, not even source text that another window's script
// gives it, as a timer's.
bool prHtmlWindowScriptingDisabled(const PrHtmlWindow* window);

// Returns true if the window's browsing context is gone (html/#dom-window-closed): its page was destroyed, or its
// iframe removed, or the window is no longer the context's, or a script closed the context (prHtmlWindowClose).
bool prHtmlWindowIsClosed(const PrHtmlWindow* window);

// A browsing context (html/#browsing-context): the sequence of windows that a page shows, which scripts hold as a
// single WindowProxy (html/#windowproxy). It is reference counted, and it lives while its page shows it or a reference
// to it remains. It is a separate object from its windows, so a const window gives access to a mutable context.
typedef struct PrHtmlBrowsingContext PrHtmlBrowsingContext;

// Returns the browsing context that `window` belongs to. A window keeps its context after its page navigates away from
// it or closes.
PrHtmlBrowsingContext* prHtmlWindowBrowsingContext(const PrHtmlWindow* window);

// Returns the window that the context's WindowProxy presents (html/#concept-windowproxy-window): the window of its
// active document. Once no page shows the context, this is the last window that it showed, or null once that window has
// been freed.
PrHtmlWindow* PR_NULLABLE prHtmlBrowsingContextWindow(const PrHtmlBrowsingContext* context);

// Takes and releases a reference to the context.
void prHtmlBrowsingContextRetain(PrHtmlBrowsingContext* context);
void prHtmlBrowsingContextRelease(PrHtmlBrowsingContext* PR_NULLABLE context);

// Runs the window open steps (html/#window-open-steps) for `window.open(url, target, features)`, called by a script
// whose entry window is `source`. `target` names the browsing context to navigate, looked up from `window`'s context,
// or asks for a new top-level context, which the host of `window`'s page creates (PrHtmlHost::openWindow). Unless it
// opens without an opener, a new context's opener is `window`'s context, and so is that of an existing context that
// `target` names. `features` is the comma-separated feature list (html/#concept-window-open-features-tokenize). `url`
// is parsed against `source`'s document, which also starts the navigation. An empty `url` opens about:blank. On
// success, writes the window of the chosen context to `out`, or null if there is none or it was opened without an
// opener. Returns Syntax if `url` does not parse.
//
// The spec looks up `target` from the entry window's context, and makes that context the opener (whatwg/html#1431). The
// engine uses `window`'s context for both, so that iframe.contentWindow.open(url, "_self") navigates the iframe.
PrStatus prHtmlWindowOpen(PrHtmlWindow* window, PrHtmlWindow* source, PrStringView url, PrStringView target,
    PrStringView features, PrHtmlWindow* PR_NULLABLE* PR_NONNULL out);

// Closes the window's browsing context for a script whose incumbent window is `incumbent` (html/#dom-window-close), if
// the window's context is a top-level context that is script-closable (html/#script-closable), the incumbent's context
// is familiar with it, and the incumbent's sandbox allows it to navigate the context. The context reports closed at
// once (prHtmlWindowIsClosed). The host closes the page later, from a task (PrHtmlHost::closeWindow). Does nothing if
// the host does not close pages.
void prHtmlWindowClose(PrHtmlWindow* window, PrHtmlWindow* incumbent);

// Runs the focusing steps for the window's navigable (html/#dom-window-focus): the iframes around its document take the
// focus in the documents that hold them, outermost first, and its document keeps its own focused area, so that focusing
// a window never blurs what its user was typing in. A top-level window has the system focus already
// (prHtmlDocumentHasFocus).
void prHtmlWindowFocus(PrHtmlWindow* window);

// Returns the opener of the window's browsing context (html/#dom-opener), or null if it has none.
// prHtmlWindowDisownOpener clears the opener, as setting window.opener to null does.
PrHtmlBrowsingContext* PR_NULLABLE prHtmlWindowOpener(const PrHtmlWindow* window);
void prHtmlWindowDisownOpener(PrHtmlWindow* window);

// Returns true if the window's top-level browsing context is a popup (html/#is-popup). A popup's BarProp objects report
// that they are not visible (html/#dom-barprop-visible).
bool prHtmlWindowIsPopup(const PrHtmlWindow* window);

// Returns the origin of the window's document, serialized (html/#dom-origin): "null" for an opaque origin, as that of a
// document that an iframe's sandbox gives one of its own.
PrRawString prHtmlWindowOrigin(const PrHtmlWindow* window);

// Returns true if the window is a secure context (html/#secure-context): its top-level creation URL, the URL of its
// top-level window's document when its document committed, is potentially trustworthy (prUrlIsPotentiallyTrustworthy)
// and is not a data: URL. A top-level document at about:blank takes the secureness of the document that gave it its
// origin. The answer is fixed for the window's lifetime, as what its realm exposes is.
bool prHtmlWindowIsSecureContext(const PrHtmlWindow* window);

// Returns true if the window has the cross-origin isolated capability
// (html/#concept-settings-object-cross-origin-isolated-capability). Its browsing context group must be cross-origin
// isolated, which a top-level document with the opener policy same-origin-plus-COEP makes it. Its document must also be
// allowed the cross-origin-isolated feature, which by default only documents of the top-level origin are.
bool prHtmlWindowIsCrossOriginIsolated(const PrHtmlWindow* window);

// Returns a component of the URL of the window's document (html/#the-location-interface).
PrRawString prHtmlWindowLocation(const PrHtmlWindow* window, PrUrlComponent component);

// How a navigation changes the session history (html/#navigationhistorybehavior).
enum {
    PrHtmlHistoryHandling_Push,     // adds an entry after the current one, and drops the entries after it
    PrHtmlHistoryHandling_Replace,  // replaces the current entry
};
typedef uint8_t PrHtmlHistoryHandling;

// Sets a component of that URL by the rules of the setters of Location, as `handling` says. A URL that differs from the
// document's URL only in its fragment is a fragment navigation (html/#navigate-fragid): its entry becomes current, and
// popstate fires, then hashchange if the fragment changed. A navigation to the URL that the document has already
// replaces its entry. Any other URL navigates the window's page to another document from a task (prHtmlPageNavigate),
// whose entry the document's commit pushes or replaces. `source` is the window that starts the navigation. An href is
// parsed against the URL of its document, and the navigation is fetched from its origin. A javascript: URL runs in
// `self` if `source` has the same origin (html/#navigate-to-a-javascript:-url). A document that has yet to completely
// load replaces its entry unless `source` has transient activation. Returns Syntax if the href does not parse,
// NotAllowed if `source` may not navigate the window (html/#allowed-to-navigate), and NotSupported for a URL of another
// document if the page's host has no fetcher.
PrStatus prHtmlWindowSetLocation(PrHtmlWindow* window, PrHtmlWindow* source, PrUrlComponent component, PrStringView value,
    PrHtmlHistoryHandling handling);

// The target name of the window's browsing context (html/#nav-target), which hyperlinks name in their target attribute.
// The name outlives the window's document. The caller releases the returned string with prRawStringReset.
PrRawString prHtmlWindowName(const PrHtmlWindow* window);

// Sets the target name of the window's browsing context. Does nothing if the window is no longer current in it.
void prHtmlWindowSetName(PrHtmlWindow* window, PrStringView name);

// Records that the user interacted with the window's document (html/#activation-notification), for the window, its
// ancestors, and its descendants of the same origin. The view does this for the input that it receives. A host that
// routes input to a document by other means calls it before dispatching an activation triggering input event.
void prHtmlWindowNotifyUserActivation(PrHtmlWindow* window);

// Returns true if the user has ever interacted with the window's document (html/#sticky-activation).
bool prHtmlWindowHasStickyActivation(const PrHtmlWindow* window);

// Returns true if the user interacted with the window's document recently, and no API has consumed that interaction
// since (html/#transient-activation).
bool prHtmlWindowHasTransientActivation(const PrHtmlWindow* window);

// Returns the number of the window's document-tree child navigables, or one of their windows, in the tree order of
// their containers (html/#dom-length, html/#accessing-other-browsing-contexts).
uint32_t prHtmlWindowLength(const PrHtmlWindow* window);
PrHtmlWindow* PR_NULLABLE prHtmlWindowFrame(PrHtmlWindow* window, uint32_t index);

// Returns the window of the first child navigable in tree order whose target name is `name`, or null if there is none
// or its document has another origin (html/#document-tree-child-navigable-target-name-property-set).
PrHtmlWindow* PR_NULLABLE prHtmlWindowFrameFromName(PrHtmlWindow* window, PrStringView name);

// Returns the first element in tree order that is a named object for `name` (html/#named-access-on-the-window-object),
// or null if there is none.
PrDomElement* PR_NULLABLE prHtmlWindowNamedItem(PrHtmlWindow* window, PrStringView name);

// Creates a query list for `query`. The caller holds the one reference. The window must outlive the list.
PrCssMediaQueryList* prHtmlWindowMatchMedia(PrHtmlWindow* window, PrStringView query);

// Returns the extent of the window's viewport (cssom-view-1/#dom-window-innerwidth). This is the viewport of its
// document's render, or of its media environment if the document has no presentation.
int32_t prHtmlWindowInnerWidth(PrHtmlWindow* window);
int32_t prHtmlWindowInnerHeight(PrHtmlWindow* window);

// Returns window.devicePixelRatio (cssom-view-1/#dom-window-devicepixelratio): the target pixels per CSS pixel that the
// window's document renders at, its display's pixel ratio. A resolution set as a media feature does not change it.
double prHtmlWindowDevicePixelRatio(PrHtmlWindow* window);

// Returns the extent of the window's screen in CSS pixels (cssom-view-1/#dom-screen-width), which its media
// environment's device-width and device-height report. The whole screen is available to the window
// (cssom-view-1/#dom-screen-availwidth).
int32_t prHtmlWindowScreenWidth(PrHtmlWindow* window);
int32_t prHtmlWindowScreenHeight(PrHtmlWindow* window);

// Returns the bits per pixel of the window's screen (cssom-view-1/#dom-screen-colordepth): the bits of each of its
// three color components, as its media environment's color reports them.
int32_t prHtmlWindowScreenColorDepth(PrHtmlWindow* window);

// Returns how far the viewport is scrolled (cssom-view-1/#dom-window-scrollx).
double prHtmlWindowScrollX(PrHtmlWindow* window);
double prHtmlWindowScrollY(PrHtmlWindow* window);

// Scrolls the viewport to the offsets that `options` gives, clamped to its range (cssom-view-1/#dom-window-scroll), or
// by those offsets (cssom-view-1/#dom-window-scrollby). A scroll that moves the viewport fires scroll and scrollend at
// the document at the next rendering update. A non-finite offset is treated as zero.
void prHtmlWindowScroll(PrHtmlWindow* window, const PrCssScrollToOptions* options);
void prHtmlWindowScrollBy(PrHtmlWindow* window, const PrCssScrollToOptions* options);

// Runs `handler` after `timeout` milliseconds, and every `timeout` milliseconds after that if it `repeats`, and retains
// a copy of it (html/#dom-settimeout, html/#dom-setinterval). Returns the timer's id. prHtmlWindowClearTimeout cancels
// the timer with that id and releases its handler, and does nothing if there is none. An interval that its handler
// cancels does not run again.
int32_t prHtmlWindowSetTimeout(PrHtmlWindow* window, const PrHtmlTimerHandler* handler, int32_t timeout, bool repeats);

// Marks the window's event loop as performing a microtask checkpoint, or no longer, as the host runs microtasks within
// a task: a microtask is then the currently running task, so a timer that it sets is nested in no timer
// (html/#timer-initialisation-steps).
void prHtmlWindowSetPerformingMicrotasks(PrHtmlWindow* window, bool performing);
void prHtmlWindowClearTimeout(PrHtmlWindow* window, int32_t id);

// Runs `handler` after `milliseconds`, and retains a copy of it until then (html/#run-steps-after-a-timeout). No id
// names the timer, so prHtmlWindowClearTimeout does not cancel it. A timer that is due runs after the timers that were
// due before it, and after those set before it that are due at the same time.
void prHtmlWindowRunAfterTimeout(PrHtmlWindow* window, const PrHtmlTimerHandler* handler, double milliseconds);

// Runs `callback` at the window's next rendering opportunity, and retains a copy of it
// (html/#dom-animationframeprovider-requestanimationframe). The callbacks run together, one frame after the last
// opportunity. Returns the request's handle. prHtmlWindowCancelAnimationFrame cancels the request with that handle and
// releases its callback.
uint32_t prHtmlWindowRequestAnimationFrame(PrHtmlWindow* window, const PrHtmlFrameRequestCallback* callback);
void prHtmlWindowCancelAnimationFrame(PrHtmlWindow* window, uint32_t handle);

// Runs `callback` in an idle period of the window's event loop, and retains a copy of it
// (requestidlecallback/#the-requestidlecallback-method). If `timeout` is positive, the callback runs after that many
// milliseconds if no idle period has come by then. Returns the request's handle, which is never zero.
uint32_t prHtmlWindowRequestIdleCallback(PrHtmlWindow* window, const PrHtmlIdleRequestCallback* callback, uint32_t timeout);
void prHtmlWindowCancelIdleCallback(PrHtmlWindow* window, uint32_t handle);

// Returns the milliseconds left before `deadline`, which an idle callback received, or before a timer or an animation
// frame that has since become due first (requestidlecallback/#dom-idledeadline-timeremaining). The result is never
// negative.
double prHtmlWindowIdleTimeRemaining(const PrHtmlWindow* window, PrClockTime deadline);

// Dispatches `event` at the window as a trusted event (html/#report-an-exception). `event` must be an ErrorEvent that
// the caller made cancelable. Returns true if no listener canceled it, which means that the exception still needs to be
// reported.
bool prHtmlWindowReportError(PrHtmlWindow* window, PrHtmlErrorEvent* event);

// Queues `run` with `data` as a task of the window's event loop, after the window's tasks queued before it
// (html/#queue-a-global-task), as a binding's own steps take one. `drop` frees `data` if the window's tasks are cleared
// before it runs, as they are as it closes.
void prHtmlWindowQueueTask(PrHtmlWindow* window, void (*run)(void* data), void* data, void (*PR_NULLABLE drop)(void* data));

// Dispatches a PromiseRejectionEvent at the window as a trusted event: an unhandledrejection
// (html/#notify-about-rejected-promises), or a rejectionhandled (html/#the-hostpromiserejectiontracker-implementation).
// Returns true if no listener canceled it, which for an unhandledrejection means that the rejection still needs to be
// reported.
bool prHtmlWindowNotifyRejection(PrHtmlWindow* window, PrHtmlPromiseRejectionEvent* event);

// ---------------------------------------------------------------------------------------------------------------------
// Navigator (html)
//
// The Navigator of a window (html/#the-navigator-object), which describes the user agent to the window's scripts. Its
// values come from the window: the default User-Agent value of the window's fetcher, and the navigator compatibility
// mode of the window's host (PrHtmlHost::navigatorCompatibilityMode).

// The navigator compatibility mode (html/#concept-navigator-compatibility-mode), which selects among the values that
// HTML gives appVersion, productSub and vendor. A host chooses the mode that its User-Agent string claims.
enum {
    PrHtmlNavigatorCompatibilityMode_Chrome,
    PrHtmlNavigatorCompatibilityMode_Gecko,
    PrHtmlNavigatorCompatibilityMode_WebKit,
};
typedef uint8_t PrHtmlNavigatorCompatibilityMode;

// Returns the navigator compatibility mode of the window.
PrHtmlNavigatorCompatibilityMode prHtmlNavigatorCompatibilityMode(const PrHtmlWindow* window);

// Returns the default User-Agent value of the fetcher of the window's resources (prFetchNetworkUserAgent), which is
// navigator.userAgent (html/#dom-navigator-useragent), or the empty view for a window without a fetcher. The view is
// valid while the window lives.
PrStringView prHtmlNavigatorUserAgent(const PrHtmlWindow* window);

// Returns navigator.appVersion (html/#dom-navigator-appversion): the window's User-Agent after its "Mozilla/" prefix,
// or the empty string for a User-Agent that does not start with "Mozilla/5.0 (". PrHtmlNavigatorCompatibilityMode_Gecko
// shortens it to its platform. The caller releases the string with prRawStringReset.
PrRawString prHtmlNavigatorAppVersion(const PrHtmlWindow* window);

// Returns navigator.platform (html/#dom-navigator-platform), which names the system that the engine runs on. Each
// system has one string, which pages compare against to tell the systems apart.
PrStringView prHtmlNavigatorPlatform(const PrHtmlWindow* window);

// Return navigator.productSub (html/#dom-navigator-productsub) and navigator.vendor (html/#dom-navigator-vendor), as
// the window's navigator compatibility mode selects them.
PrStringView prHtmlNavigatorProductSub(const PrHtmlWindow* window);
PrStringView prHtmlNavigatorVendor(const PrHtmlWindow* window);

// Returns the user's preferred languages (html/#language-preferences), which navigator.language and navigator.languages
// report: canonical locale identifiers, most preferred first, joined by commas, as the window's page has them
// (prHtmlPageSetLanguages), or `en-US` if it has none. The view is valid until they change.
PrStringView prHtmlNavigatorLanguages(const PrHtmlWindow* window);

// ---------------------------------------------------------------------------------------------------------------------
// Rendering (html)

// Returns the user agent style sheets for HTML documents, and writes their number to `count`. Most of the rules come
// from HTML's rendering section (html/#rendering). The sheets live as long as the process.
const PrCssUserAgentSheet* prHtmlUserAgentSheets(uint32_t* count);

// ---------------------------------------------------------------------------------------------------------------------
// HTMLMapElement : HTMLElement (html)

// Returns `object` as an HTMLMapElement, or null if it is not one.
PrHtmlMapElement* PR_NULLABLE prHtmlMapElementQuery(PrDomEventTarget* PR_NULLABLE object);

// Creates the live collection of the map's area descendants (html/#dom-map-areas), which the caller destroys.
PrDomHtmlCollection* prHtmlMapElementAreas(PrHtmlMapElement* map);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
