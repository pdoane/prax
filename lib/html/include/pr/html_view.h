// HTML views: a top-level browsing context's document on a host's screen.
//
// A view is how a host presents a browsing context. The view owns the steps between the event loop and the screen. It
// sizes the viewport, which the window's media environment and the document's layout follow. It brings the rendering
// through the pipeline of the context's agent, and commits each scene that the agent's layout thread records, with the
// composited animations, to a compositor (pr/layout_compositor.h). It passes the scroll offsets that the compositor
// applied back to the document. It routes the host's input to the document's elements.
//
// A host calls a view on the agent's thread: as each of the host's frames starts, as the event loop's tasks run, and as
// the agent's layout thread finishes its jobs (prDomAgentSetLayoutDone). The host owns the threads: the agent's, and
// the one that makes the compositor's frames, which may be the same.
//
// What the view shows, the host shows through the compositor, whose frames hold the documents' scenes. A user's wheel
// scrolls in the compositor at once, unless the compositor says that the wheel waits for the document
// (prLayoutCompositorWheelBlocks).

#pragma once

#include "pr/app.h"
#include "pr/base.h"
#include "pr/css_presentation.h"
#include "pr/dom.h"
#include "pr/draw.h"
#include "pr/draw_writer.h"
#include "pr/html_page.h"
#include "pr/layout_compositor.h"
#include "pr/layout_page.h"
#include "pr/layout_tree.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The presentation of a browsing context's document.
typedef struct PrHtmlView PrHtmlView;

// The result of an update.
typedef struct PrHtmlViewUpdate {
    bool committed;                 // true if a scene was committed to the compositor
    bool started;                   // true if a job started on the agent's layout thread
    bool busy;                      // true if a job is running on the agent's layout thread after the update
    bool current;                   // true if the last scene shows every change, and no job runs or needs to start
    PrVec2 extent;                  // the viewport now, which a job started by this update lays out in
    PrVec2 committedExtent;         // if committed, the viewport that the committed scene was laid out in
    double committedMillis;         // if committed, how long the committed job took on the layout thread
    double startMillis;             // if started, how long this thread took to prepare and post the job
    bool startedForView;            // if started, the viewport, the frames' sizes or the pixel ratio changed
    bool startedForPage;            // if started, the window's document has changes that the last scene lacks
    uint32_t startedForFrames;      // if started, the iframes whose documents have changes that their scenes lack
    uint32_t framesStyled;          // if started, the elements styled in the iframes' documents
    uint32_t framesAnimated;        // if started, the elements whose animations were sampled in those documents
    uint32_t framesBlocks;          // if committed, the block boxes laid out in the iframes' documents
    PrLayoutTreeStats layout;       // if committed, the statistics of the job that recorded the scene
    PrCssPresentationStats style;   // if started, the statistics of bringing the job's styles and boxes up to date
} PrHtmlViewUpdate;

// Called on the agent's thread with the result of each update that the view's agent runs (prDomAgentAddUpdate).
typedef void (*PrHtmlViewUpdatedFn)(void* PR_NULLABLE context, const PrHtmlViewUpdate* update);

// Parameters for creating a view.
typedef struct PrHtmlViewDesc {
    // The browsing context to present, which must outlive the view. Its host gives it a text font and a shaper.
    PrHtmlPage* page;

    // The compositor that presents the scenes, which must outlive the view.
    PrLayoutCompositor* compositor;

    // The embedded content that the view's document fills in the compositor (PrLayoutCommit::embed), or zero for the
    // scene that the compositor presents. A host that shows the document in a slot of its own scene, as a pane of an
    // application's interface does, gives the slot's id. The document's scene is then in CSS pixels of the slot, and
    // the frames' documents are embedded by their own ids, which the view takes from their pages.
    uint64_t embed;

    // The approximate duration of each job of the layout thread, in milliseconds, or 0 for no limit. The presentation
    // interprets it as prCssPresentationSetJobBudget describes.
    double jobBudget;

    // Told of each update that the agent runs, if not null. This is for a host that reports what the view's jobs did.
    PrHtmlViewUpdatedFn PR_NULLABLE updated;
    void* PR_NULLABLE updatedContext;
} PrHtmlViewDesc;

// Creates a view of the browsing context's documents, in the page's viewport (prHtmlPageSetViewport). The view follows
// the page from one document to the next. The view adds an update to the page's agent (prDomAgentAddUpdate), so that
// each run of the agent's tasks (prDomAgentRun) brings the rendering to the compositor (prHtmlViewUpdate).
PrHtmlView* prHtmlViewCreate(const PrHtmlViewDesc* desc);

// Waits for the agent's layout thread, and frees the view.
void prHtmlViewDestroy(PrHtmlView* PR_NULLABLE view);

// Sets the viewport's extent in CSS pixels. The window's media queries see it, and the document is laid out in it.
void prHtmlViewSetViewport(PrHtmlView* view, PrVec2 extent);

// Sets the zoom that an embedded document is shown at (PrHtmlViewDesc::embed): px of its slot per CSS pixel of the
// document, so that its scene fills the slot. The host lays the document out in a viewport of the slot's extent over
// the zoom, at the display's pixel ratio times the zoom. The zoom is 1 until this is set. A presented document is
// committed in its CSS pixels, which the host's frames map to its target (prLayoutCompositorPlay).
void prHtmlViewSetZoom(PrHtmlView* view, float zoom);

// Sets the display that the view is shown on, and the user's preferences (prHtmlPageSetDisplay,
// prHtmlPageSetUserPreferences). The document is laid out for the display's pixel ratio, which the host's frames show
// it at.
void prHtmlViewSetDisplay(PrHtmlView* view, const PrAppDisplay* display);
void prHtmlViewSetUserPreferences(PrHtmlView* view, const PrAppUserPreferences* preferences);

// Advances the view's rendering without waiting. The scroll offsets that the compositor applied are passed to the
// document immediately. The rest of the update is skipped if the document is render-blocked or the agent's layout
// thread is running a job. Otherwise, the scene of the view's last job is committed to the compositor with the
// composited animations. A pointer move that waited for the job hovers the element under the pointer. A new job starts
// if the document, its scroll offsets or the viewport changed since the last job.
PrHtmlViewUpdate prHtmlViewUpdate(PrHtmlView* view);

// Sets the window whose application's clipboard a text control's cut, copy and paste use, which must outlive the view.
// With none, they do nothing. A paste reads the clipboard, and the view handles the text as a Paste event once the read
// answers. Setting another window cancels a pending read.
void prHtmlViewSetWindow(PrHtmlView* view, PrAppWindow* PR_NULLABLE window);

// Sets whether a text control's caret is shown, which it is by default. A host that compares renders hides it, as a
// test runner does, since a screenshot of a blinking caret says nothing about the page.
void prHtmlViewSetCaretHidden(PrHtmlView* view, bool hidden);

// Sets what the view's recordings mark in the trees of its documents (prLayoutTreeSetMarking), which is nothing by
// default. A host that writes the document for a reader marks its content, and joins the marks to the document's
// structure (pr/html_semantics.h).
void prHtmlViewSetMarking(PrHtmlView* view, PrLayoutMarking marking);

// Sets the time that a text control's caret blinks by, in seconds of the clock that events carry. A posted frame sets
// it (prHtmlViewPostFrame). A caret that no time reaches is steady.
void prHtmlViewSetTime(PrHtmlView* view, double time);

// Waits for the agent's layout thread to finish its jobs.
void prHtmlViewWait(PrHtmlView* view);

// Brings the rendering to the compositor now, on the caller's thread, for a host that makes a frame when it chooses, as
// a test runner's screenshot does: updates the view and waits for the agent's layout thread until the compositor holds
// the scenes of the documents as they now are, with their composited animations. A frame that the compositor then makes
// shows them. Commits nothing while the document is render-blocked.
void prHtmlViewFlush(PrHtmlView* view);

// Brings the document up to date on the caller's thread, for a host that reads its layout or flushes it to the
// compositor (prHtmlViewFlush): its styles and layout, and a text control's caret and selection. Computing a style
// starts the fetches that it names. A host runs what those fetches deliver, and repeats this until they deliver
// nothing, so that it records the document once.
void prHtmlViewPrepare(PrHtmlView* view);

// Sets whether the view lays its document out as pages for print (css-page-3), or continuously if `initial` is null. A
// paged view's document is laid out in the page boxes that its @page rules give, over `initial`, a page's box before
// any rule applies, as a printer's paper and margins give it. Its page is printed on that paper (prHtmlPageSetPrint),
// whose first page's area is the initial containing block.
//
// A paged view shows its pages as a print preview does: their sheets down its viewport, `gap` px apart and centered
// across it (pr/layout_page.h), each on white paper with its marks. Nothing is recorded between or around the sheets,
// where the host's own background shows. The viewport scrolls through the pages as it scrolls a document on the screen,
// by the same input and the window's scroll offset.
void prHtmlViewSetPaged(PrHtmlView* view, const PrLayoutPageBox* PR_NULLABLE initial, float gap);

// Brings a paged view's document up to date for printing, as prHtmlViewPrepare does, after resolving its page boxes
// from its @page rules and the area of its first page, and returns its number of pages. Returns zero for a view that is
// not paged.
uint32_t prHtmlViewPageCount(PrHtmlView* view);

// Returns the page at `index` of a paged view's last layout, which must be below the page count.
PrLayoutPage prHtmlViewPage(PrHtmlView* view, uint32_t index);

// Records the page at `index` of a paged view's last layout into `list`, in CSS pixels from the top left of its sheet
// (prLayoutTreePaintPage). The index must be below the page count.
void prHtmlViewPaintPage(PrHtmlView* view, uint32_t index, PrDrawList* list);

// How long each part of writing a document took, in milliseconds, and how many pages it wrote.
typedef struct PrHtmlViewDocumentTimings {
    double paint;           // the paint of every page
    double semantics;       // the document's semantic tree
    double write;           // the writer
    uint32_t pages;
} PrHtmlViewDocumentTimings;

// Writes the view's document by `writer` (pr/draw_writer.h), whose outputs go to `write` with `context`: a paged view's
// pages as its last layout laid them out, each on its sheet, or else one page of the viewport as the compositor's next
// frame shows it. The pages mark their content, and the document's structure (pr/html_semantics.h), title and language
// tag it. A host prints the document as a browser does, in the document it shows: it makes the view paged for the paper
// (prHtmlViewSetPaged), runs what the print's styles fetch until its page count settles (prHtmlViewPageCount), writes,
// and makes the view continuous again. Writes `timings` if it is not null. Returns false, writing nothing, while the
// document is render-blocked.
bool prHtmlViewWriteDocument(PrHtmlView* view, PrDrawWriter* writer, PrDrawWriterWriteFn write, void* PR_NULLABLE context,
    PrHtmlViewDocumentTimings* PR_NULLABLE timings);

// Returns what the view reports to the window, in viewport px, which a host places (prAppOutputPlaced). The cursor is
// what the document under the pointer shows there (css-ui-4/#cursor). The view finds it again at each hover, and after
// a commit of a scene, at most every so often while scenes follow each other and always after the last of them. It
// reads the cursor property of the element hit, in the innermost document under the pointer. The view shows no cursor
// images, so the cursor is the keyword that ends the property's value. The value auto shows the text cursor over an
// editable element, and over text that the user can select: text that user-select does not exclude, outside any widget
// other than a text control. Auto shows the arrow anywhere else. The cursor is the arrow until the pointer has been
// over the view.
//
// The text input is where a focused text control's caret stands in the last layout. The view is settling while the
// compositor lacks the scene of a document as it now is: while a change waits for a job, a job runs on the agent's
// layout thread, or a document's rendering is blocked.
PrAppOutput prHtmlViewOutput(const PrHtmlView* view);

// What the document did with an event.
enum {
    PrHtmlViewEventResult_Ignored,      // the document had no use for it
    PrHtmlViewEventResult_Canceled,     // a listener canceled it, and its default action did not run
    PrHtmlViewEventResult_Handled,      // the document dispatched it, and its default action ran if it has one
    PrHtmlViewEventResult_FocusLeft,    // the focus moved out of the document, past its last focusable area
};
typedef uint8_t PrHtmlViewEventResult;

// Routes a host's input to the document. A position is in the viewport, in CSS pixels, as the document was last laid
// out. Text that `event` holds is read during the call only.
//
// The pointer and the wheel reach into the document of a frame whose content box is under them, and its events carry
// positions in that document's viewport. An element that the pointer hovers or activates in a frame's document makes
// the frame match :hover or :active in the document around it. Keys go to the focused element of the innermost focused
// frame. What keys and the wheel scroll that a frame's document cannot take passes on to the containers around the
// frame.
//
// The pointer follows pointerevents4/#mouse-event-order. A move hovers the element under the pointer no later than the
// next update, and an update hovers once for all the moves since the previous one. A scroll by the compositor also
// hovers the element that comes under a pointer that has not moved. A press makes the element under the pointer active
// and fires mousedown at it. A release fires mouseup, and then, if the primary button was pressed, fires click at the
// nearest element that contained both the press and the release.
//
// Keys follow uievents/#events-keyboard-event-order, at the focused element, or else the body or the document element.
// A keydown that no listener cancels runs the key's default action: Enter activates a focused link or button, Space
// activates a focused button as it is released, and the keys that scroll move the nearest scroll container that can
// move their way. The text of a key fires a keypress for each character, unless the key's keydown was canceled or the
// key is held with Control or Meta. An input method's composition fires the composition events
// (uievents/#events-compositionevents), and the keys it takes report Process.
//
// A Scroll fires wheel (pointerevents4/#interface-wheelevent) with its deltas in CSS pixels, and a line of the device's
// is kPrAppScrollLineHeight pixels. A sequence of wheels (kPrLayoutWheelSequenceGap) is one gesture, which keeps the
// target of its first wheel while that target keeps its box. The first wheel can be canceled if a listener on its path
// is not passive, and the rest can be canceled only if a listener canceled the first. A wheel that no listener cancels
// scrolls in the compositor, from the innermost scroll container at its point outward, unless the compositor says that
// it waits for the document. A wheel that waits scrolls from its target's box outward once no listener canceled it, and
// the view then releases the rest of the sequence in its compositor (prLayoutCompositorReleaseWheel). A wheel that
// turns by lines scrolls in the document, smoothly.
//
// The events that the view fires are trusted.
PrHtmlViewEventResult prHtmlViewEvent(PrHtmlView* view, const PrAppEvent* event);

// Resolves the offset and layer coordinates of a MouseEvent that a view dispatches (PrDomMousePlace), against its
// current target and the layout of the target's document, and records them in the event. A binding calls this on the
// first read of those coordinates during the dispatch, so that an event whose coordinates no listener reads costs no
// layout query. Does nothing if the event has no unresolved place.
void prHtmlMouseEventResolvePlace(PrDomMouseEvent* event);

// Pass what a host's window gives the view from the window's thread, which is the compositor's, to the agent's thread.
// Each is applied in a task of the agent: an event as prHtmlViewEvent dispatches it, with a copy of its text; a frame's
// extent, display and preferences as prHtmlViewSetViewport, prHtmlViewSetDisplay and prHtmlViewSetUserPreferences set
// them, and the zoom that the host shows the document at as prHtmlViewSetZoom sets it; and a traversal of the session
// history by `delta` as prHtmlPageTraverse runs it. A wheel scrolls the compositor at once on the caller's thread,
// unless the compositor says that it waits for the document (prLayoutCompositorWheelBlocks), and its event then goes to
// the document as one the compositor scrolled. What is posted after the view is destroyed is dropped.
void prHtmlViewPostEvent(PrHtmlView* view, const PrAppEvent* event);
void prHtmlViewPostFrame(PrHtmlView* view, const PrAppFrame* frame, float zoom);
void prHtmlViewPostTraverse(PrHtmlView* view, int32_t delta);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
