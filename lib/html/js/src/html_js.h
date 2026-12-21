// The state of the engine that runs HTML documents' scripts in lib/js (pr/html_js.h), which its sources share.

#pragma once

#include "pr/canvas_js.h"
#include "pr/clock_backend.h"
#include "pr/css_js.h"
#include "pr/dom_abort.h"
#include "pr/dom_js.h"
#include "pr/fetch_js.h"
#include "pr/html.h"
#include "pr/html_js.h"
#include "pr/js_binding.h"
#include "pr/mathml_js.h"
#include "pr/raw_array.h"
#include "pr/svg_js.h"
#include "pr/xhr_js.h"

#include "html/js/src/html_console_js.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The internal values of a window's wrapper: the tables of what its timers, its animation frame requests and its idle
// requests call, the realm's supportedEntryTypes, and the window's [SameObject] views.
constexpr uint32_t kHtmlJsWindowTimers = 0;
constexpr uint32_t kHtmlJsWindowFrames = 1;
constexpr uint32_t kHtmlJsWindowIdle = 2;
constexpr uint32_t kHtmlJsWindowEntryTypes = 3;
constexpr uint32_t kHtmlJsWindowLocation = 4;
constexpr uint32_t kHtmlJsWindowHistory = 5;
constexpr uint32_t kHtmlJsWindowNavigator = 6;
constexpr uint32_t kHtmlJsWindowScreen = 7;
constexpr uint32_t kHtmlJsWindowCrypto = 8;
constexpr uint32_t kHtmlJsWindowLocalStorage = 9;
constexpr uint32_t kHtmlJsWindowSessionStorage = 10;
constexpr uint32_t kHtmlJsWindowCustomElements = 11;
constexpr uint32_t kHtmlJsWindowRejected = 12;            // the promises about to be notified, a map to their reasons
                                                          // in the order of their rejections
constexpr uint32_t kHtmlJsWindowModuleErrors = 13;        // the errors that its modules keep (HtmlJsModule)
constexpr uint32_t kHtmlJsWindowCrossOrigin = 14;         // other windows' cross-origin objects for its realm
constexpr uint32_t kHtmlJsWindowRejectionTasks = 15;      // what its queued rejection tasks take, a map from each
                                                          // task's number to its entry, first to last
constexpr uint32_t kHtmlJsWindowOutstanding = 16;         // the outstanding rejected promises, a weak map to reasons
constexpr uint32_t kHtmlJsWindowBars = 17;                // its six BarProp views (html/#barprop), from here on

// Its own attributes' getters and setters as the realm began, by "get " or "set " and the name, which a cross-origin
// accessor runs for another receiver.
constexpr uint32_t kHtmlJsWindowIdlAccessors = 23;

// Its PDF viewer plugin objects, then its PDF viewer mime type objects (html/#pdf-viewer-plugin-objects), from here on.
constexpr uint32_t kHtmlJsWindowPdfViewer = 24;

struct HtmlJsContext;
struct HtmlJsEngine;
struct HtmlJsModules;

struct HtmlJsRealm;

// A fetch() that waits for its response, whose promise the engine keeps until the response arrives, the signal that it
// follows aborts, or the engine goes. The fetch holds its realm (prJsRealmRetain) while it waits.
struct HtmlJsFetch {
    HtmlJsEngine* PR_NULLABLE engine;   // null once the engine is destroyed
    HtmlJsRealm* realm;
    PrJsRoot* PR_NULLABLE promise;
    PrDomAbortSignal* signal;           // the request's signal, which the fetch holds
    uint32_t abort;                     // the id of the fetch's abort algorithm on the signal
};

// A promise that an element's method returns (PrHtmlPromise), which the engine keeps until the element releases it or
// the engine goes, as the element may outlive the engine. The promise holds its realm (prJsRealmRetain) as long.
struct HtmlJsElementPromise {
    HtmlJsEngine* PR_NULLABLE engine;   // null once the engine is destroyed
    HtmlJsRealm* realm;
    PrJsRoot* PR_NULLABLE promise;
};

// Whether the engine still runs, which the timers that a browsing context releases after it ask.
struct HtmlJsLiveness {
    uint32_t references;
    bool alive;
};

// An agent that the engine's realms run on, whose checkpoints end in the engine's step while any does.
struct HtmlJsAgent {
    PrDomAgent* agent;
    uint32_t realms;
    bool rejected;                  // a window's promises about to be notified are not empty
};

// A realm's clock (PrJsRealmDesc::clock): its window's (prHtmlPageClock), or the engine's once it has no window.
struct HtmlJsRealmClock : PrClock {
    HtmlJsRealm* realm;
};

// The realm of a window, or the engine's own, which has none. It is the context of its bindings' functions.
struct HtmlJsRealm {
    HtmlJsEngine* engine;
    HtmlJsRealmClock clock;
    PrClockTime created;            // the time origin of a global that is not a window, on the realm's clock
    PrJsRealm* realm;
    PrDomJs* dom;
    PrFetchJs* fetch;               // Headers, Request and Response
    PrCssJs* PR_NULLABLE css;
    PrCanvasJs* PR_NULLABLE canvas;
    PrSvgJs* PR_NULLABLE svg;
    PrXhrJs* PR_NULLABLE xhr;       // a window's requests and readers
    PrDomAgent* PR_NULLABLE agent;  // the agent of the window's browsing context
    PrHtmlPage* PR_NULLABLE page;   // the window's browsing context, until it closes
    HtmlJsConsole* console;
    HtmlJsModules* PR_NULLABLE modules; // a window's module scripts
    uint64_t rejectionTasks;            // the rejection tasks queued so far, which number their entries
};

// The classes of the wrappers of HTML's handles, each derived from a class of the DOM's binding, whose wrappers the
// DOM's binding makes, as its classifiers choose them.
enum {
    HtmlJsClass_Window,                 // the windows' wrappers, which are their realms' globals, from EventTarget
    HtmlJsClass_Element,                // HTMLElement, from Element
    HtmlJsClass_Performance,            // from EventTarget
    HtmlJsClass_ScreenOrientation,      // from EventTarget
    HtmlJsClass_PreferenceObject,       // from EventTarget
    HtmlJsClass_MessagePort,            // from EventTarget
    HtmlJsClass_ErrorEvent,             // from Event
    HtmlJsClass_PopStateEvent,          // from Event
    HtmlJsClass_HashChangeEvent,        // from Event
    HtmlJsClass_PageTransitionEvent,    // from Event
    HtmlJsClass_BeforeUnloadEvent,      // from Event
    HtmlJsClass_SubmitEvent,            // from Event
    HtmlJsClass_FormDataEvent,          // from Event
    HtmlJsClass_ToggleEvent,            // from Event
    HtmlJsClass_CommandEvent,           // from Event
    HtmlJsClass_MessageEvent,           // from Event
    HtmlJsClass_PromiseRejectionEvent,  // from Event
    HtmlJsClass_PageRevealEvent,        // from Event
    HtmlJsClass_FormControlsCollection, // HTMLFormControlsCollection, from HTMLCollection
    HtmlJsClass_OptionsCollection,      // HTMLOptionsCollection, from HTMLCollection
    HtmlJsClass_RadioNodeList,          // from NodeList
    HtmlJsClass_TextTrackList,          // from EventTarget
    HtmlJsClass_AudioTrackList,         // from EventTarget
    HtmlJsClass_VideoTrackList,         // from EventTarget
    HtmlJsClass_MediaSource,            // from EventTarget
    HtmlJsClass_SourceBuffer,           // from EventTarget
    HtmlJsClass_SourceBufferList,       // from EventTarget
    HtmlJsClass_Count,
};
typedef uint8_t HtmlJsClass;

// The interfaces of particular HTML elements (html/#elements-3), each derived from HTMLElement, whose wrappers the
// DOM's binding makes for the elements that the interface is of (htmlJsElementClass).
enum {
    HtmlJsElement_Anchor,
    HtmlJsElement_Area,
    HtmlJsElement_Audio,
    HtmlJsElement_Base,
    HtmlJsElement_Body,
    HtmlJsElement_Br,
    HtmlJsElement_Button,
    HtmlJsElement_Canvas,
    HtmlJsElement_Data,
    HtmlJsElement_DataList,
    HtmlJsElement_Details,
    HtmlJsElement_Dialog,
    HtmlJsElement_Div,
    HtmlJsElement_DList,
    HtmlJsElement_Embed,
    HtmlJsElement_FieldSet,
    HtmlJsElement_Font,
    HtmlJsElement_Form,
    HtmlJsElement_Frame,
    HtmlJsElement_FrameSet,
    HtmlJsElement_Head,
    HtmlJsElement_Heading,
    HtmlJsElement_Hr,
    HtmlJsElement_Html,
    HtmlJsElement_IFrame,
    HtmlJsElement_Image,
    HtmlJsElement_Input,
    HtmlJsElement_Label,
    HtmlJsElement_Legend,
    HtmlJsElement_Li,
    HtmlJsElement_Link,
    HtmlJsElement_Map,
    HtmlJsElement_Marquee,
    HtmlJsElement_Media,                // HTMLMediaElement, which audio and video derive from
    HtmlJsElement_Menu,
    HtmlJsElement_Meta,
    HtmlJsElement_Meter,
    HtmlJsElement_Mod,
    HtmlJsElement_Object,
    HtmlJsElement_OList,
    HtmlJsElement_OptGroup,
    HtmlJsElement_Option,
    HtmlJsElement_Output,
    HtmlJsElement_Paragraph,
    HtmlJsElement_Param,
    HtmlJsElement_Picture,
    HtmlJsElement_Pre,
    HtmlJsElement_Progress,
    HtmlJsElement_Quote,
    HtmlJsElement_Script,
    HtmlJsElement_Select,
    HtmlJsElement_Slot,
    HtmlJsElement_Source,
    HtmlJsElement_Span,
    HtmlJsElement_Style,
    HtmlJsElement_Table,
    HtmlJsElement_TableCaption,
    HtmlJsElement_TableCell,
    HtmlJsElement_TableCol,
    HtmlJsElement_TableRow,
    HtmlJsElement_TableSection,
    HtmlJsElement_Template,
    HtmlJsElement_TextArea,
    HtmlJsElement_Time,
    HtmlJsElement_Title,
    HtmlJsElement_Track,
    HtmlJsElement_UList,
    HtmlJsElement_Video,
    HtmlJsElement_Unknown,
    HtmlJsElement_Count,
};
typedef uint8_t HtmlJsElement;

// The engine, whose handle is PrHtmlJsEngine: the heap that its realms share, and the classes of HTML's wrappers.
struct HtmlJsEngine {
    PrHtmlJsEngineDesc desc;
    PrJsHeap* heap;
    PrJsHostClass classes[HtmlJsClass_Count];
    PrJsHostClass elements[HtmlJsElement_Count];
    HtmlJsRealm* own;               // the realm outside any window
    RawArray<HtmlJsContext*> contexts;
    RawArray<HtmlJsAgent> agents;
    RawArray<HtmlJsFetch*> fetches;
    RawArray<HtmlJsElementPromise*> promises;
    HtmlJsLiveness* liveness;
    RawArray<PrJsJob*> jobs;        // the jobs of realms on no agent's event loop, oldest first from jobsHead
    uint32_t jobsHead;
    bool checkpointing;             // running the jobs of realms on no agent
    bool stopped;                   // a job stopped script, as an interrupt does, since the host last checkpointed
    uint32_t reporting;             // the exceptions being reported, whose script is still running (htmlJsReport)
};

// The record of a browsing context that the engine runs scripts for, with a realm for each window that it opened. It
// outlives the engine when its browsing context does, and then runs nothing.
struct HtmlJsContext {
    HtmlJsEngine* PR_NULLABLE engine;   // null once the engine is destroyed
    PrHtmlHost host;                    // the host that the engine wraps
    bool scripting;
    bool closed;
    RawArray<HtmlJsRealm*> realms;      // the last is the current window's
};

// A promise that an element's method returns (PrHtmlPromise), which settles `promise`, a promise of the realm, unless
// the engine goes first.
PrHtmlPromise htmlJsPromise(HtmlJsRealm* realm, PrJsObject* promise);

// Reports the exception that no script caught, which is pending (html/#report-an-exception). Returns false if it stops
// script: an interrupt's, which stays pending while script runs (prJsHeapScriptRunning), so that the script on the
// stack stops too, and which the outermost caller reports.
bool htmlJsReport(HtmlJsEngine* engine, PrJsRealm* realm);

// StructuredSerializeWithTransfer of `value` (prJsSerialize), which throws a DataCloneError for a value that is not
// serializable (html/#structuredserializeinternal). Returns false after throwing.
bool htmlJsSerialize(PrJsRealm* realm, PrJsValue value, const PrJsValue* PR_NULLABLE transfer, uint32_t transferCount,
    PrRawString* out);

// The engine's realm of a realm of script, or null for a realm that the engine did not make.
HtmlJsRealm* PR_NULLABLE htmlJsRealmOf(const PrJsRealm* realm);

// The engine's realm of the call's receiver's wrapper: the realm of what the receiver owns, which its [SameObject]
// attributes are of, whichever realm's getter reads them.
HtmlJsRealm* htmlJsThisRealm(PrJsCall* call);

// The window that is the realm's global, or null for the engine's own realm.
PrHtmlWindow* PR_NULLABLE htmlJsRealmWindow(HtmlJsRealm* realm);

// The window that the call's receiver is, or null with a TypeError thrown for a receiver that is no Window.
PrHtmlWindow* PR_NULLABLE htmlJsThisWindow(HtmlJsRealm* realm, PrJsCall* call);

// The realm of the Window that the call's `this` is, its relevant realm (html/#concept-relevant-realm), which may not
// be `realm`, the realm of the function called. Returns null after throwing a TypeError for any other `this`.
HtmlJsRealm* PR_NULLABLE htmlJsThisWindowRealm(HtmlJsRealm* realm, PrJsCall* call);

// Returns true if `window` is not same origin-domain with the window of `realm`
// (html/#isplatformobjectsameorigin-(-o-)), whose script then sees its cross-origin object. A realm without a window
// sees none as cross-origin.
bool htmlJsWindowIsCrossOrigin(HtmlJsRealm* realm, PrHtmlWindow* window);

// Operations that script of another origin may perform on a window (html/#crossoriginproperties-(-o-)), which write the
// call's result: close() for the call's incumbent window, and focus().
bool htmlJsWindowClose(HtmlJsRealm* realm, PrJsCall* call, PrHtmlWindow* window);
bool htmlJsWindowFocus(PrJsCall* call, PrHtmlWindow* window);

// The setter of Window's [Replaceable] attribute `Name` (webidl/#Replaceable), which gives the window an own data
// property of that name that holds the value, in place of the attribute. The context is the realm (HtmlJsRealm).
template <JsName Name>
bool htmlJsReplaceable(void* PR_NULLABLE context, PrJsCall* call) {
    if (htmlJsThisWindow(static_cast<HtmlJsRealm*>(context), call) == nullptr)
        return false;
    // A receiver of null or undefined is the realm's global object (webidl/#dfn-attribute-setter).
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsObject* object = prJsCallThisWrapper(call);
    return prJsObjectCreateDataProperty(realm, object, Name.view(), prJsCallArg(call, 0));
}

// The window of the call's incumbent realm (html/#incumbent), or null if its global is no window: the source of what
// the call sends to another window.
PrHtmlWindow* PR_NULLABLE htmlJsIncumbentWindow(HtmlJsEngine* engine, PrJsCall* call);

// The window of the call's entry realm (html/#entry), or null if its global is no window.
PrHtmlWindow* PR_NULLABLE htmlJsEntryWindow(HtmlJsEngine* engine, PrJsCall* call);

// The value of `window` for script of `realm`: the WindowProxy of its browsing context (html/#windowproxy), one object
// that every realm shares, which presents the window that the context shows now, to a realm of another origin-domain as
// its cross-origin object.
PrJsValue htmlJsWindowValue(HtmlJsRealm* realm, PrHtmlWindow* window);

// The WindowProxy of a browsing context for script of `realm` (htmlJsWindowValue), or null for none.
PrJsValue htmlJsBrowsingContextValue(HtmlJsRealm* realm, PrHtmlBrowsingContext* PR_NULLABLE context);

// The window open steps (html/#window-open-steps) of `window.open(url, target, features)`, with the call's arguments,
// as open() and document.open() with three arguments run them, whose source is the call's entry window. Gives the call
// the WindowProxy of the context that opened, or null, and throws a SyntaxError for a URL that does not parse.
bool htmlJsOpenWindow(HtmlJsRealm* realm, PrJsCall* call, PrHtmlWindow* window);

// The window's own global, or its wrapper, whatever realm asks.
PrJsValue htmlJsWindowGlobal(HtmlJsRealm* realm, PrHtmlWindow* window);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
