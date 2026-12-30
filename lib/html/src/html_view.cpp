// HTML views: a top-level browsing context's document on a host's screen.

#include "pr/html_view.h"
#include "html/src/html_view.h"

#include "pr/alloc.h"
#include "pr/app_pan.h"
#include "pr/ascii.h"
#include "pr/atomic.h"
#include "pr/css_view.h"
#include "pr/draw_list.h"
#include "pr/html.h"
#include "pr/html_forms.h"
#include "pr/html_semantics.h"
#include "pr/layout_query.h"
#include "pr/layout_scene.h"
#include "pr/layout_scroller.h"
#include "pr/layout_text_geometry.h"
#include "pr/perf.h"
#include "pr/raw_array.h"
#include "pr/text_buffer.h"
#include "pr/text_edit.h"
#include "pr/text_edit_command.h"
#include "pr/unicode_grapheme.h"
#include "pr/utf8.h"

#include "css/src/css_page.h"
#include "css/src/css_presentation.h"
#include "css/src/css_presentation_hooks.h"
#include "css/src/css_presentation_page.h"
#include "css/src/css_selection.h"
#include "css/src/css_serialize.h"
#include "dom/src/dom_agent.h"
#include "dom/src/dom_control.h"
#include "dom/src/dom_element_state.h"
#include "dom/src/dom_event.h"
#include "dom/src/dom_flat.h"
#include "dom/src/dom_node.h"
#include "dom/src/dom_range.h"
#include "dom/src/dom_selection.h"
#include "html/src/html_focus.h"
#include "html/src/html_form_submission.h"
#include "html/src/html_forms.h"
#include "html/src/html_interface.h"
#include "html/src/html_page.h"
#include "html/src/html_pdf.h"
#include "html/src/html_window.h"

namespace pr_impl {

struct HtmlView;

// A document that the compositor shows for an embed, as the view's last commit of the embed's scene left it, which the
// view holds.
struct HtmlViewShown {
    uint64_t embed;
    PrDomDocument* document;
};

// The part of a view that other threads post to (prHtmlViewPostEvent). The view holds a reference, and so does each
// post that has not run. The view clears `view` and `state` as it is destroyed, on the agent's thread, where the posts
// run.
struct HtmlViewInbox {
    Atomic<uint32_t> references;
    PrHtmlView* PR_NULLABLE view;
    HtmlView* PR_NULLABLE state;    // the view's own state, which its event handlers take
    PrHtmlPage* page;
    PrDomAgent* agent;
    PrLayoutCompositor* PR_NULLABLE compositor;
    uint64_t embed;                 // the content that the view's document fills (PrHtmlViewDesc::embed)
    Atomic<bool> reducedMotion;     // the user prefers reduced motion, as the view's preferences say
};

// A finger on the view: the host's id of it, the Touch identifier that its page knows it by, the element that it
// touched (held), where it touched, and where it is, in the viewport of the element's document.
struct HtmlViewFinger {
    PrDomElement* target;
    uint32_t id;
    int32_t identifier;
    PrVec2 downAt;                  // in the view
    PrVec2 downPoint;
    PrAppPointerEvent last;         // its last event
    bool taps;                      // true until it moves too far for a tap, or its page or the pan takes it
};

struct HtmlView {
    PrHtmlPage* page;

    // A paged view's box of a page before its @page rules apply, the space between its pages, and the page boxes that
    // the rules give its document, which the tree's layout reads (prHtmlViewSetPaged).
    bool paged;
    PrLayoutPageBox initial;
    PrLayoutUnit pageGap;
    CssPageBoxes pageBoxes;

    HtmlViewInbox* inbox;
    PrLayoutCompositor* PR_NULLABLE compositor;
    uint64_t embed;                              // the content that the document fills (PrHtmlViewDesc::embed)
    float zoom;                                  // px of an embedded document's slot per CSS pixel (prHtmlViewSetZoom)
    PrLayoutMarking marking;                     // what the trees of its documents mark
    PrDomDocument* PR_NULLABLE presented;        // the document that the view last presented, held so that its address
                                                 // cannot be reused by a later document
    PrVec2 extent;                               // in CSS pixels
    bool stale;                                  // true if how the view shows its documents changed since its last
                                                 // frame: its viewport, zoom, marking or caret, or the document
    uint32_t scrollsTaken;                       // the value that prLayoutCompositorTakeScrolls last returned

    // The browsing contexts whose documents the view presents: its own first, then those of its iframes, of theirs, and
    // so on, each after the context around it (findPages).
    RawArray<PrHtmlPage*> pages;
    RawArray<PrHtmlPage*> found;                 // scratch: the frames of one browsing context
    RawArray<uint64_t> embeds;                   // scratch: the embeds of `pages`

    // The documents whose scenes the compositor shows: the window's, and each frame's, whose scene stays while the
    // frame is render-blocked. A compositor's scroll moves the document that it scrolled, and no other that has since
    // taken its embed's place.
    RawArray<HtmlViewShown> shown;
    RawArray<HtmlViewShown> nextShown;           // scratch: those of the frame being committed

    // Scratch of a frame's commit: its scenes, and their tracks and offsets, each scene's starting at its index in
    // `trackStarts` and `scrollStarts`.
    RawArray<PrLayoutCommitScene> commitScenes;
    RawArray<PrLayoutTrack> tracks;
    RawArray<uint32_t> trackStarts;
    RawArray<PrLayoutSceneScroll> scrolls;
    RawArray<uint32_t> scrollStarts;
    RawArray<uint64_t> removed;

    // Told of each frame that the view presents (PrHtmlViewDesc::presented), with the time that the frame's rendering
    // update started and the version of the document's presentation at the last frame.
    PrHtmlViewPresentedFn PR_NULLABLE onPresented;
    void* PR_NULLABLE presentedContext;
    PrClockTime frameStarted;
    uint64_t presentedVersion;

    // The pointer's state: its position as the document last saw it, the element that it hovers, and the element that
    // the main button was pressed on, each in the innermost document that the pointer is over. The view holds the
    // hovered and the pressed elements.
    PrVec2 pointer;
    bool pointed;                   // true once the pointer has been over the view
    bool hoverDue;                  // true if the pointer moved, or the document scrolled under it, since last hovering
    bool moved;                     // true if the pointer moved since last hovering, which reports it with mousemove
    PrAppEvent lastMove;            // the last move of the pointer, without its text
    bool dragDue;                   // true if the pointer moved with the primary button held since the last drag
    PrDomElement* PR_NULLABLE hovered;
    PrDomElement* PR_NULLABLE pressed;
    uint16_t buttons;               // the buttons held, as bits of MouseEvent's buttons
    PrAppCursor cursor;             // the cursor at the pointer, as of the last hover or the last hit test of a commit

    // The keyboard's state: the code and modifiers of the last key pressed, and the element that Space pressed, which
    // the view holds.
    PrAppKeyCode keyCode;
    PrDomModifiers keyModifiers;
    PrDomElement* PR_NULLABLE spaced;

    // The focused text control's selection and caret: the document that shows them (held), the layout text node that
    // shows them, the caret's offset, and its position. A navigation can discard the document's presentation and layout
    // tree, so the view reaches them only through the document (caretPresentationOf).
    PrDomDocument* PR_NULLABLE caretDocument;
    PrLayoutNode caretNode;
    uint32_t caretOffset;
    uint32_t caretAnchor;
    uint32_t caretShownAt;          // the caret's offset in the text that the field shows
    PrTextAffinity caretAffinity;
    PrRect textInput;
    bool hasTextInput;

    bool caretCollapsed;            // true if the control has a caret rather than a selection
    bool caretShown;                // true if the caret stands in the on part of its blink
    bool caretHidden;               // true if the host keeps the caret out of renders
    bool reveal;                    // true if the user moved the caret, which the next frame brings into view
    PrClockTime time;               // the time of the last frame, on the clock that events carry, or absent before one
    PrClockTime caretActivity;      // when the user last moved the caret, which its blink counts from, or absent

    // The presses of the sequence of the last press of the primary button, and what it selected in a text control.
    uint32_t presses;
    const PrDomElement* PR_NULLABLE pressElement;   // compared only: it may be gone
    PrTextUnit unit;
    uint32_t unitLow;
    uint32_t unitHigh;

    // The selection of a document's text that the user's presses, drags and keys make (selection-api): the document
    // whose selection the view last set (held), the range that the view gave that selection, which the selection holds
    // only weakly (held), and the unit that the press selected (`unit`), which a drag keeps whole (held). `selecting`
    // is true from a press that selects until its button is up. Motion between lines keeps the goal of the motion
    // before it while the selection's focus is where that motion left it, at `goalFocus`, which is compared only.
    PrDomDocument* PR_NULLABLE selectionDocument;
    PrDomRange* PR_NULLABLE selectionRange;
    PrDomRange* PR_NULLABLE selectionUnit;
    bool selecting;
    bool hasSelectionGoal;
    float selectionGoal;
    DomBoundary goalFocus;

    PrAppWindow* PR_NULLABLE window; // whose application's clipboard the view reads and writes

    bool typing;                    // true from a keydown that no listener canceled until its text or its release
    bool untyped;                   // true from a keydown whose text is dropped until its release or the next keydown
    bool composing;                 // true during an input method's composition
    bool committing;                // true from the end of a composition until the text that it commits

    // The current wheel sequence (PrLayoutWheelSequence), timed in milliseconds, its target and that target's box,
    // which the sequence keeps, and whether a listener canceled its first wheel, which lets the rest of it be canceled
    // too. The view holds the target.
    PrLayoutWheelSequence wheels;
    PrVec2 wheelPoint;              // the sequence's point in the viewport of its target's document
    PrDomElement* PR_NULLABLE wheelTarget;
    PrLayoutNode wheelBox;
    bool wheelCanceled;

    // What scrolls the documents' containers for the user's wheels and keys (pr/layout_scroller.h), whose links are
    // containers of the view's documents, each by its document as its owner, and the chain of a scroll. Each document's
    // presentation runs its smooth scrolls, which fire its events.
    PrLayoutScroller* scroller;
    RawArray<PrLayoutScrollLink> chain;

    // The fingers on the view, the pan that scrolls by them (pr/app_pan.h), and the links of its scrolls, from the
    // element that the first finger touched outward.
    RawArray<HtmlViewFinger> fingers;
    PrAppPan* pan;
    bool panning;                   // true once the fingers' pointers were canceled for the pan
    RawArray<PrLayoutScrollLink> panChain;

    // The scrollbar that the pointer is over, if `scrollbarOver`, of the scroll container `scrollbarNode` in the
    // document `scrollbarDocument`, which the view holds, and whether the primary button holds its thumb, whose drag
    // the scroller runs (prLayoutScrollerPressScrollbar).
    PrDomDocument* PR_NULLABLE scrollbarDocument;
    PrDomElement* PR_NULLABLE scrollbarElement;     // the container's element, or the root's for the viewport, held
    PrLayoutNode scrollbarNode;
    PrLayoutScrollbarHit scrollbarHit;
    bool scrollbarOver;
    bool thumbDragging;
};

namespace {

PrDomDocument* documentOf(HtmlView* v) {
    return prHtmlWindowDocument(prHtmlPageWindow(v->page));
}

// Lets go of the selection that the view made, which its document keeps until a script or the user changes it.
void dropSelection(HtmlView* v) {
    prDomRangeRelease(v->selectionRange);
    prDomRangeRelease(v->selectionUnit);
    if (v->selectionDocument != nullptr)
        prDomNodeRelease(prDomDocumentAsNode(v->selectionDocument));
    v->selectionRange = nullptr;
    v->selectionUnit = nullptr;
    v->selectionDocument = nullptr;
    v->selecting = false;
    v->hasSelectionGoal = false;
}

void pageBoxOf(void* PR_NULLABLE context, const PrLayoutPageContext* page, PrLayoutPageBox* box);

// Returns the browsing context's presentation, which a navigation replaces along with the document. A new document is
// shown at the next frame.
PrCssPresentation* PR_NULLABLE presentationOf(HtmlView* v) {
    PrCssPresentation* presentation = prHtmlPagePresentation(v->page);
    PrDomDocument* document = documentOf(v);
    if (document != v->presented) {
        dropSelection(v);
        if (document != nullptr)
            prDomNodeRetain(prDomDocumentAsNode(document));
        if (v->presented != nullptr)
            prDomNodeRelease(prDomDocumentAsNode(v->presented));
        v->presented = document;
        v->stale = true;
    }
    return presentation;
}

// Lays the document of `presentation` out as pages if the view is paged and its tree is not paginated, as the tree of a
// document that the view follows to is not (prHtmlViewSetPaged). A document's presentation can take the address of the
// one before it, so the tree says whether it is paginated. What lays the document out calls this first.
void paginate(HtmlView* v, PrCssPresentation* presentation) {
    if (!v->paged || prLayoutTreeIsPaginated(prCssPresentationTree(presentation)))
        return;
    PrLayoutPagination pagination{.box = pageBoxOf, .context = v, .gap = v->pageGap};
    cssPresentationSetPagination(presentation, &pagination);
    v->stale = true;
}

// Writes the box that a paged view's document gives the page `page` (PrLayoutPageBoxFn).
void pageBoxOf(void* PR_NULLABLE context, const PrLayoutPageContext* page, PrLayoutPageBox* box) {
    const HtmlView* v = static_cast<const HtmlView*>(context);
    *box = cssPageBoxesFind(v->pageBoxes, *page, v->initial);
}

// Sets the viewport of the view and of its page.
void setViewport(HtmlView* v, PrVec2 extent) {
    v->extent = extent;
    prHtmlPageSetViewport(v->page, extent);
    v->stale = true;
}

// Finds the browsing contexts whose documents the view presents (HtmlView::pages), and their embeds. A browsing context
// is destroyed in a task (reapDiscarded), so the view finds them again as it is entered from the agent's tasks, and
// holds no context that is gone while it runs.
void findPages(HtmlView* v) {
    v->pages.clear();
    v->embeds.clear();
    v->pages.push(v->page);
    for (uint32_t at = 0; at < v->pages.count; ++at) {
        v->found.clear();
        htmlPageFrames(v->pages.data[at], &v->found);
        v->pages.append(v->found.data, v->found.count);
    }
    v->embeds.push(v->embed);
    for (uint32_t i = 1; i < v->pages.count; ++i)
        v->embeds.push(htmlPageEmbed(v->pages.data[i]));
}

// Returns the presentation of the document that the view shows for `embed`, or null if there is none.
PrCssPresentation* PR_NULLABLE presentationOfEmbed(HtmlView* v, uint64_t embed) {
    for (uint32_t i = 0; i < v->pages.count; ++i) {
        if (v->embeds.data[i] == embed)
            return i == 0 ? presentationOf(v) : prHtmlPagePresentation(v->pages.data[i]);
    }
    return nullptr;
}

// Returns the document that the compositor shows for `embed`, or null if it shows none.
PrDomDocument* PR_NULLABLE shownDocument(const HtmlView* v, uint64_t embed) {
    for (const HtmlViewShown& shown : v->shown) {
        if (shown.embed == embed)
            return shown.document;
    }
    return nullptr;
}

// Moves a container of the window's document or a frame's document by a scroll of the compositor's, from wherever the
// document has since scrolled it. A scroll that the compositor handed over smoothly glides on from where the container
// is heading. A scroll of a document that a navigation has since replaced is dropped.
void applyScroll(void* PR_NULLABLE context, const PrLayoutScroll* scroll) {
    HtmlView* v = static_cast<HtmlView*>(context);
    PrCssPresentation* presentation = presentationOfEmbed(v, scroll->embed);
    if (presentation == nullptr || presentation->document != shownDocument(v, scroll->embed))
        return;
    PrLayoutTree* tree = prCssPresentationTree(presentation);
    if (scroll->node != kPrLayoutNodeNone && !prLayoutNodeIsValid(tree, scroll->node))
        return;
    if (!scroll->smooth) {
        prCssPresentationSetScroll(presentation, scroll->node, prLayoutNodeScroll(tree, scroll->node) + scroll->delta);
        return;
    }
    PrLayoutScrollVec heading = prLayoutNodeScroll(tree, scroll->node);
    prCssPresentationScrollTarget(presentation, scroll->node, &heading);
    cssPresentationScrollTo(presentation, scroll->node, heading + scroll->delta, true);
}

// Moves the documents' containers by the compositor's scrolls since they were last taken. A scroll under the pointer
// hovers again.
void takeScrolls(HtmlView* v) {
    uint32_t taken = prLayoutCompositorTakeScrolls(v->compositor, v->embeds.data, v->embeds.count, applyScroll, v);
    v->hoverDue = v->hoverDue || (v->pointed && taken != v->scrollsTaken);
    v->scrollsTaken = taken;
}

// Returns the presentation of `document`, which is the view's document or the current document of a frame's browsing
// context, or null if it has none or is render-blocked. A frame's presentation is brought up to date first, so that
// input hit tests and scrolls its document as it now is, as a host brings the view's own document up to date before
// input (prHtmlPresentationUpdate).
PrCssPresentation* PR_NULLABLE presentationOfDocument(HtmlView* v, const PrDomDocument* document) {
    if (document == documentOf(v))
        return presentationOf(v);
    PrHtmlPage* page = htmlDocumentPage(document);
    PrCssPresentation* presentation = page != nullptr ? prHtmlPagePresentation(page) : nullptr;
    if (presentation == nullptr || prHtmlPageIsRenderBlocked(page))
        return nullptr;
    cssPresentationFlush(presentation);
    return presentation;
}

// What a point of the viewport lands on: the deepest element whose box is topmost there, or a text node's parent, in
// the innermost document that the point reaches through the frames over it, and the point in that document's viewport.
// Over the canvas, past the boxes of a document's elements, it is that document's root. The element is null only for a
// document with no root.
struct ViewHit {
    PrDomElement* PR_NULLABLE element;
    PrVec2 point;
    bool text;                      // true if the point hits text, whose parent is `element`

    // The presentation of the element's document, or null if it has none.
    PrCssPresentation* PR_NULLABLE presentation;
};

// Hit tests a point of the viewport. A point in the content box of a frame whose document the view presents goes on
// into that document.
ViewHit hitAt(HtmlView* v, PrVec2 point) {
    ViewHit hit{nullptr, point, false, nullptr};
    PrDomDocument* document = documentOf(v);
    for (PrCssPresentation* presentation = presentationOf(v); presentation != nullptr;) {
        hit.presentation = presentation;
        PrDomNode* node = prCssPresentationHitTest(presentation, prLayoutVecFromPx(hit.point));
        PrDomElement* element = node != nullptr ? prDomElementQuery(prDomNodeAsEventTarget(node)) : nullptr;
        hit.text = node != nullptr && element == nullptr;
        hit.element = hit.text ? prDomNodeParentElement(node) : element;
        if (hit.element == nullptr)
            hit.element = prDomDocumentElement(document);
        PrHtmlWindow* window = hit.element != nullptr ? htmlFrameWindow(hit.element) : nullptr;
        PrCssPresentation* inner = window != nullptr ? presentationOfDocument(v, prHtmlWindowDocument(window)) : nullptr;
        if (inner == nullptr)
            break;
        // The frame's document fills its content box, through whatever transforms the frame is under.
        PrLayoutTree* tree = prCssPresentationTree(presentation);
        PrLayoutNode box = prCssPresentationLayoutNode(presentation, prDomElementAsNode(hit.element));
        PrLayoutVec local{};
        if (box == kPrLayoutNodeNone || !prLayoutNodeLocalPoint(tree, box, prLayoutVecFromPx(hit.point), &local))
            break;
        PrRect content = prLayoutRectToPx(prLayoutNodeReplacedContent(tree, box));
        PrVec2 at = prLayoutVecToPx(local);
        if (at.x < content.left || at.x >= content.right || at.y < content.top || at.y >= content.bottom)
            break;
        hit.point = PrVec2{at.x - content.left, at.y - content.top};
        presentation = inner;
        document = prHtmlWindowDocument(window);
    }
    if (hit.element == nullptr)
        hit.element = prDomDocumentElement(document);
    return hit;
}

// Designates `element` with `set`, which is prHtmlDocumentSetHover or prHtmlDocumentSetActive, in its own document, and
// in each document around it the frame that holds that document, as html/#selector-hover has a frame match when the
// element in it does. Every other document that the view presents designates nothing.
void designate(HtmlView* v, PrDomElement* PR_NULLABLE element, void (*set)(PrDomDocument*, PrDomElement*)) {
    auto designated = [&](const PrDomDocument* document) {
        for (PrDomElement* at = element; at != nullptr; at = htmlFrameContainer(at->document)) {
            if (at->document == document)
                return at;
        }
        return static_cast<PrDomElement*>(nullptr);
    };
    for (PrHtmlPage* page : v->pages) {
        PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(page));
        set(document, designated(document));
    }
    // A frame that the view has not found since it loaded is designated along the element's own chain.
    for (PrDomElement* at = element; at != nullptr; at = htmlFrameContainer(at->document))
        set(at->document, at);
}

// Returns the cursor of a predefined keyword of the cursor property other than auto (css-ui-4/#cursor).
PrAppCursor cursorFromKeyword(PrCssKeyword keyword) {
    switch (keyword) {
        case PrCssKeyword_None: return PrAppCursor_None;
        case PrCssKeyword_ContextMenu: return PrAppCursor_ContextMenu;
        case PrCssKeyword_Help: return PrAppCursor_Help;
        case PrCssKeyword_Pointer: return PrAppCursor_Hand;
        case PrCssKeyword_Progress: return PrAppCursor_Progress;
        case PrCssKeyword_Wait: return PrAppCursor_Wait;
        case PrCssKeyword_Cell: return PrAppCursor_Cell;
        case PrCssKeyword_Crosshair: return PrAppCursor_Crosshair;
        case PrCssKeyword_Text: return PrAppCursor_Text;
        case PrCssKeyword_VerticalText: return PrAppCursor_VerticalText;
        case PrCssKeyword_Alias: return PrAppCursor_Alias;
        case PrCssKeyword_Copy: return PrAppCursor_Copy;
        case PrCssKeyword_Move: return PrAppCursor_Move;
        case PrCssKeyword_NoDrop: return PrAppCursor_NoDrop;
        case PrCssKeyword_NotAllowed: return PrAppCursor_NotAllowed;
        case PrCssKeyword_Grab: return PrAppCursor_Grab;
        case PrCssKeyword_Grabbing: return PrAppCursor_Grabbing;
        case PrCssKeyword_NResize: return PrAppCursor_ResizeN;
        case PrCssKeyword_EResize: return PrAppCursor_ResizeE;
        case PrCssKeyword_SResize: return PrAppCursor_ResizeS;
        case PrCssKeyword_WResize: return PrAppCursor_ResizeW;
        case PrCssKeyword_NeResize: return PrAppCursor_ResizeNE;
        case PrCssKeyword_NwResize: return PrAppCursor_ResizeNW;
        case PrCssKeyword_SeResize: return PrAppCursor_ResizeSE;
        case PrCssKeyword_SwResize: return PrAppCursor_ResizeSW;
        case PrCssKeyword_EwResize: return PrAppCursor_ResizeX;
        case PrCssKeyword_NsResize: return PrAppCursor_ResizeY;
        case PrCssKeyword_NeswResize: return PrAppCursor_ResizeNESW;
        case PrCssKeyword_NwseResize: return PrAppCursor_ResizeNWSE;
        case PrCssKeyword_ColResize: return PrAppCursor_ResizeColumn;
        case PrCssKeyword_RowResize: return PrAppCursor_ResizeRow;
        case PrCssKeyword_AllScroll: return PrAppCursor_AllScroll;
        case PrCssKeyword_ZoomIn: return PrAppCursor_ZoomIn;
        case PrCssKeyword_ZoomOut: return PrAppCursor_ZoomOut;
        default: return PrAppCursor_Arrow;
    }
}

// Returns the predefined keyword that ends a computed value of the cursor property. The view shows no cursor images, so
// the keyword is the cursor, as it is when none of the images loads.
PrCssKeyword cursorKeyword(CssValueRun value) {
    PrCssKeyword keyword = PrCssKeyword_Auto;
    for (uint32_t i = 0; i < value.count; i += value.values[i].next) {
        if (value.values[i].kind == PrCssValueKind_Keyword)
            keyword = cssValueKeyword(&value.values[i]);
    }
    return keyword;
}

// Returns true if an element whose box is hit is part of a widget other than a text control, such as a button's label.
// The text of such a widget is not selectable as a document's text is.
bool inWidget(const PrCssPresentation* presentation, const PrDomElement* element) {
    for (const PrDomNode* at = element; at != nullptr; at = domShadowIncludingParent(at)) {
        const PrDomElement* ancestor = domElementFromNode(at);
        const CssComputedStyle* style = ancestor != nullptr ? cssPresentationStyle(presentation, ancestor) : nullptr;
        if (style != nullptr && style->appearance != CssAppearance_None)
            return true;
    }
    return false;
}

// Returns true if the element is editable, or is in the shadow tree of a text control.
bool inEditable(const PrDomElement* element) {
    for (const PrDomNode* at = element; at != nullptr; at = domShadowIncludingParent(at)) {
        const PrDomElement* ancestor = domElementFromNode(at);
        if (ancestor != nullptr && ancestor->space == PrDomNamespace_Html && domElementReadWrite(ancestor))
            return true;
    }
    return false;
}

// Returns the cursor that `hit` shows, as prHtmlViewOutput describes. The text cursor is vertical in a vertical writing
// mode.
PrAppCursor cursorOf(const ViewHit& hit) {
    if (hit.element == nullptr || hit.presentation == nullptr)
        return PrAppCursor_Arrow;
    const CssComputedStyle* style = cssPresentationStyle(hit.presentation, hit.element);
    if (style == nullptr)
        return PrAppCursor_Arrow;
    PrCssKeyword keyword = cursorKeyword(cssComputedValue(style, PrCssProperty_Cursor));
    if (keyword != PrCssKeyword_Auto)
        return cursorFromKeyword(keyword);
    bool text = hit.text && cssPresentationSelectable(hit.presentation, hit.element) &&
        !inWidget(hit.presentation, hit.element);
    if (!text && !inEditable(hit.element))
        return PrAppCursor_Arrow;
    switch (cssComputedFirstKeyword(style, PrCssProperty_WritingMode)) {
        case PrCssKeyword_VerticalRl:
        case PrCssKeyword_VerticalLr:
        case PrCssKeyword_SidewaysRl:
        case PrCssKeyword_SidewaysLr:
            return PrAppCursor_VerticalText;
        default:
            return PrAppCursor_Text;
    }
}

bool fireMouse(HtmlView* v, PrStringView type, PrDomElement* element, PrVec2 point, const PrAppEvent* event,
    PrDomElement* PR_NULLABLE related = nullptr);
HtmlPointer& pointerOf(HtmlView* v, const PrAppEvent* event);
void processCapture(HtmlView* v, HtmlPointer& pointer, const PrAppEvent* event);
void movePointer(HtmlView* v, HtmlPointer& pointer, PrDomElement* PR_NULLABLE to, PrVec2 point, const PrAppEvent* event);
void moveMouse(HtmlView* v, PrDomElement* PR_NULLABLE to, PrVec2 point, const PrAppEvent* event);
PrDomElement* PR_NULLABLE boundaryElement(PrDomNode* PR_NULLABLE node);
bool firePointer(const HtmlPointer& pointer, PrStringView type, PrDomNode* target, PrVec2 point,
    const PrAppEvent* event, int16_t button, PrDomElement* PR_NULLABLE related, int32_t detail);

// Hovers the element under the pointer and takes its cursor. If the hovered element changes, the pointer's boundary
// events fire, then those of the legacy mouse. A move fires one pointermove and then one mousemove for all moves since
// the last hover, which coalesces them per frame (pointerevents4/#mapping-for-devices-that-support-hover). A captured
// pointer's events go to its capture target, which is the only element it enters.
void hover(HtmlView* v) {
    v->hoverDue = false;
    bool moved = v->moved;
    v->moved = false;
    ViewHit hit = hitAt(v, v->pointer);
    // The pointer on a scrollbar, or holding its thumb, is over the scrollbar's element, and nothing beneath it.
    bool scrollbar = (v->scrollbarOver || v->thumbDragging) && v->scrollbarElement != nullptr;
    v->cursor = scrollbar ? PrAppCursor_Arrow : cursorOf(hit);
    PrDomElement* element = scrollbar ? v->scrollbarElement : hit.element;
    // The events of a move carry its time, and those of a document that moved under the pointer the time of the hover.
    PrAppEvent move = v->lastMove;
    if (!moved)
        move.time = prClockNow(prHtmlPageClock(v->page));
    HtmlPointer& pointer = pointerOf(v, &move);
    if (moved)
        processCapture(v, pointer, &move);
    PrDomNode* captured = pointer.captureTarget;
    PrDomElement* target = captured != nullptr ? boundaryElement(captured) : element;
    if (target != nullptr)
        domNodeHold(prDomElementAsNode(target));
    movePointer(v, pointer, target, hit.point, &move);
    if (pointer.primary)
        moveMouse(v, target, hit.point, &move);
    PrDomNode* moveTarget = captured != nullptr ? captured : target != nullptr ? prDomElementAsNode(target) : nullptr;
    if (moved && moveTarget != nullptr && prDomNodeIsConnected(moveTarget)) {
        firePointer(pointer, "pointermove", moveTarget, hit.point, &move, -1, nullptr, 0);
        if (pointer.primary && !pointer.preventMouse && target != nullptr && domIsConnected(target))
            fireMouse(v, "mousemove", target, hit.point, &move);
    }
    if (target != nullptr)
        domNodeUnhold(prDomElementAsNode(target));
}

// Returns where a wheel of `phase` falls in its sequence (PrLayoutWheelPhase).
PrLayoutWheelPhase wheelPhaseOf(PrAppScrollPhase phase) {
    switch (phase) {
        case PrAppScrollPhase_Begin: return PrLayoutWheelPhase_Begin;
        case PrAppScrollPhase_None: return PrLayoutWheelPhase_Unknown;
        default: return PrLayoutWheelPhase_Continue;
    }
}

// Returns the presentation of the view's document whose address is `owner`, the owner of a link of the view's scrolls:
// the view's document, or the current document of one of its frames. Returns null for any other, as a document that is
// gone is.
PrCssPresentation* PR_NULLABLE presentationOfOwner(HtmlView* v, uint64_t owner) {
    for (PrHtmlPage* page : v->pages) {
        PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(page));
        if (document != nullptr && uint64_t(uintptr_t(document)) == owner)
            return presentationOfDocument(v, document);
    }
    return nullptr;
}

// Returns the presentation of the view's document that holds the link, if the link's box is still in its tree or is the
// viewport. A link can outlive its box, as the latch of a wheel sequence over a container that a script removes does.
PrCssPresentation* PR_NULLABLE presentationOfLink(HtmlView* v, PrLayoutScrollLink link) {
    PrCssPresentation* presentation = presentationOfOwner(v, link.owner);
    if (presentation == nullptr || link.node == kPrLayoutNodeNone ||
            prLayoutNodeIsValid(prCssPresentationTree(presentation), link.node))
        return presentation;
    return nullptr;
}

// Describes a scroll container of one of the view's documents (PrLayoutScrollerHost::describe).
bool describeLink(void* PR_NULLABLE context, PrLayoutScrollLink link, PrLayoutScrollLinkInfo* out) {
    PrCssPresentation* presentation = presentationOfLink(static_cast<HtmlView*>(context), link);
    PrLayoutScrollInfo info{};
    if (presentation == nullptr || !prLayoutNodeScrollInfo(prCssPresentationTree(presentation), link.node, &info) ||
            !info.scrollContainer)
        return false;
    *out = PrLayoutScrollLinkInfo{
        .kind = PrLayoutScrollLinkKind_Container,
        .userAxes = info.userAxes,
        .chainAxes = info.chainAxes,
        .offset = info.offset,
        .range = info.range,
        .port = info.portExtent,
    };
    return true;
}

// Moves a scroll container of one of the view's documents at once, as the user's scroll, which stops its smooth scroll.
void moveLink(void* PR_NULLABLE context, PrLayoutScrollLink link, PrLayoutScrollVec offset) {
    if (PrCssPresentation* presentation = presentationOfLink(static_cast<HtmlView*>(context), link))
        cssPresentationScrollTo(presentation, link.node, offset, false);
}

// Has a document's presentation scroll a container of it smoothly, as it fires the scroll's events.
void glideLink(void* PR_NULLABLE context, PrLayoutScrollLink link, PrLayoutScrollVec offset) {
    if (PrCssPresentation* presentation = presentationOfLink(static_cast<HtmlView*>(context), link))
        cssPresentationScrollTo(presentation, link.node, offset, true);
}

// Writes where a container of one of the view's documents is heading, as its presentation scrolls it.
void headingOfLink(void* PR_NULLABLE context, PrLayoutScrollLink link, PrLayoutScrollVec* out) {
    if (PrCssPresentation* presentation = presentationOfLink(static_cast<HtmlView*>(context), link))
        prCssPresentationScrollTarget(presentation, link.node, out);
}

// Sets the view's chain to the scroll containers that a user's scroll from the box of `element` passes through: from
// the box out to its document's viewport, then from the box of the frame that holds the document outward, and so on.
void chainFrom(HtmlView* v, PrDomElement* PR_NULLABLE element) {
    v->chain.clear();
    for (PrDomElement* at = element; at != nullptr; at = htmlFrameContainer(at->document)) {
        PrCssPresentation* presentation = presentationOfDocument(v, at->document);
        if (presentation == nullptr)
            return;
        PrLayoutTree* tree = prCssPresentationTree(presentation);
        uint64_t owner = uint64_t(uintptr_t(at->document));
        PrLayoutNode node = prCssPresentationLayoutNode(presentation, prDomElementAsNode(at));
        PrLayoutScrollInfo info{};
        if (node != kPrLayoutNodeNone && !(prLayoutNodeScrollInfo(tree, node, &info) && info.scrollContainer))
            node = prLayoutNodeScrollContainer(tree, node);
        for (;;) {
            v->chain.push(PrLayoutScrollLink{.owner = owner, .node = node});
            if (node == kPrLayoutNodeNone)
                break;
            node = prLayoutNodeScrollContainer(tree, node);
        }
    }
}

// Scrolls by a user's wheel from the box of its target outward, across the documents of the view's frames
// (prLayoutScrollerWheel), smoothly if `smooth`. Returns true if a container moved or started to move.
bool scrollWheel(HtmlView* v, PrDomElement* target, PrVec2 delta, const PrAppEvent* event, bool smooth) {
    chainFrom(v, target);
    PrLayoutScrolled scrolled = prLayoutScrollerWheel(v->scroller, v->chain.data, v->chain.count,
        prLayoutVecFromPx(event->scroll.position), prLayoutVecFromPx(delta), wheelPhaseOf(event->scroll.phase),
        smooth ? PrLayoutScrollerFlag_Smooth : 0, event->time);
    return scrolled.moved;
}

// Returns the ways of a touch-action value (pointerevents4/#the-touch-action-css-property) that a finger may pan.
PrAppPanFlags pansOf(CssValueRun value) {
    PrAppPanFlags pans = 0;
    for (uint32_t i = 0; i < value.count; i += value.values[i].next) {
        if (value.values[i].kind != PrCssValueKind_Keyword)
            continue;
        switch (cssValueKeyword(&value.values[i])) {
            case PrCssKeyword_Auto:
            case PrCssKeyword_Manipulation: pans |= PrAppPanFlag_Any; break;
            case PrCssKeyword_PanX: pans |= PrAppPanFlag_X; break;
            case PrCssKeyword_PanY: pans |= PrAppPanFlag_Y; break;
            case PrCssKeyword_PanLeft: pans |= PrAppPanFlag_Left; break;
            case PrCssKeyword_PanRight: pans |= PrAppPanFlag_Right; break;
            case PrCssKeyword_PanUp: pans |= PrAppPanFlag_Up; break;
            case PrCssKeyword_PanDown: pans |= PrAppPanFlag_Down; break;
            default: break;
        }
    }
    return pans;
}

// Returns true if `element` is replaced by content of its own, whatever its display.
bool isReplaced(const PrDomElement* element) {
    constexpr PrDomTag kTags[] = {
        PrDomTag_Img, PrDomTag_Video, PrDomTag_Audio, PrDomTag_Canvas, PrDomTag_Iframe,
        PrDomTag_Embed, PrDomTag_Object, PrDomTag_Input,
    };
    for (PrDomTag tag : kTags) {
        if (domIsHtml(element, tag))
            return true;
    }
    return prDomElementNamespace(element) == PrDomNamespace_Svg;
}

// Returns true if touch-action applies to an element of `style`: to all but inline boxes that are not replaced, and the
// rows, row groups, columns and column groups of a table.
bool takesTouchAction(const PrDomElement* element, const CssComputedStyle* style) {
    switch (cssComputedFirstKeyword(style, PrCssProperty_Display)) {
        case PrCssKeyword_Inline: return isReplaced(element);
        case PrCssKeyword_Contents:
        case PrCssKeyword_TableRow:
        case PrCssKeyword_TableRowGroup:
        case PrCssKeyword_TableHeaderGroup:
        case PrCssKeyword_TableFooterGroup:
        case PrCssKeyword_TableColumn:
        case PrCssKeyword_TableColumnGroup: return false;
        default: return true;
    }
}

// Sets the pan's chain to that of a scroll from `element` if `first`, and returns the ways that a finger on it may pan:
// along each axis that a scroll container of the chain can scroll, as the touch-action of the element and of each
// element out to that container allows (pointerevents4/#determining-supported-direct-manipulation-behavior).
PrAppPanFlags panFlagsAt(HtmlView* v, PrDomElement* element, bool first) {
    chainFrom(v, element);
    if (first) {
        v->panChain.clear();
        v->panChain.append(v->chain.data, v->chain.count);
    }
    PrAppPanFlags allowed = PrAppPanFlag_Any;
    PrAppPanFlags pans = 0;
    PrAppPanFlags undecided = PrAppPanFlag_Any;
    uint32_t link = 0;
    // Takes the axes that the link's container scrolls.
    auto scrolls = [&](PrLayoutScrollLink at) {
        PrLayoutScrollLinkInfo info{};
        if (!describeLink(v, at, &info))
            return;
        bool x = (info.userAxes & PrLayoutScrollFlag_X) != 0 && info.range.left < info.range.right;
        bool y = (info.userAxes & PrLayoutScrollFlag_Y) != 0 && info.range.top < info.range.bottom;
        PrAppPanFlags axes = PrAppPanFlags((x ? PrAppPanFlag_X : 0) | (y ? PrAppPanFlag_Y : 0)) & undecided;
        pans |= axes & allowed;
        undecided &= PrAppPanFlags(~axes);
    };
    for (PrDomElement* container = element; container != nullptr; container = htmlFrameContainer(container->document)) {
        PrCssPresentation* presentation = presentationOfDocument(v, container->document);
        if (presentation == nullptr)
            break;
        uint64_t owner = uint64_t(uintptr_t(container->document));
        for (PrDomNode* n = prDomElementAsNode(container); n != nullptr; n = domFlatParent(n)) {
            PrDomElement* at = domElementFromNode(n);
            const CssComputedStyle* style = at != nullptr ? cssPresentationStyle(presentation, at) : nullptr;
            if (style != nullptr && takesTouchAction(at, style))
                allowed &= pansOf(cssComputedValue(style, PrCssProperty_TouchAction));
            PrLayoutNode node = prCssPresentationLayoutNode(presentation, n);
            bool linked = link < v->chain.count && v->chain.data[link].owner == owner &&
                v->chain.data[link].node == node && node != kPrLayoutNodeNone;
            if (linked)
                scrolls(v->chain.data[link++]);
        }
        // The viewport's link ends the document's.
        while (link < v->chain.count && v->chain.data[link].owner == owner)
            scrolls(v->chain.data[link++]);
    }
    return pans;
}

// Scrolls by an event that the pan wrote. A coast ends as it moves nothing though it has a distance to go, as at the
// end of what it scrolls.
void scrollByPan(HtmlView* v, const PrAppEvent* event) {
    PrLayoutVec delta = prLayoutVecFromPx(event->scroll.delta);
    PrLayoutScrolled scrolled = prLayoutScrollerWheel(v->scroller, v->panChain.data, v->panChain.count,
        prLayoutVecFromPx(event->scroll.position), delta, wheelPhaseOf(event->scroll.phase), 0, event->time);
    if (!scrolled.moved && (delta.x.raw != 0 || delta.y.raw != 0))
        prAppPanStop(v->pan);
}

// Scrolls as far as the content coasts by the time of the rendering update.
void coast(HtmlView* v) {
    PrAppEvent event{};
    if (prAppPanCoasts(v->pan) && prAppPanCoast(v->pan, v->frameStarted, &event))
        scrollByPan(v, &event);
}

// Returns the bit in MouseEvent's buttons for a button numbered as in MouseEvent's button. The two numberings swap the
// secondary and the auxiliary buttons.
uint16_t buttonBit(int16_t button) {
    uint32_t bit = button == 1 ? 2 : button == 2 ? 1 : uint32_t(button);
    return uint16_t(1u << (bit & 15));
}

// Returns the modifiers of an app's event as the DOM names them.
PrDomModifiers modifiersOf(PrAppModifierFlags flags) {
    struct Modifier {
        PrAppModifierFlags app;
        PrDomModifiers dom;
    };
    constexpr Modifier kModifiers[] = {
        {PrAppModifierFlag_Shift, PrDomModifier_Shift}, {PrAppModifierFlag_Control, PrDomModifier_Control},
        {PrAppModifierFlag_Alt, PrDomModifier_Alt},     {PrAppModifierFlag_Super, PrDomModifier_Meta},
        {PrAppModifierFlag_CapsLock, PrDomModifier_CapsLock},
    };
    PrDomModifiers modifiers = 0;
    for (const Modifier& modifier : kModifiers) {
        if ((flags & modifier.app) != 0)
            modifiers = PrDomModifiers(modifiers | modifier.dom);
    }
    return modifiers;
}

// Returns an app's button as MouseEvent numbers it. An app numbers the secondary button 1 and the auxiliary button 2,
// and MouseEvent the other way around.
int16_t mouseButtonOf(uint8_t button) {
    return int16_t(button == 1 ? 2 : button == 2 ? 1 : button);
}

// Drops the view's hold on the pressed element.
void release(HtmlView* v) {
    if (v->pressed != nullptr)
        domNodeUnhold(prDomElementAsNode(v->pressed));
    v->pressed = nullptr;
}

// Returns the id that the compositor knows `document` by: the view's embed for the view's document, and its frame's
// embed for the document of a frame.
uint64_t embedOfDocument(const HtmlView* v, const PrDomDocument* document) {
    PrHtmlPage* page = htmlDocumentPage(document);
    for (uint32_t i = 0; i < v->pages.count; ++i) {
        if (v->pages.data[i] == page)
            return v->embeds.data[i];
    }
    return v->embed;
}

// Tells the compositor where the pointer is on the scrollbars of the document of the scrollbar that it is on.
void noteScrollbarPointer(HtmlView* v) {
    if (v->scrollbarDocument == nullptr)
        return;
    bool on = v->scrollbarOver || v->thumbDragging;
    PrLayoutScrollFlags axis = on ? v->scrollbarHit.axis : PrLayoutScrollFlags(0);
    PrLayoutScrollFlags thumb = v->scrollbarHit.part == PrLayoutScrollbarPart_Thumb ? axis : PrLayoutScrollFlags(0);
    prLayoutCompositorNoteScrollbarPointer(v->compositor, embedOfDocument(v, v->scrollbarDocument),
        on ? v->scrollbarNode : kPrLayoutNodeNone, v->scrollbarOver ? axis : PrLayoutScrollFlags(0),
        v->scrollbarOver ? thumb : PrLayoutScrollFlags(0), v->thumbDragging ? axis : PrLayoutScrollFlags(0));
}

// Finds the scrollbar under the pointer at `point`, unless a thumb is held, among those that show: of the scroll
// containers from the element under the point outward, and then of its document's viewport. Tells the compositor of the
// document that the pointer leaves, and of the one that it is on.
void hoverScrollbar(HtmlView* v, PrVec2 point) {
    if (v->thumbDragging)
        return;
    ViewHit hit = hitAt(v, point);
    PrCssPresentation* presentation = hit.presentation != nullptr ? hit.presentation : presentationOf(v);
    PrDomDocument* document = hit.element != nullptr ? hit.element->document : documentOf(v);
    PrLayoutNode found = kPrLayoutNodeNone;
    PrDomElement* owner = nullptr;
    PrLayoutScrollbarHit at{};
    bool over = false;
    if (presentation != nullptr) {
        PrLayoutTree* tree = prCssPresentationTree(presentation);
        uint64_t embed = document != nullptr ? embedOfDocument(v, document) : v->embed;
        PrLayoutVec p = prLayoutVecFromPx(hit.point);
        auto test = [&](PrLayoutNode node) {
            return prLayoutCompositorScrollbarShows(v->compositor, embed, node) && prLayoutNodeScrollbarHit(tree, node, p, &at);
        };
        for (PrDomNode* n = hit.element != nullptr ? prDomElementAsNode(hit.element) : nullptr; n != nullptr && !over;
                n = prDomNodeParentNode(n)) {
            PrLayoutNode node = prCssPresentationLayoutNode(presentation, n);
            if (node != kPrLayoutNodeNone && test(node)) {
                found = node;
                owner = prDomElementQuery(prDomNodeAsEventTarget(n));
                over = true;
            }
        }
        if (!over && document != nullptr && test(kPrLayoutNodeNone)) {
            owner = domDocumentElement(document);
            over = true;
        }
    }
    bool same = over && v->scrollbarOver && document == v->scrollbarDocument && found == v->scrollbarNode &&
        at.axis == v->scrollbarHit.axis && at.part == v->scrollbarHit.part;
    if (same || (!over && !v->scrollbarOver))
        return;
    // The document that the pointer leaves learns that it is on none of its scrollbars.
    if (v->scrollbarDocument != nullptr && (!over || document != v->scrollbarDocument)) {
        v->scrollbarOver = false;
        noteScrollbarPointer(v);
        prDomNodeRelease(prDomDocumentAsNode(v->scrollbarDocument));
        v->scrollbarDocument = nullptr;
        if (v->scrollbarElement != nullptr)
            domNodeUnhold(prDomElementAsNode(v->scrollbarElement));
        v->scrollbarElement = nullptr;
    }
    v->scrollbarOver = over;
    if (!over)
        return;
    if (v->scrollbarDocument == nullptr && document != nullptr) {
        v->scrollbarDocument = document;
        prDomNodeRetain(prDomDocumentAsNode(document));
    }
    v->scrollbarNode = found;
    v->scrollbarHit = at;
    if (owner != v->scrollbarElement) {
        if (owner != nullptr)
            domNodeHold(prDomElementAsNode(owner));
        if (v->scrollbarElement != nullptr)
            domNodeUnhold(prDomElementAsNode(v->scrollbarElement));
        v->scrollbarElement = owner;
    }
    noteScrollbarPointer(v);
}

// Presses the scrollbar under the pointer and holds its thumb for a drag, which the scroller runs. A press on the track
// first moves the thumb's center to the pointer. Returns false if the pointer is on no scrollbar.
bool pressScrollbar(HtmlView* v, PrVec2 point, PrClockTime time) {
    hoverScrollbar(v, point);
    if (!v->scrollbarOver)
        return false;
    PrLayoutScrollLink link{.owner = uint64_t(uintptr_t(v->scrollbarDocument)), .node = v->scrollbarNode};
    if (prLayoutScrollerPressScrollbar(v->scroller, link, &v->scrollbarHit, point, time)) {
        v->scrollbarHit.part = PrLayoutScrollbarPart_Thumb;
        v->thumbDragging = true;
        noteScrollbarPointer(v);
    }
    return true;
}

// Moves the held thumb with the pointer at `point`.
void dragThumb(HtmlView* v, PrVec2 point, PrClockTime time) {
    prLayoutScrollerDragScrollbar(v->scroller, point, time);
}

// Lets go of the held thumb.
void releaseThumb(HtmlView* v, PrVec2 point) {
    prLayoutScrollerReleaseScrollbar(v->scroller);
    v->thumbDragging = false;
    noteScrollbarPointer(v);
    hoverScrollbar(v, point);
}

// Drops the view's hold on the document of the scrollbar under the pointer.
void endScrollbar(HtmlView* v) {
    if (v->scrollbarDocument != nullptr)
        prDomNodeRelease(prDomDocumentAsNode(v->scrollbarDocument));
    v->scrollbarDocument = nullptr;
    if (v->scrollbarElement != nullptr)
        domNodeUnhold(prDomElementAsNode(v->scrollbarElement));
    v->scrollbarElement = nullptr;
    v->scrollbarOver = false;
    v->thumbDragging = false;
    prLayoutScrollerReleaseScrollbar(v->scroller);
}

void endWheel(HtmlView* v) {
    if (v->wheelTarget != nullptr)
        domNodeUnhold(prDomElementAsNode(v->wheelTarget));
    v->wheelTarget = nullptr;
}

// Drops the view's hold on the element that Space pressed.
void releaseSpaced(HtmlView* v) {
    if (v->spaced != nullptr)
        domNodeUnhold(prDomElementAsNode(v->spaced));
    v->spaced = nullptr;
}

// Dispatches `event` at `target` as an event that the engine fires, which is trusted. Returns true if no listener
// canceled it.
bool dispatchTrusted(PrDomEventTarget* target, PrDomEvent* event) {
    event->trusted = true;
    return domEventDispatch(target, event);
}

// Returns the init of an event that input at `time` fires at `target`: one that bubbles, can be canceled if
// `cancelable`, and crosses shadow boundaries, with the window of the target's document as its view.
PrDomUiEventInit inputInit(const PrDomElement* target, bool cancelable, PrClockTime time) {
    PrDomUiEventInit init = prDomUiEventInitDefault();
    init.event.timeStamp = time;
    init.event.bubbles = true;
    init.event.cancelable = cancelable;
    init.event.composed = true;
    init.view = target->document->global;
    return init;
}

// Records the user's interaction with the document of `element`, before the activation triggering input event fires
// (html/#activation-triggering-input-event).
void notifyActivation(const PrDomElement* element) {
    PrHtmlWindow* window = prHtmlDocumentDefaultView(element->document);
    if (window != nullptr)
        prHtmlWindowNotifyUserActivation(window);
}

PrLayoutNode boxOf(HtmlView* v, PrDomElement* element);

// Returns the place where a mouse event at `point`, in the viewport of the document of `element`, occurred, with its
// offset and layer coordinates unresolved (prHtmlMouseEventResolvePlace).
PrDomMousePlace placeOf(const PrDomElement* element, PrVec2 point) {
    PrHtmlWindow* window = prHtmlDocumentDefaultView(element->document);
    PrDomMousePlace place{.pageX = double(point.x), .pageY = double(point.y)};
    if (window != nullptr) {
        place.pageX += prHtmlWindowScrollX(window);
        place.pageY += prHtmlWindowScrollY(window);
    }
    place.offsetX = place.layerX = place.pageX;
    place.offsetY = place.layerY = place.pageY;
    return place;
}

// Resolves the offset and layer coordinates of `place`, where a mouse event at `point`, in the viewport of the document
// of `element`, occurred. They are relative to the element's box, or to the nearest ancestor box if the element has
// none, such as an element inside an outer svg element. Unlike cssom-view-1/#dom-mouseevent-offsetx, the engine maps
// the offset through the transforms that apply to the box. A point inside a transformed box then has an offset within
// its padding box.
void resolvePlace(PrDomElement* element, PrVec2 point, PrDomMousePlace* place) {
    place->resolved = true;
    PrHtmlPage* page = htmlDocumentPage(element->document);
    PrCssPresentation* presentation = page != nullptr ? prHtmlPagePresentation(page) : nullptr;
    if (presentation == nullptr || prHtmlPageIsRenderBlocked(page))
        return;
    cssPresentationFlush(presentation);
    PrLayoutNode box = kPrLayoutNodeNone;
    for (PrDomElement* at = element; at != nullptr && box == kPrLayoutNodeNone;
            at = prDomNodeParentElement(prDomElementAsNode(at)))
        box = prCssPresentationLayoutNode(presentation, prDomElementAsNode(at));
    if (box == kPrLayoutNodeNone)
        return;
    PrLayoutTree* tree = prCssPresentationTree(presentation);
    PrLayoutVec local{};
    if (prLayoutNodeLocalPoint(tree, box, prLayoutVecFromPx(point), &local)) {
        place->offsetX = prLayoutUnitToPxDouble(local.x - prLayoutNodeBorderWidth(tree, box, PrRectSide_Left));
        place->offsetY = prLayoutUnitToPxDouble(local.y - prLayoutNodeBorderWidth(tree, box, PrRectSide_Top));
    }
    PrLayoutNode layer = prLayoutNodeStackingAncestor(tree, box);
    if (layer != kPrLayoutNodeNone) {
        PrLayoutRect bounds = prLayoutNodeBounds(tree, layer, PrLayoutCoordinates_Viewport);
        place->layerX = double(point.x) - prLayoutUnitToPxDouble(bounds.left);
        place->layerY = double(point.y) - prLayoutUnitToPxDouble(bounds.top);
    }
}

// Fires a MouseEvent of `type` at `element` for the pointer's action, at `point` in the viewport of the element's
// document.
bool fireMouse(HtmlView* v, PrStringView type, PrDomElement* element, PrVec2 point, const PrAppEvent* event,
        PrDomElement* PR_NULLABLE related) {
    PrDomMouseEventInit init = prDomMouseEventInitDefault();
    init.ui = inputInit(element, true, event->time);
    // mouseenter and mouseleave neither bubble nor cross shadow boundaries, and cannot be canceled.
    if (type == "mouseenter" || type == "mouseleave") {
        init.ui.event.bubbles = false;
        init.ui.event.cancelable = false;
        init.ui.event.composed = false;
    }
    init.relatedTarget = related != nullptr ? prDomNodeAsEventTarget(prDomElementAsNode(related)) : nullptr;
    // Only the events of a button count its presses.
    if (type == "mousedown" || type == "mouseup")
        init.ui.detail = v->presses != 0 ? int32_t(v->presses) : 1;
    init.screenX = double(event->pointer.position.x);
    init.screenY = double(event->pointer.position.y);
    init.clientX = double(point.x);
    init.clientY = double(point.y);
    if (type == "mousemove") {
        init.movementX = double(event->pointer.movement.x);
        init.movementY = double(event->pointer.movement.y);
    }
    init.button = mouseButtonOf(event->pointer.button);
    init.buttons = v->buttons;
    init.modifiers = modifiersOf(event->modifiers);
    PrDomMouseEvent* mouse = prDomMouseEventCreate(type, &init);
    PrDomMousePlace place = placeOf(element, point);
    prDomMouseEventSetPlace(mouse, &place);
    bool proceed = dispatchTrusted(prDomNodeAsEventTarget(prDomElementAsNode(element)), prDomMouseEventAsEvent(mouse));
    prDomEventRelease(prDomMouseEventAsEvent(mouse));
    return proceed;
}

// Returns the pointerId for the host's pointer `hostId` of `type`. The mouse is always 1, which a user agent may
// reserve for it (pointerevents4/#dom-pointerevent-pointerid). Every other pointer gets 2 plus the low 30 bits of the
// host's id.
int32_t pointerIdOf(PrAppPointerType type, uint32_t hostId) {
    return type == PrAppPointerType_Mouse ? 1 : int32_t(hostId & 0x3fffffff) + 2;
}

// Returns the pointerType of a pointer of `type` (pointerevents4/#dom-pointerevent-pointertype).
PrStringView pointerTypeName(PrAppPointerType type) {
    switch (type) {
        case PrAppPointerType_Pen: return "pen";
        case PrAppPointerType_Touch: return "touch";
        default: return "mouse";
    }
}

// Returns true if a pointer of `type` can hover: it has a position while no button is down. A touch has a position only
// while it touches (pointerevents4/#mapping-for-devices-that-do-not-support-hover).
bool hovers(PrAppPointerType type) {
    return type != PrAppPointerType_Touch;
}

// Returns the active pointer of the view's top-level traversable for the host's pointer of `event`, activating it if
// needed. Only the view's event handlers activate and remove pointers, so the pointer stays valid while listeners run.
HtmlPointer& pointerOf(HtmlView* v, const PrAppEvent* event) {
    PrAppPointerType type = event->pointer.type;
    int32_t id = pointerIdOf(type, event->pointer.id);
    return *htmlPointerActivate(v->page, id, event->pointer.id, type, event->pointer.primary);
}

// Fires a PointerEvent of `type` at `target` for the host's `event` of `pointer`, at `point` in the viewport of the
// target's document, and returns true if no listener canceled it
// (pointerevents4/#firing-events-using-the-pointerevent-interface). `button` is the button whose state changed, or -1.
// Whether the event bubbles, can be canceled and is composed depends on its type. `detail` is 0 except for a click. A
// pointermove carries a copy of itself as its only coalesced event, which neither bubbles nor can be canceled.
bool firePointer(const HtmlPointer& pointer, PrStringView type, PrDomNode* target, PrVec2 point,
        const PrAppEvent* event, int16_t button, PrDomElement* PR_NULLABLE related, int32_t detail) {
    bool boundary = type == "pointerenter" || type == "pointerleave";
    bool uncancelable = boundary || type == "pointercancel" || type == "gotpointercapture" ||
        type == "lostpointercapture" || type == "pointerrawupdate";
    PrDomDocument* document = prDomNodeOwnerDocument(target);
    if (document == nullptr)
        document = prDomDocumentQuery(prDomNodeAsEventTarget(target));
    PrDomPointerEventInit init = prDomPointerEventInitDefault();
    PrDomMouseEventInit& mouse = init.mouse;
    mouse.ui = prDomUiEventInitDefault();
    mouse.ui.event.timeStamp = event->time;
    mouse.ui.event.bubbles = !boundary;
    mouse.ui.event.cancelable = !uncancelable;
    mouse.ui.event.composed = !boundary;
    mouse.ui.view = document != nullptr ? document->global : nullptr;
    mouse.ui.detail = detail;
    mouse.relatedTarget = related != nullptr ? prDomNodeAsEventTarget(prDomElementAsNode(related)) : nullptr;
    mouse.screenX = double(event->pointer.position.x);
    mouse.screenY = double(event->pointer.position.y);
    mouse.clientX = double(point.x);
    mouse.clientY = double(point.y);
    if (type == "pointermove") {
        mouse.movementX = double(event->pointer.movement.x);
        mouse.movementY = double(event->pointer.movement.y);
    }
    mouse.button = button;
    mouse.buttons = pointer.buttons;
    mouse.modifiers = modifiersOf(event->modifiers);
    init.pointerId = pointer.id;
    PrVec2 contact = event->pointer.contactSize;
    init.width = contact.x > 0 ? double(contact.x) : 1;
    init.height = contact.y > 0 ? double(contact.y) : 1;
    // A device without pressure reports 0.5 while a button is down, and 0 otherwise.
    init.pressure = event->pointer.pressure > 0 || pointer.buttons == 0 ? event->pointer.pressure : 0.5f;
    if (pointer.buttons == 0 && pointer.type == PrAppPointerType_Mouse)
        init.pressure = 0;
    init.tiltX = int32_t(prF32Round(event->pointer.tilt.x));
    init.tiltY = int32_t(prF32Round(event->pointer.tilt.y));
    init.hasTiltX = init.hasTiltY = true;
    init.twist = int32_t(event->pointer.twist);
    init.pointerType = pointerTypeName(pointer.type);
    init.isPrimary = pointer.primary;
    PrDomPointerEvent* coalesced = nullptr;
    if (type == "pointermove") {
        PrDomPointerEventInit member = init;
        member.mouse.ui.event.bubbles = false;
        member.mouse.ui.event.cancelable = false;
        coalesced = prDomPointerEventCreate(type, &member);
        prDomPointerEventAsEvent(coalesced)->trusted = true;
        init.coalescedEvents = &coalesced;
        init.coalescedCount = 1;
    }
    PrDomPointerEvent* fired = prDomPointerEventCreate(type, &init);
    if (PrDomElement* element = prDomElementQuery(prDomNodeAsEventTarget(target))) {
        PrDomMousePlace place = placeOf(element, point);
        prDomMouseEventSetPlace(prDomMouseEventQuery(prDomPointerEventAsEvent(fired)), &place);
    }
    if (coalesced != nullptr)
        prDomEventRelease(prDomPointerEventAsEvent(coalesced));
    bool proceed = dispatchTrusted(prDomNodeAsEventTarget(target), prDomPointerEventAsEvent(fired));
    prDomEventRelease(prDomPointerEventAsEvent(fired));
    return proceed;
}

// Runs the process pending pointer capture steps for `pointer` (pointerevents4/#process-pending-pointer-capture): fires
// lostpointercapture at the capture that ends and gotpointercapture at the capture that begins, each with the
// attributes of the host's `event`, and puts the pending capture in force. A pending capture whose element has left its
// document is cleared. A capture in force whose element has left its document moves to that document.
void processCapture(HtmlView* v, HtmlPointer& pointer, const PrAppEvent* event) {
    if (pointer.pending != nullptr && !domIsConnected(pointer.pending))
        htmlPointerSetPending(&pointer, nullptr);
    PrDomElement* overridden = pointer.captureTarget != nullptr ? domElementFromNode(pointer.captureTarget) : nullptr;
    if (overridden != nullptr && !domIsConnected(overridden))
        htmlPointerSetCaptureTarget(&pointer, prDomDocumentAsNode(overridden->document));
    PrDomNode* ending = pointer.captureTarget;
    PrDomElement* beginning = pointer.pending;
    PrDomNode* begun = beginning != nullptr ? prDomElementAsNode(beginning) : nullptr;
    if (ending == begun)
        return;
    // The events' listeners may change the capture, so the targets are held while they run.
    if (ending != nullptr)
        domNodeHold(ending);
    if (begun != nullptr)
        domNodeHold(begun);
    if (ending != nullptr)
        firePointer(pointer, "lostpointercapture", ending, v->pointer, event, -1, nullptr, 0);
    if (begun != nullptr)
        firePointer(pointer, "gotpointercapture", begun, v->pointer, event, -1, nullptr, 0);
    htmlPointerSetCaptureTarget(&pointer, pointer.pending);
    if (ending != nullptr)
        domNodeUnhold(ending);
    if (begun != nullptr)
        domNodeUnhold(begun);
}

// The boundary events of a move from one element to another, in the order in which a move fires them.
enum {
    Boundary_Out,
    Boundary_Leave,
    Boundary_Over,
    Boundary_Enter,
};
typedef uint8_t Boundary;

void fireBoundaries(HtmlView* v, PrDomElement* PR_NULLABLE from, PrDomElement* PR_NULLABLE to,
    void (*fire)(HtmlView*, void*, Boundary, PrDomElement*, PrDomElement*), void* context);

// Moves `pointer` from its previous target to `to`, firing its boundary events (pointerout, pointerleave, pointerover
// and pointerenter), and makes `to` its previous target.
void movePointer(HtmlView* v, HtmlPointer& pointer, PrDomElement* PR_NULLABLE to, PrVec2 point, const PrAppEvent* event) {
    if (to == pointer.previous)
        return;
    struct Fired {
        HtmlPointer* pointer;
        PrVec2 point;
        const PrAppEvent* event;
    } fired{&pointer, point, event};
    auto fire = [](HtmlView*, void* context, Boundary kind, PrDomElement* target, PrDomElement* related) {
        constexpr const char* kTypes[] = {"pointerout", "pointerleave", "pointerover", "pointerenter"};
        const Fired& f = *static_cast<const Fired*>(context);
        // A pointer that cannot hover enters as it goes down and leaves as it lifts, so its button is what changed.
        int16_t button = hovers(f.pointer->type) || f.event->kind == PrAppEventKind_PointerMove ? -1 : 0;
        firePointer(*f.pointer, kTypes[kind], prDomElementAsNode(target), f.point, f.event, button, related, 0);
    };
    PrDomElement* from = pointer.previous;
    if (from != nullptr)
        domNodeHold(prDomElementAsNode(from));
    htmlPointerSetPrevious(&pointer, to);
    fireBoundaries(v, from, to, fire, &fired);
    if (from != nullptr)
        domNodeUnhold(prDomElementAsNode(from));
}

// Moves the effective position of the legacy mouse pointer to `to`
// (pointerevents4/#tracking-the-effective-position-of-the-legacy-mouse-pointer), updates the hovered element, and fires
// the mouse's boundary events for the pointer's `event`.
void moveMouse(HtmlView* v, PrDomElement* PR_NULLABLE to, PrVec2 point, const PrAppEvent* event) {
    // An element that left its document while the pointer's own boundary events ran is not entered.
    if (to == v->hovered || (to != nullptr && !domIsConnected(to)))
        return;
    PrDomElement* left = v->hovered;
    v->hovered = to;
    if (to != nullptr)
        domNodeHold(prDomElementAsNode(to));
    designate(v, to, prHtmlDocumentSetHover);
    struct Fired {
        PrVec2 point;
        const PrAppEvent* event;
    } fired{point, event};
    auto fire = [](HtmlView* view, void* context, Boundary kind, PrDomElement* target, PrDomElement* related) {
        constexpr const char* kTypes[] = {"mouseout", "mouseleave", "mouseover", "mouseenter"};
        const Fired* at = static_cast<const Fired*>(context);
        fireMouse(view, kTypes[kind], target, at->point, at->event, related);
    };
    fireBoundaries(v, left, to, fire, &fired);
    if (left != nullptr)
        domNodeUnhold(prDomElementAsNode(left));
}

// Returns the element that a capture target `node` stands for in boundary events: the element itself, or null if the
// capture target is a document.
PrDomElement* PR_NULLABLE boundaryElement(PrDomNode* PR_NULLABLE node) {
    return node != nullptr ? domElementFromNode(node) : nullptr;
}

// Returns true if `ancestor` is a shadow-including inclusive ancestor of `node`.
bool includesShadow(const PrDomNode* ancestor, const PrDomNode* node) {
    for (const PrDomNode* at = node; at != nullptr; at = domShadowIncludingParent(at)) {
        if (at == ancestor)
            return true;
    }
    return false;
}

// Fires the boundary events of a move from `from` to `to`, either of which may be null
// (pointerevents4/#mouse-event-order), through `fire`, which receives the kind of event (Boundary), the target and the
// related target. The order is: out at the element left; leave at it and at each shadow-including ancestor that does
// not contain the element entered, innermost first; over at the element entered; then enter at each of its ancestors
// that does not contain the element left, outermost first. An element that has left the document receives nothing.
void fireBoundaries(HtmlView* v, PrDomElement* PR_NULLABLE from, PrDomElement* PR_NULLABLE to,
        void (*fire)(HtmlView*, void*, Boundary, PrDomElement*, PrDomElement*), void* context) {
    if (from != nullptr && domIsConnected(from)) {
        fire(v, context, Boundary_Out, from, to);
        for (PrDomNode* at = prDomElementAsNode(from); at != nullptr; at = domShadowIncludingParent(at)) {
            PrDomElement* element = domElementFromNode(at);
            if (to != nullptr && includesShadow(at, prDomElementAsNode(to)))
                break;
            if (element != nullptr)
                fire(v, context, Boundary_Leave, element, to);
        }
    }
    if (to == nullptr || !domIsConnected(to))
        return;
    fire(v, context, Boundary_Over, to, from);
    RawArray<PrDomElement*> entered;
    for (PrDomNode* at = prDomElementAsNode(to); at != nullptr; at = domShadowIncludingParent(at)) {
        if (from != nullptr && includesShadow(at, prDomElementAsNode(from)))
            break;
        if (PrDomElement* element = domElementFromNode(at))
            entered.push(element);
    }
    for (uint32_t i = entered.count; i > 0; --i) {
        if (domIsConnected(entered.data[i - 1]))
            fire(v, context, Boundary_Enter, entered.data[i - 1], from);
    }
    entered.reset();
}

void pressText(HtmlView* v, PrDomElement* element, PrVec2 point, const PrAppEvent* event);
void pressPdf(HtmlView* v, PrDomElement* element, PrVec2 point, const PrAppEvent* event);
void pressDocument(HtmlView* v, PrDomElement* element, PrVec2 point, const PrAppEvent* event);
void collapseBefore(HtmlView* v, PrDomElement* element);

// Counts a press of the primary button on `element`. A multi-click continues only on the element that it began on.
void countPress(HtmlView* view, PrDomElement* element, const PrAppEvent* event) {
    if (event->pointer.button != 0)
        return;
    view->presses = element == view->pressElement && event->pointer.clicks > 1 ? event->pointer.clicks : 1;
    view->pressElement = element;
}

// Presses a button of the host's pointer of `event` (pointerevents4/#dfn-pointerdown). The first button that goes down
// fires a pointerdown, and a further one a pointermove (pointerevents4/#chorded-button-interactions). A pointerdown
// that a listener cancels suppresses the press's compatibility mouse events. A press that the mousedown, if any, does
// not cancel moves the focus (html/#focus-processing-model).
void pressMouse(HtmlView* view, PrDomElement* element, PrDomElement* PR_NULLABLE target, bool fires, PrVec2 point,
    const PrAppEvent* event);
PrHtmlViewEventResult pressFinger(HtmlView* view, PrDomElement* element, HtmlPointer& pointer, PrVec2 point,
    const PrAppEvent* event);

PrHtmlViewEventResult pressPointer(HtmlView* view, const PrAppEvent* event) {
    view->pointer = event->pointer.position;
    view->pointed = hovers(event->pointer.type);
    // A press on a scrollbar is the scrollbar's, and reaches nothing beneath it.
    if (event->pointer.button == 0 && pressScrollbar(view, event->pointer.position, event->time))
        return PrHtmlViewEventResult_Handled;
    ViewHit hit = hitAt(view, event->pointer.position);
    PrDomElement* element = hit.element;
    if (element == nullptr)
        return PrHtmlViewEventResult_Ignored;
    // The listeners of the press's events can take the element and the target out of their documents and release what
    // last held them, so both are held until the press is done.
    domNodeHold(prDomElementAsNode(element));
    HtmlPointer& pointer = pointerOf(view, event);
    if (!hovers(pointer.type)) {
        PrHtmlViewEventResult result = pressFinger(view, element, pointer, hit.point, event);
        domNodeUnhold(prDomElementAsNode(element));
        return result;
    }
    int16_t button = mouseButtonOf(event->pointer.button);
    bool first = pointer.buttons == 0;
    pointer.buttons = uint16_t(pointer.buttons | buttonBit(button));
    view->buttons = uint16_t(view->buttons | buttonBit(button));
    processCapture(view, pointer, event);
    PrDomNode* captured = pointer.captureTarget;
    PrDomElement* target = captured != nullptr ? boundaryElement(captured) : element;
    PrDomNode* targetNode = captured != nullptr ? captured : prDomElementAsNode(element);
    domNodeHold(targetNode);
    if (target != nullptr)
        domNodeHold(prDomElementAsNode(target));
    movePointer(view, pointer, target, hit.point, event);
    if (pointer.primary)
        moveMouse(view, target, hit.point, event);
    if (PrDomDocument* document = prDomNodeOwnerDocument(targetNode))
        htmlPointerSetActiveDocument(&pointer, document);
    if (first) {
        htmlPointerSetDownTarget(&pointer, target);
        if (!firePointer(pointer, "pointerdown", targetNode, hit.point, event, button, nullptr, 0))
            pointer.preventMouse = true;
    } else {
        firePointer(pointer, "pointermove", targetNode, hit.point, event, button, nullptr, 0);
    }
    // The pointerdown's listeners may have taken the element out of its document, which then is not active.
    if (domIsConnected(element))
        designate(view, element, prHtmlDocumentSetActive);
    countPress(view, element, event);
    notifyActivation(element);
    pressMouse(view, element, target, pointer.primary && !pointer.preventMouse, hit.point, event);
    if (button == 0) {
        release(view);
        view->pressed = element;
        domNodeHold(prDomElementAsNode(element));
    }
    if (target != nullptr)
        domNodeUnhold(prDomElementAsNode(target));
    domNodeUnhold(targetNode);
    domNodeUnhold(prDomElementAsNode(element));
    return PrHtmlViewEventResult_Handled;
}

// Fires the mousedown of a press of `element` at `target`, if it `fires`, and unless a listener cancels it moves the
// focus, and the caret or the selection that the press starts. The caller holds both elements.
void pressMouse(HtmlView* view, PrDomElement* element, PrDomElement* PR_NULLABLE target, bool fires, PrVec2 point,
        const PrAppEvent* event) {
    bool primary = event->pointer.button == 0;
    // A press ends the drag of the press before it, and starts one only if it selects.
    if (primary)
        view->selecting = false;
    // The listeners before the press may have taken the element out of its document, which then is not focused.
    bool connected = domIsConnected(element);
    bool proceed = true;
    if (fires && target != nullptr && domIsConnected(target))
        proceed = fireMouse(view, "mousedown", target, point, event);
    if (proceed && connected) {
        htmlFocusPress(element);
        // The focus events' listeners may have taken the element out of its document too.
        bool pressed = primary && domIsConnected(element);
        if (pressed && htmlTextControlIsEditable(element)) {
            collapseBefore(view, element);
            pressText(view, element, point, event);
        } else if (pressed) {
            pressPdf(view, element, point, event);
            if (!htmlPdfIsPage(element))
                pressDocument(view, element, point, event);
        }
    }
}

// Releases the capture of `pointer` once its last button is up or the pointer is canceled
// (pointerevents4/#implicit-release-of-pointer-capture). Then moves the pointer, uncaptured, to the element under it. A
// pointer that cannot hover moves out of the document instead, and leaves the mouse where its last tap put it.
void endPress(HtmlView* view, HtmlPointer& pointer, const PrAppEvent* event, PrDomElement* PR_NULLABLE under, PrVec2 point) {
    htmlPointerSetPending(&pointer, nullptr);
    processCapture(view, pointer, event);
    pointer.preventMouse = false;
    htmlPointerSetDownTarget(&pointer, nullptr);
    PrDomElement* to = hovers(pointer.type) ? under : nullptr;
    movePointer(view, pointer, to, point, event);
    if (pointer.primary && hovers(pointer.type))
        moveMouse(view, to, point, event);
}

// Returns the nearest element that contains both `a` and `b`, or null if either is null or none does.
PrDomElement* PR_NULLABLE commonOf(PrDomElement* PR_NULLABLE a, PrDomElement* PR_NULLABLE b) {
    if (a == nullptr || b == nullptr)
        return nullptr;
    PrDomNode* common = prDomElementAsNode(b);
    while (common != nullptr && !prDomNodeContains(common, prDomElementAsNode(a)))
        common = prDomNodeParentNode(common);
    return common != nullptr ? prDomElementQuery(prDomNodeAsEventTarget(common)) : nullptr;
}

// Releases a button of the host's pointer of `event` (pointerevents4/#dfn-pointerup). The last button that goes up
// fires a pointerup, and an earlier one a pointermove. Its mouseup follows unless the press's pointerdown was canceled,
// and then a click for the main button or an auxclick for another (pointerevents4/#click-auxclick-and-contextmenu). A
// canceled pointerdown does not suppress the click or auxclick.
PrHtmlViewEventResult releasePointer(HtmlView* view, const PrAppEvent* event) {
    view->pointer = event->pointer.position;
    view->pointed = hovers(event->pointer.type);
    if (event->pointer.button == 0 && view->thumbDragging) {
        releaseThumb(view, event->pointer.position);
        // A finger that lifted is on no scrollbar.
        if (!hovers(event->pointer.type)) {
            view->scrollbarOver = false;
            noteScrollbarPointer(view);
        }
        return PrHtmlViewEventResult_Handled;
    }
    HtmlPointer& pointer = pointerOf(view, event);
    int16_t button = mouseButtonOf(event->pointer.button);
    pointer.buttons = uint16_t(pointer.buttons & ~buttonBit(button));
    view->buttons = uint16_t(view->buttons & ~buttonBit(button));
    bool last = pointer.buttons == 0;
    designate(view, nullptr, prHtmlDocumentSetActive);
    ViewHit hit = hitAt(view, event->pointer.position);
    PrDomElement* element = hit.element;
    processCapture(view, pointer, event);
    PrDomNode* captured = pointer.captureTarget;
    PrDomElement* target = captured != nullptr ? boundaryElement(captured) : element;
    PrDomNode* targetNode = captured != nullptr ? captured : element != nullptr ? prDomElementAsNode(element) : nullptr;
    if (targetNode == nullptr) {
        if (button == 0)
            release(view);
        return PrHtmlViewEventResult_Ignored;
    }
    // The listeners of the release's events can take the element, the target and the capture out of their documents and
    // release what last held them, so all are held until the release is done.
    domNodeHold(targetNode);
    if (element != nullptr)
        domNodeHold(prDomElementAsNode(element));
    if (target != nullptr)
        domNodeHold(prDomElementAsNode(target));
    movePointer(view, pointer, target, hit.point, event);
    if (pointer.primary)
        moveMouse(view, target, hit.point, event);
    firePointer(pointer, last ? "pointerup" : "pointermove", targetNode, hit.point, event, button, nullptr, 0);
    if (pointer.primary && !pointer.preventMouse && target != nullptr && domIsConnected(target))
        fireMouse(view, "mouseup", target, hit.point, event);
    // A click goes to the capture's target if the pointerup was captured, and otherwise to the nearest element that
    // contained both the press's target and the release's.
    PrDomElement* clicked = nullptr;
    if (captured != nullptr) {
        clicked = target;
    } else {
        clicked = commonOf(pointer.downTarget, element);
    }
    if (clicked != nullptr)
        domNodeHold(prDomElementAsNode(clicked));
    if (clicked != nullptr) {
        int32_t detail = button == 0 ? int32_t(view->presses) : 1;
        firePointer(pointer, button == 0 ? "click" : "auxclick", prDomElementAsNode(clicked), hit.point, event,
            button, nullptr, detail);
        domNodeUnhold(prDomElementAsNode(clicked));
    }
    if (last)
        endPress(view, pointer, event, element, hit.point);
    if (button == 0)
        release(view);
    if (target != nullptr)
        domNodeUnhold(prDomElementAsNode(target));
    if (element != nullptr)
        domNodeUnhold(prDomElementAsNode(element));
    domNodeUnhold(targetNode);
    return PrHtmlViewEventResult_Handled;
}

// Suppresses the stream of the host's pointer of `event` (pointerevents4/#suppressing-a-pointer-event-stream): fires
// pointercancel, pointerout and pointerleave, and releases its capture. A pointer that cannot hover is then no longer
// active.
void cancelPointer(HtmlView* view, const PrAppEvent* event) {
    HtmlPointer& pointer = pointerOf(view, event);
    PrDomNode* captured = pointer.captureTarget;
    PrDomNode* target = captured;
    if (target == nullptr && pointer.previous != nullptr)
        target = prDomElementAsNode(pointer.previous);
    if (target != nullptr) {
        domNodeHold(target);
        // A canceled pointer is nowhere (pointerevents4/#dfn-suppress-a-pointer-event-stream).
        PrAppEvent nowhere = *event;
        nowhere.pointer.position = PrVec2{};
        if (prDomNodeIsConnected(target))
            firePointer(pointer, "pointercancel", target, PrVec2{}, &nowhere, -1, nullptr, 0);
        domNodeUnhold(target);
    }
    pointer.buttons = 0;
    movePointer(view, pointer, nullptr, view->pointer, event);
    endPress(view, pointer, event, nullptr, view->pointer);
    htmlPointerRemove(view->page, pointer.id);
}

// Returns the finger that the host knows by `id`, or null if it is not on the view.
HtmlViewFinger* PR_NULLABLE fingerOf(HtmlView* view, uint32_t id) {
    for (HtmlViewFinger& finger : view->fingers) {
        if (finger.id == id)
            return &finger;
    }
    return nullptr;
}

// Returns where `finger` is, in the viewport of the document of its target.
PrVec2 pointOf(const HtmlViewFinger& finger) {
    return PrVec2{
        finger.downPoint.x + finger.last.position.x - finger.downAt.x,
        finger.downPoint.y + finger.last.position.y - finger.downAt.y,
    };
}

// Creates the Touch of `finger` (touch-events/#touch-interface).
PrDomTouch* touchOf(const HtmlViewFinger& finger) {
    PrVec2 point = pointOf(finger);
    PrDomMousePlace place = placeOf(finger.target, point);
    PrDomTouchInit init =
        prDomTouchInitDefault(prDomNodeAsEventTarget(prDomElementAsNode(finger.target)), finger.identifier);
    init.screenX = double(finger.last.position.x);
    init.screenY = double(finger.last.position.y);
    init.clientX = double(point.x);
    init.clientY = double(point.y);
    init.pageX = place.pageX;
    init.pageY = place.pageY;
    init.radiusX = finger.last.contactSize.x / 2;
    init.radiusY = finger.last.contactSize.y / 2;
    init.force = finger.last.pressure;
    return prDomTouchCreate(&init);
}

// Fires a TouchEvent of `type` at the target of `finger`, for its change by the host's `event`, which can be canceled
// if `cancelable` (touch-events/#touchevent-interface). Its lists hold the fingers on the target's document, `finger`
// among them unless it is `gone`. Returns true if no listener canceled it.
bool fireTouch(HtmlView* view, const HtmlViewFinger& finger, PrStringView type, const PrAppEvent* event,
        bool cancelable, bool gone) {
    RawArray<PrDomTouch*> touches;
    RawArray<PrDomTouch*> onTarget;
    PrDomTouch* changed = touchOf(finger);
    for (const HtmlViewFinger& other : view->fingers) {
        bool same = other.id == finger.id;
        if (other.target->document != finger.target->document || (same && gone))
            continue;
        PrDomTouch* touch = same ? changed : touchOf(other);
        touches.push(touch);
        if (other.target == finger.target)
            onTarget.push(touch);
    }
    PrDomTouchEventInit init = prDomTouchEventInitDefault();
    init.ui = inputInit(finger.target, cancelable, event->time);
    init.modifiers = modifiersOf(event->modifiers);
    init.touches = prDomTouchListCreate(touches.data, touches.count);
    init.targetTouches = prDomTouchListCreate(onTarget.data, onTarget.count);
    init.changedTouches = prDomTouchListCreate(&changed, 1);
    PrDomTouchEvent* fired = prDomTouchEventCreate(type, &init);
    prDomTouchListRelease(init.touches);
    prDomTouchListRelease(init.targetTouches);
    prDomTouchListRelease(init.changedTouches);
    for (PrDomTouch* touch : touches) {
        if (touch != changed)
            prDomTouchRelease(touch);
    }
    prDomTouchRelease(changed);
    touches.reset();
    onTarget.reset();
    PrDomEventTarget* target = prDomNodeAsEventTarget(prDomElementAsNode(finger.target));
    bool proceed = dispatchTrusted(target, prDomTouchEventAsEvent(fired));
    prDomEventRelease(prDomTouchEventAsEvent(fired));
    return proceed;
}

// Presses a finger on `element`: its pointerdown and its touchstart (touch-events/#mouse-events has the mouse events of
// a tap follow its touchend). The element that it touches captures its pointer, as if the pointerdown's listeners ran
// after setPointerCapture (pointerevents4/#implicit-pointer-capture). A listener that cancels the touchstart keeps the
// finger from scrolling and from tapping. The ways that the finger may pan are those before any listener runs
// (pointerevents4/#the-touch-action-css-property). A finger that stops a coast does not tap, and one that joins a pan
// has no pointer. The caller holds the element.
PrHtmlViewEventResult pressFinger(HtmlView* view, PrDomElement* element, HtmlPointer& pointer, PrVec2 point,
        const PrAppEvent* event) {
    bool first = view->fingers.count == 0;
    if (first)
        view->panning = false;
    PrAppPanFlags pans = panFlagsAt(view, element, first);
    PrAppEvent scroll{};
    bool free = prAppPanEvent(view->pan, event, pans, &scroll) == PrAppPanResult_Content;
    int32_t identifier = 0;
    for (uint32_t i = 0; i < view->fingers.count;) {
        bool taken = view->fingers.data[i].identifier == identifier;
        identifier += taken ? 1 : 0;
        i = taken ? 0 : i + 1;
    }
    // Fingers that are down together do not tap.
    for (HtmlViewFinger& other : view->fingers)
        other.taps = false;
    domNodeHold(prDomElementAsNode(element));
    view->fingers.push(HtmlViewFinger{
        .target = element,
        .id = event->pointer.id,
        .identifier = identifier,
        .downAt = event->pointer.position,
        .downPoint = point,
        .last = event->pointer,
        .taps = first && free,
    });
    if (view->panning) {
        htmlPointerRemove(view->page, pointer.id);
    } else {
        pointer.buttons = buttonBit(0);
        movePointer(view, pointer, element, point, event);
        htmlPointerSetActiveDocument(&pointer, element->document);
        htmlPointerSetPending(&pointer, element);
        htmlPointerSetDownTarget(&pointer, element);
        if (!firePointer(pointer, "pointerdown", prDomElementAsNode(element), point, event, 0, nullptr, 0))
            pointer.preventMouse = true;
        if (domIsConnected(element))
            designate(view, element, prHtmlDocumentSetActive);
        if (first)
            countPress(view, element, event);
    }
    HtmlViewFinger* finger = fingerOf(view, event->pointer.id);
    if (finger == nullptr || fireTouch(view, *finger, "touchstart", event, free, false))
        return PrHtmlViewEventResult_Handled;
    prAppPanReject(view->pan);
    finger = fingerOf(view, event->pointer.id);
    if (finger != nullptr)
        finger->taps = false;
    return PrHtmlViewEventResult_Canceled;
}

// Moves a finger: its pointermove and its touchmove, and once it pans, its touchmove alone, which can no longer be
// canceled, and its scroll. As the pan begins, every finger's pointer is canceled, unless a listener cancels the
// touchmove that began it, which keeps the fingers from panning.
PrHtmlViewEventResult moveFinger(HtmlView* view, const PrAppEvent* hostEvent) {
    HtmlViewFinger* finger = fingerOf(view, hostEvent->pointer.id);
    if (finger == nullptr)
        return PrHtmlViewEventResult_Ignored;
    PrAppEvent moved = *hostEvent;
    const PrAppEvent* event = &moved;
    PrVec2 at = moved.pointer.position;
    moved.pointer.movement = PrVec2{at.x - finger->last.position.x, at.y - finger->last.position.y};
    view->pointer = at;
    finger->last = moved.pointer;
    if (prF32Hypot(at.x - finger->downAt.x, at.y - finger->downAt.y) > prAppPanOptionsDefault().slop)
        finger->taps = false;
    PrAppEvent scroll{};
    PrAppPanResult result = prAppPanEvent(view->pan, event, 0, &scroll);
    PrVec2 point = pointOf(*finger);
    if (!view->panning) {
        HtmlPointer& pointer = pointerOf(view, event);
        processCapture(view, pointer, event);
        ViewHit hit = hitAt(view, at);
        PrDomNode* captured = pointer.captureTarget;
        PrDomElement* over = captured != nullptr ? boundaryElement(captured) : hit.element;
        PrDomNode* target = captured != nullptr ? captured : over != nullptr ? prDomElementAsNode(over) : nullptr;
        if (target != nullptr) {
            domNodeHold(target);
            PrVec2 place = captured != nullptr ? point : hit.point;
            movePointer(view, pointer, over, place, event);
            if (prDomNodeIsConnected(target))
                firePointer(pointer, "pointermove", target, place, event, -1, nullptr, 0);
            domNodeUnhold(target);
        }
    }
    finger = fingerOf(view, event->pointer.id);
    bool cancelable = result == PrAppPanResult_Content || result == PrAppPanResult_Begin;
    if (finger != nullptr && !fireTouch(view, *finger, "touchmove", event, cancelable, false)) {
        prAppPanReject(view->pan);
        finger = fingerOf(view, event->pointer.id);
        if (finger != nullptr)
            finger->taps = false;
        return PrHtmlViewEventResult_Canceled;
    }
    if (result == PrAppPanResult_Begin) {
        view->panning = true;
        designate(view, nullptr, prHtmlDocumentSetActive);
        for (uint32_t i = 0; i < view->fingers.count; ++i) {
            PrAppEvent canceled = *event;
            canceled.kind = PrAppEventKind_PointerCancel;
            canceled.pointer = view->fingers.data[i].last;
            view->fingers.data[i].taps = false;
            cancelPointer(view, &canceled);
        }
    }
    if (result == PrAppPanResult_Begin || result == PrAppPanResult_Scroll)
        scrollByPan(view, &scroll);
    return PrHtmlViewEventResult_Handled;
}

// Runs the tap of a finger that lifted over `element`, at `point`: the compatibility mouse events, unless a listener
// canceled the pointerdown (`preventMouse`), the focus and the caret that a press moves, and the click at `clicked`
// (touch-events/#mouse-events). The mouse stays where the tap put it, so the element stays hovered until the next. The
// caller holds both elements.
void tap(HtmlView* view, const HtmlPointer& pointer, PrDomElement* element, PrDomElement* clicked, PrVec2 point,
        bool preventMouse, const PrAppEvent* event) {
    bool fires = !preventMouse;
    if (fires) {
        moveMouse(view, element, point, event);
        if (domIsConnected(element))
            fireMouse(view, "mousemove", element, point, event);
    }
    view->buttons = buttonBit(0);
    pressMouse(view, element, element, fires, point, event);
    view->buttons = 0;
    view->selecting = false;
    if (fires && domIsConnected(element))
        fireMouse(view, "mouseup", element, point, event);
    if (domIsConnected(clicked))
        firePointer(pointer, "click", prDomElementAsNode(clicked), point, event, 0, nullptr, int32_t(view->presses));
}

// Lifts a finger, or takes it away if the system canceled it: its pointerup or pointercancel, unless the pan has it,
// and its touchend or touchcancel. A finger that lifts near where it touched, and whose touch no listener canceled,
// taps.
PrHtmlViewEventResult liftFinger(HtmlView* view, const PrAppEvent* event) {
    HtmlViewFinger* found = fingerOf(view, event->pointer.id);
    if (found == nullptr)
        return PrHtmlViewEventResult_Ignored;
    bool up = event->kind == PrAppEventKind_PointerUp;
    view->pointer = event->pointer.position;
    found->last = event->pointer;
    HtmlViewFinger finger = *found;
    PrAppEvent scroll{};
    PrAppPanResult result = prAppPanEvent(view->pan, event, 0, &scroll);
    bool content = !view->panning;
    bool taps = up && content && finger.taps;
    if (result == PrAppPanResult_Scroll)
        scrollByPan(view, &scroll);
    PrVec2 point = pointOf(finger);
    PrDomElement* element = nullptr;
    PrDomElement* clicked = nullptr;
    bool preventMouse = false;
    if (content)
        designate(view, nullptr, prHtmlDocumentSetActive);
    if (content && !up)
        cancelPointer(view, event);
    HtmlPointer* pointer = content && up ? &pointerOf(view, event) : nullptr;
    if (pointer != nullptr) {
        notifyActivation(finger.target);
        processCapture(view, *pointer, event);
        ViewHit hit = hitAt(view, event->pointer.position);
        PrDomNode* captured = pointer->captureTarget;
        PrDomElement* over = captured != nullptr ? boundaryElement(captured) : hit.element;
        PrDomNode* target = captured != nullptr ? captured : over != nullptr ? prDomElementAsNode(over) : nullptr;
        element = hit.element;
        clicked = captured != nullptr ? over : element;
        if (element != nullptr)
            domNodeHold(prDomElementAsNode(element));
        if (clicked != nullptr)
            domNodeHold(prDomElementAsNode(clicked));
        PrVec2 at = captured != nullptr ? point : hit.point;
        point = hit.point;
        pointer->buttons = 0;
        preventMouse = pointer->preventMouse;
        if (target != nullptr) {
            domNodeHold(target);
            movePointer(view, *pointer, over, at, event);
            if (prDomNodeIsConnected(target))
                firePointer(*pointer, "pointerup", target, at, event, 0, nullptr, 0);
            domNodeUnhold(target);
        }
        endPress(view, *pointer, event, nullptr, at);
    }
    bool proceed = fireTouch(view, finger, up ? "touchend" : "touchcancel", event, up && content, true);
    for (uint32_t i = 0; i < view->fingers.count; ++i) {
        if (view->fingers.data[i].id == finger.id) {
            view->fingers.erase(i);
            break;
        }
    }
    if (taps && proceed && pointer != nullptr && element != nullptr && clicked != nullptr)
        tap(view, *pointer, element, clicked, point, preventMouse, event);
    if (pointer != nullptr)
        htmlPointerRemove(view->page, pointer->id);
    if (element != nullptr)
        domNodeUnhold(prDomElementAsNode(element));
    if (clicked != nullptr)
        domNodeUnhold(prDomElementAsNode(clicked));
    domNodeUnhold(prDomElementAsNode(finger.target));
    return proceed ? PrHtmlViewEventResult_Handled : PrHtmlViewEventResult_Canceled;
}

// Handles the host's pointer of `event` leaving the view: the pointer leaves every element, and so does the legacy
// mouse if the pointer is primary. A captured pointer stays where it is.
void leavePointer(HtmlView* view, const PrAppEvent* event) {
    HtmlPointer& pointer = pointerOf(view, event);
    if (pointer.captureTarget != nullptr)
        return;
    movePointer(view, pointer, nullptr, view->pointer, event);
    if (pointer.primary)
        moveMouse(view, nullptr, view->pointer, event);
}

// Fires a synthetic click at `element`, as a key at `time` activates it (html/#fire-a-synthetic-pointer-event). The
// click runs the element's activation behavior.
void fireClick(PrDomElement* element, PrDomModifiers modifiers, PrClockTime time) {
    PrDomMouseEventInit init = prDomMouseEventInitDefault();
    init.ui = inputInit(element, true, time);
    init.modifiers = modifiers;
    PrDomMouseEvent* click = prDomMouseEventCreate("click", &init);
    dispatchTrusted(prDomNodeAsEventTarget(prDomElementAsNode(element)), prDomMouseEventAsEvent(click));
    prDomEventRelease(prDomMouseEventAsEvent(click));
}

// Returns the target of the keyboard's events (htmlKeyTarget). Returns null if the document has no element.
PrDomElement* PR_NULLABLE keyTarget(HtmlView* v) {
    return htmlKeyTarget(documentOf(v));
}

// Returns true if `key` is a modifier key, which alone does not make focus show
// (selectors-4/#the-focus-visible-pseudo).
bool isModifierKey(PrAppKey key) {
    return key == PrAppKey_Shift || key == PrAppKey_Control || key == PrAppKey_Alt || key == PrAppKey_Meta ||
        key == PrAppKey_CapsLock || key == PrAppKey_NumLock;
}

// Returns the key value of a key event (uievents-key): the name of a named key, or else the character that the key
// types, or else "Unidentified".
PrStringView keyValue(const PrAppEvent* event) {
    PrStringView name = prAppKeyName(event->keyboard.key);
    if (name.size != 0)
        return name;
    return event->keyboard.text.size != 0 ? event->keyboard.text : PrStringView{"Unidentified"};
}

// Returns where the key at `code` is among the keys that share its value (uievents/#events-keyboard-key-location).
uint32_t keyLocation(PrAppKeyCode code) {
    switch (code) {
        case PrAppKeyCode_AltLeft:
        case PrAppKeyCode_ControlLeft:
        case PrAppKeyCode_MetaLeft:
        case PrAppKeyCode_ShiftLeft:
            return PrDomKeyLocation_Left;
        case PrAppKeyCode_AltRight:
        case PrAppKeyCode_ControlRight:
        case PrAppKeyCode_MetaRight:
        case PrAppKeyCode_ShiftRight:
            return PrDomKeyLocation_Right;
        default:
            if (code >= PrAppKeyCode_Numpad0 && code <= PrAppKeyCode_NumpadSubtract)
                return PrDomKeyLocation_Numpad;
            return PrDomKeyLocation_Standard;
    }
}

// The legacy key code of a keydown or keyup during a composition, which reports a key that the input method takes
// (uievents/#determine-keydown-keyup-keyCode).
constexpr uint32_t kComposingKeyCode = 229;

// Returns the legacy key code of a keydown or keyup (uievents/#legacy-key-models): the virtual key code that Windows
// gives the key, which browsers report on every platform. A named key has the code of its meaning, and a key that types
// a character has the code of its position on a US keyboard. Returns zero for a key that has no code.
uint32_t legacyKeyCode(PrAppKey key, PrAppKeyCode code) {
    struct NamedCode {
        PrAppKey key;
        uint8_t keyCode;
    };
    constexpr NamedCode kNamed[] = {
        {PrAppKey_Backspace, 8},  {PrAppKey_Tab, 9},       {PrAppKey_Clear, 12},     {PrAppKey_Enter, 13},
        {PrAppKey_Shift, 16},     {PrAppKey_Control, 17},  {PrAppKey_Alt, 18},       {PrAppKey_CapsLock, 20},
        {PrAppKey_Escape, 27},    {PrAppKey_PageUp, 33},   {PrAppKey_PageDown, 34},  {PrAppKey_End, 35},
        {PrAppKey_Home, 36},      {PrAppKey_Left, 37},     {PrAppKey_Up, 38},        {PrAppKey_Right, 39},
        {PrAppKey_Down, 40},      {PrAppKey_Insert, 45},   {PrAppKey_Delete, 46},    {PrAppKey_Help, 47},
        {PrAppKey_Meta, 91},      {PrAppKey_ContextMenu, 93}, {PrAppKey_NumLock, 144},
    };
    for (const NamedCode& named : kNamed) {
        if (named.key == key)
            return named.keyCode;
    }
    if (key >= PrAppKey_F1 && key <= PrAppKey_F20)
        return 112 + uint32_t(key - PrAppKey_F1);
    struct PositionCode {
        PrAppKeyCode code;
        uint8_t keyCode;
    };
    constexpr PositionCode kPositions[] = {
        {PrAppKeyCode_Space, 32},          {PrAppKeyCode_Semicolon, 186},      {PrAppKeyCode_Equal, 187},
        {PrAppKeyCode_Comma, 188},         {PrAppKeyCode_Minus, 189},          {PrAppKeyCode_Period, 190},
        {PrAppKeyCode_Slash, 191},         {PrAppKeyCode_Backquote, 192},      {PrAppKeyCode_BracketLeft, 219},
        {PrAppKeyCode_Backslash, 220},     {PrAppKeyCode_BracketRight, 221},   {PrAppKeyCode_Quote, 222},
        {PrAppKeyCode_IntlBackslash, 226}, {PrAppKeyCode_IntlRo, 193},         {PrAppKeyCode_IntlYen, 255},
        {PrAppKeyCode_NumpadMultiply, 106}, {PrAppKeyCode_NumpadAdd, 107},     {PrAppKeyCode_NumpadSubtract, 109},
        {PrAppKeyCode_NumpadDecimal, 110}, {PrAppKeyCode_NumpadDivide, 111},   {PrAppKeyCode_NumpadEqual, 187},
        {PrAppKeyCode_NumpadComma, 194},   {PrAppKeyCode_PrintScreen, 44},     {PrAppKeyCode_ScrollLock, 145},
        {PrAppKeyCode_Pause, 19},
    };
    for (const PositionCode& position : kPositions) {
        if (position.code == code)
            return position.keyCode;
    }
    if (code >= PrAppKeyCode_KeyA && code <= PrAppKeyCode_KeyZ)
        return 'A' + uint32_t(code - PrAppKeyCode_KeyA);
    if (code >= PrAppKeyCode_Digit0 && code <= PrAppKeyCode_Digit9)
        return '0' + uint32_t(code - PrAppKeyCode_Digit0);
    if (code >= PrAppKeyCode_Numpad0 && code <= PrAppKeyCode_Numpad9)
        return 96 + uint32_t(code - PrAppKeyCode_Numpad0);
    // A key whose position is not known has the code of its character, if it types a letter, a digit or a space.
    if ((key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9') || key == ' ')
        return key;
    return 0;
}

// Fires a KeyboardEvent of `type` at `element`, as `init` describes it. Returns true if no listener canceled it.
bool fireKey(PrDomElement* element, PrStringView type, const PrDomKeyboardEventInit& init) {
    PrDomKeyboardEvent* key = prDomKeyboardEventCreate(type, &init);
    bool proceed = dispatchTrusted(prDomNodeAsEventTarget(prDomElementAsNode(element)), prDomKeyboardEventAsEvent(key));
    prDomEventRelease(prDomKeyboardEventAsEvent(key));
    return proceed;
}

// Returns the init of the keydown or keyup of `event` at `target`. During a composition, a keydown reports the key that
// the input method takes as Process (uievents/#keys-IME).
PrDomKeyboardEventInit keyInit(HtmlView* v, const PrDomElement* target, const PrAppEvent* event) {
    PrDomKeyboardEventInit init = prDomKeyboardEventInitDefault();
    init.ui = inputInit(target, true, event->time);
    init.modifiers = modifiersOf(event->modifiers);
    init.code = prAppKeyCodeName(event->keyboard.code);
    init.location = keyLocation(event->keyboard.code);
    init.repeat = event->keyboard.repeat;
    init.isComposing = v->composing;
    bool process = v->composing && event->kind == PrAppEventKind_KeyDown;
    init.key = process ? PrStringView{"Process"} : keyValue(event);
    init.keyCode = process ? kComposingKeyCode : legacyKeyCode(event->keyboard.key, event->keyboard.code);
    return init;
}

// Fires a keypress at `element` for `character`, which the last key pressed typed at `time`
// (uievents/#event-type-keypress). Its legacy codes are the character's code point. Returns true if no listener
// canceled it.
bool fireKeypress(HtmlView* v, PrDomElement* element, PrStringView character, uint32_t codePoint, PrClockTime time) {
    PrDomKeyboardEventInit init = prDomKeyboardEventInitDefault();
    init.ui = inputInit(element, true, time);
    init.modifiers = v->keyModifiers;
    init.key = character;
    init.code = prAppKeyCodeName(v->keyCode);
    init.location = keyLocation(v->keyCode);
    init.charCode = codePoint;
    init.keyCode = codePoint;
    return fireKey(element, "keypress", init);
}

// Returns true if `element` is a link, which Enter follows.
bool isLink(const PrDomElement* element) {
    return (domIsHtml(element, PrDomTag_A) || domIsHtml(element, PrDomTag_Area)) &&
        domAttributeValue(element, "href").data != nullptr;
}

// Returns true if `element` acts as a button, which Enter and Space activate: a button element, an input of a button
// type, or the summary of a details element.
bool isButton(const PrDomElement* element) {
    if (domIsHtml(element, PrDomTag_Button) || htmlSummaryActivates(element))
        return true;
    if (!domIsHtml(element, PrDomTag_Input))
        return false;
    PrStringView type = domAttributeValue(element, "type");
    return prAsciiEqualsFold(type, "button") || prAsciiEqualsFold(type, "submit") || prAsciiEqualsFold(type, "reset") ||
        prAsciiEqualsFold(type, "image");
}

// Returns true if `element` takes the keys that would scroll for its own use, as a form control does.
bool takesScrollKeys(const PrDomElement* element) {
    return (domIsHtml(element, PrDomTag_Input) && !isButton(element)) || domIsHtml(element, PrDomTag_Textarea) ||
        domIsHtml(element, PrDomTag_Select);
}

// The distance that a key scrolls by a line, in CSS pixels. cssom-view-1 leaves it to the user agent.
constexpr float kScrollKeyLine = 40;

// Scrolls as the key of `event` does, from the box of `element`. The key scrolls the nearest scroll container that can
// move its way, as far as that container can move: in the element's document, or else in the documents around it, from
// the frame that holds each. A container whose overscroll behavior contains the scroll along the key's axis, the
// viewport of a frame's document too, keeps it from the containers around it (css-overscroll-1/#scroll-chaining). The
// scroll is smooth if `smooth`, and goes on from where a smooth scroll is heading.
void scrollByKey(HtmlView* v, PrDomElement* element, const PrAppEvent* event, bool smooth) {
    bool shift = (event->modifiers & PrAppModifierFlag_Shift) != 0;
    bool command = (event->modifiers & (PrAppModifierFlag_Control | PrAppModifierFlag_Super)) != 0;
    if ((event->modifiers & PrAppModifierFlag_Alt) != 0)
        return;
    bool scrolls = true;
    PrLayoutScrollKey key = PrLayoutScrollKey_Line;
    PrVec2 direction{};
    switch (event->keyboard.key) {
        case PrAppKey_Up: key = command ? PrLayoutScrollKey_End : PrLayoutScrollKey_Line; direction.y = -1; break;
        case PrAppKey_Down: key = command ? PrLayoutScrollKey_End : PrLayoutScrollKey_Line; direction.y = 1; break;
        case PrAppKey_Left: scrolls = !command; direction.x = -1; break;
        case PrAppKey_Right: scrolls = !command; direction.x = 1; break;
        case PrAppKey_PageUp: key = PrLayoutScrollKey_Page; direction.y = -1; break;
        case PrAppKey_PageDown: key = PrLayoutScrollKey_Page; direction.y = 1; break;
        case PrAppKey_Home: key = PrLayoutScrollKey_End; direction.y = -1; break;
        case PrAppKey_End: key = PrLayoutScrollKey_End; direction.y = 1; break;
        case ' ': scrolls = !command; key = PrLayoutScrollKey_Page; direction.y = shift ? -1 : 1; break;
        default: scrolls = false; break;
    }
    if (!scrolls)
        return;
    prAppPanStop(v->pan);
    chainFrom(v, element);
    prLayoutScrollerKey(v->scroller, v->chain.data, v->chain.count, key, direction,
        prLayoutUnitFromPx(kScrollKeyLine), smooth ? PrLayoutScrollerFlag_Smooth : 0, event->time);
}

// How a clipboard event is fired: it bubbles, can be canceled and crosses shadow roots. Returns the init of a clipboard
// event that input at `time` fires (clipboard-apis/#fire-a-clipboard-event).
PrDomEventInit clipboardInit(PrClockTime time) {
    return PrDomEventInit{.bubbles = true, .cancelable = true, .composed = true, .timeStamp = time};
}

// Returns the node that shows the text of the control `element`, and its tree, or kPrLayoutNodeNone if it is not shown.
PrLayoutNode fieldTextOf(HtmlView* v, const PrDomElement* element, PrLayoutTree** tree) {
    PrCssPresentation* shown = presentationOfDocument(v, element->document);
    if (shown == nullptr)
        return kPrLayoutNodeNone;
    *tree = prCssPresentationTree(shown);
    return prCssPresentationFieldText(shown, element);
}

// Returns the offset in what a masked control shows of the offset `at` in its value, with a mark of three bytes for
// each code point. The offset is unchanged in a control that shows its value.
uint32_t shownOffset(bool masked, PrStringView text, uint32_t at) {
    if (!masked)
        return at;
    uint32_t shown = 0;
    for (uint32_t i = 0; i < at && i < text.size; ++i)
        shown += (uint8_t(text.data[i]) & 0xc0) != 0x80 ? 3 : 0;
    return shown;
}

// Returns the offset in the value of the offset `at` in what a control shows, as shownOffset maps the other way.
uint32_t valueOffset(bool masked, PrStringView text, uint32_t at) {
    if (!masked)
        return at;
    uint32_t marks = at / 3;
    uint32_t i = 0;
    for (; i < text.size; ++i) {
        if ((uint8_t(text.data[i]) & 0xc0) != 0x80 && marks-- == 0)
            break;
    }
    return i;
}

// Marks the caret of the focused control as moved by the user at `time`: it shows at once, and comes into view.
void caretMoved(HtmlView* v, PrClockTime time) {
    v->stale = true;
    v->reveal = true;
    v->caretActivity = time;
}

// Carries out a command that moves the caret of the text control `target`, and returns false if it is not such a
// command. A control that is not shown has its text's lines. Masked text shows neither its bytes nor its words, so its
// lines are those of its text in the direction that the control shows, and a motion by word goes to the end of the
// text.
bool moveCaret(PrLayoutTree* PR_NULLABLE tree, PrLayoutNode node, PrDomElement* target, PrStringView text,
        PrTextEditSelection s, PrTextEditCommand command, bool extend, bool multiline, bool secret) {
    bool shown = node != kPrLayoutNodeNone && !secret;
    PrTextGeometry geometry{};
    if (shown) {
        geometry = prLayoutTextGeometryFromText(tree, node, text);
    } else {
        PrLayoutLineInfo info{};
        if (node != kPrLayoutNodeNone)
            prLayoutNodeLineInfo(tree, node, 0, &info);
        geometry = prTextGeometryFromText(text, node, info.direction);
    }
    PrTextPosition at{node, s.caret, s.affinity};
    PrTextMotion motion = prTextEditMotionFromCommand(&geometry, at, command, PrTextEditArrowMotion_Logical);
    if (secret) {
        switch (motion) {
            case PrTextMotion_WordLeft: motion = PrTextMotion_LineLeft; break;
            case PrTextMotion_WordRight: motion = PrTextMotion_LineRight; break;
            default: break;
        }
    }
    bool between = motion == PrTextMotion_LinePrevious || motion == PrTextMotion_LineNext;
    if (motion != PrTextMotion_None && (multiline || !between)) {
        PrTextSelectionMove kind = extend ? PrTextSelectionMove_Extend : PrTextSelectionMove_Collapse;
        htmlTextControlSetSelection(target, prTextEditSelectionMove(&geometry, node, s, motion, kind));
    }
    prTextGeometryReset(&geometry);
    return motion != PrTextMotion_None;
}

// Fires a copy, or a cut, at `target` at `time`, whose selection is `text`, and writes the clipboard: with `text`,
// unless a listener cancels the event, and then with the text that the listener sets in its data, if any
// (clipboard-apis/#copy-action). Returns true if no listener canceled it.
bool copyText(HtmlView* v, PrDomElement* target, PrClockTime time, bool cut, PrStringView text) {
    PrDomEventInit init = clipboardInit(time);
    PrDomClipboardEvent* fired = prDomClipboardEventCreate(cut ? "cut" : "copy", &init, PrStringView{});
    PrDomEventTarget* at = prDomNodeAsEventTarget(prDomElementAsNode(target));
    bool proceed = dispatchTrusted(at, prDomClipboardEventAsEvent(fired));
    PrDomDataTransfer* data = prDomClipboardEventClipboardData(fired);
    if (v->window != nullptr && proceed)
        prAppDataWriteText(prAppWindowApp(v->window), kPrAppDataSourceClipboard, text);
    else if (v->window != nullptr && prDomDataTransferHasText(data))
        prAppDataWriteText(prAppWindowApp(v->window), kPrAppDataSourceClipboard, prDomDataTransferText(data));
    prDomEventRelease(prDomClipboardEventAsEvent(fired));
    return proceed;
}

// Posts the clipboard's text to the view's agent as a Paste event, and requests the frame that shows it. The read
// answers on the window's thread. A read that fails pastes nothing.
void pasteRead(void* PR_NULLABLE context, PrStatus status, PrStringView text) {
    HtmlView* v = static_cast<HtmlView*>(context);
    PrHtmlView* view = v->inbox->view;
    if (status != PrStatus_Ok || text.size == 0 || view == nullptr || v->window == nullptr)
        return;
    PrAppEvent event{
        .kind = PrAppEventKind_Paste,
        .time = prClockNow(prAppClock(prAppWindowApp(v->window))),
        .input = {.text = text},
    };
    prHtmlViewPostEvent(view, &event);
    prAppWindowRequestFrame(v->window);
}

// Runs what a key does in an editable text control, and returns true if it does anything. A shortcut that the control
// does not take goes on to the document's defaults.
bool editKey(HtmlView* v, PrDomElement* target, const PrAppEvent* event) {
    const DomControl* control = domTextControlSync(target);
    PrStringView text = domControlText(control);
    PrTextEditSelection s = prTextEditViewSelections(control->view)[0];
    bool extend = false;
    PrTextEditCommand command = prTextEditCommandFromKey(event, &extend);
    if (command == PrTextEditCommand_None)
        return false;
    bool multiline = domIsHtml(target, PrDomTag_Textarea);
    uint32_t low = prTextEditSelectionStart(s);
    uint32_t high = prTextEditSelectionEnd(s);
    bool selected = s.anchor != s.caret;
    PrLayoutTree* tree = nullptr;
    PrLayoutNode node = fieldTextOf(v, target, &tree);
    bool secret = domInputType(domAttributeValue(target, "type")) == PrDomInputType_Password && !multiline;
    if (moveCaret(tree, node, target, text, s, command, extend, multiline, secret)) {
        caretMoved(v, event->time);
        return true;
    }
    switch (command) {
        case PrTextEditCommand_DeleteBackward:
            htmlTextControlDelete(target, prTextEditBackspaceStart(text, s.caret), "deleteContentBackward");
            break;
        case PrTextEditCommand_DeleteForward:
            htmlTextControlDelete(target, prTextClusterAfter(text, s.caret), "deleteContentForward");
            break;
        case PrTextEditCommand_DeleteWordBefore:
            htmlTextControlDelete(target, secret ? 0 : prTextWordBefore(text, s.caret), "deleteWordBackward");
            break;
        case PrTextEditCommand_DeleteWordAfter:
            htmlTextControlDelete(target, secret ? uint32_t(text.size) : prTextWordAfter(text, s.caret),
                "deleteWordForward");
            break;
        case PrTextEditCommand_InsertLineBreak:
            if (!multiline)
                return false;
            if (fireKeypress(v, target, "Enter", '\r', event->time))
                htmlTextControlInsert(target, "\n", "insertLineBreak");
            break;
        case PrTextEditCommand_SelectAll:
            prHtmlTextControlSelect(target);
            break;
        case PrTextEditCommand_Copy:
        case PrTextEditCommand_Cut:
            if (!selected || secret)
                break;
            {
                // A cut that a listener cancels leaves the selection alone.
                bool cut = command == PrTextEditCommand_Cut;
                if (copyText(v, target, event->time, cut, PrStringView{text.data + low, high - low}) && cut)
                    htmlTextControlDelete(target, s.caret, "deleteByCut");
            }
            break;
        case PrTextEditCommand_Paste:
            if (v->window != nullptr)
                prAppDataReadText(prAppWindowApp(v->window), kPrAppDataSourceClipboard, pasteRead, v);
            break;
        case PrTextEditCommand_Undo: htmlTextControlUndo(target, false); break;
        case PrTextEditCommand_Redo: htmlTextControlUndo(target, true); break;
        default: return false;
    }
    caretMoved(v, event->time);
    return true;
}

// Inserts the text of a Paste event into the focused text control, unless a listener of paste cancels it
// (clipboard-apis/#paste-action). Line endings become line feeds, and a one-line control drops them.
void pasted(HtmlView* v, const PrAppEvent* event) {
    PrDomElement* target = keyTarget(v);
    if (target == nullptr || target != target->document->focused || !htmlTextControlIsEditable(target))
        return;
    PrDomEventInit init = clipboardInit(event->time);
    PrDomClipboardEvent* paste = prDomClipboardEventCreate("paste", &init, event->input.text);
    PrDomEventTarget* at = prDomNodeAsEventTarget(prDomElementAsNode(target));
    bool proceed = dispatchTrusted(at, prDomClipboardEventAsEvent(paste));
    prDomEventRelease(prDomClipboardEventAsEvent(paste));
    if (!proceed)
        return;
    bool multiline = domIsHtml(target, PrDomTag_Textarea);
    PrTextBuffer text{};
    for (size_t i = 0; i < event->input.text.size; ++i) {
        char c = event->input.text.data[i];
        if (c == '\r' && i + 1 < event->input.text.size && event->input.text.data[i + 1] == '\n')
            continue;
        c = c == '\r' ? '\n' : c;
        if (c != '\n' || multiline)
            prTextBufferAppend(&text, PrStringView{&c, 1});
    }
    htmlTextControlInsert(target, prTextBufferView(&text), "insertFromPaste");
    prTextBufferReset(&text);
    // A paste that a read of the clipboard answers carries no time of its own.
    caretMoved(v, v->time);
}

// Runs the default actions of a keydown that no listener canceled, and returns what the document did with the key. Tab
// and Shift+Tab move the focus. Enter fires its keypress, then follows a link or activates a button. Space presses a
// button, which its release activates. The keys that scroll do. Runs a copy or a select-all of a PDF viewer's document,
// whose selection is its viewer's (html_pdf.h), and returns true if the key is one of them.
bool pdfKey(HtmlView* v, PrDomElement* target, const PrAppEvent* event) {
    PrHtmlWindow* window = prHtmlDocumentDefaultView(target->document);
    bool extend = false;
    PrTextEditCommand command = prTextEditCommandFromKey(event, &extend);
    if (command == PrTextEditCommand_SelectAll)
        return htmlPdfSelectAll(window);
    PrRawString selected = prRawStringNull();
    if (command != PrTextEditCommand_Copy || !htmlPdfSelectedText(window, &selected))
        return false;
    copyText(v, target, event->time, false, prRawStringView(&selected));
    prRawStringReset(&selected);
    return true;
}

bool selectionKey(HtmlView* v, PrDomElement* target, const PrAppEvent* event);

// Submits the form of `field`, an input that Enter was pressed in (html/#implicit-submission): commits what the user
// typed in the field, and then clicks the form's default button, or submits a form that has none and whose other fields
// do not block it. A form whose default button is disabled is not submitted.
void submitImplicitly(PrDomElement* field, PrDomModifiers modifiers, PrClockTime time) {
    domNodeHold(prDomElementAsNode(field));
    htmlTextControlCommit(field);
    if (PrDomElement* form = domFormOwner(field)) {
        PrDomElement* button = htmlFormDefaultButton(form);
        if (button == nullptr && htmlFormSubmitsWithoutButton(form))
            htmlFormSubmit(form, form, false);
        else if (button != nullptr && !domElementDisabled(button))
            fireClick(button, modifiers, time);
    }
    domNodeUnhold(prDomElementAsNode(field));
}

PrHtmlViewEventResult keyDefault(HtmlView* v, PrDomElement* target, const PrAppEvent* event) {
    PrDomModifiers modifiers = modifiersOf(event->modifiers);
    bool focused = target == target->document->focused;
    if (focused && htmlTextControlIsEditable(target) && editKey(v, target, event))
        return PrHtmlViewEventResult_Handled;
    if (pdfKey(v, target, event) || selectionKey(v, target, event))
        return PrHtmlViewEventResult_Handled;
    if (event->keyboard.key == PrAppKey_Tab &&
            (event->modifiers & (PrAppModifierFlag_Control | PrAppModifierFlag_Alt | PrAppModifierFlag_Super)) == 0) {
        bool back = (event->modifiers & PrAppModifierFlag_Shift) != 0;
        bool moved = htmlFocusNavigate(documentOf(v), back ? HtmlFocusDirection_Backward : HtmlFocusDirection_Forward);
        return moved ? PrHtmlViewEventResult_Handled : PrHtmlViewEventResult_FocusLeft;
    }
    if (event->keyboard.key == PrAppKey_Enter) {
        // Enter types no text, and fires its keypress as a key that does (uievents/#event-type-keypress).
        bool proceed = fireKeypress(v, target, "Enter", '\r', event->time);
        if (proceed && focused && (isLink(target) || isButton(target)))
            fireClick(target, modifiers, event->time);
        else if (proceed && focused && domIsHtml(target, PrDomTag_Input))
            submitImplicitly(target, modifiers, event->time);
        return PrHtmlViewEventResult_Handled;
    }
    if (event->keyboard.key == ' ' && isButton(target) && focused) {
        releaseSpaced(v);
        v->spaced = target;
        domNodeHold(prDomElementAsNode(target));
        prHtmlDocumentSetActive(target->document, target);
        return PrHtmlViewEventResult_Handled;
    }
    // In editable content, the key's scroll moves at once, as bringing the caret into view does.
    if (!takesScrollKeys(target)) {
        bool smooth = !domElementIsEditable(target);
        scrollByKey(v, htmlKeyScrollOrigin(target), event, smooth);
    }
    return PrHtmlViewEventResult_Handled;
}

// Fires the events of a key going down, and runs its default actions if no listener cancels the keydown.
PrHtmlViewEventResult keyDown(HtmlView* v, const PrAppEvent* event) {
    v->typing = false;
    v->untyped = true;
    PrDomElement* target = keyTarget(v);
    if (target == nullptr)
        return PrHtmlViewEventResult_Ignored;
    v->keyCode = event->keyboard.code;
    v->keyModifiers = modifiersOf(event->modifiers);
    if (!isModifierKey(event->keyboard.key))
        htmlFocusKey(target->document);
    if (event->keyboard.key != PrAppKey_Escape)
        notifyActivation(target);
    if (!fireKey(target, "keydown", keyInit(v, target, event)))
        return PrHtmlViewEventResult_Canceled;
    // A key that the input method takes types through the composition.
    v->typing = !v->composing;
    v->untyped = v->composing;
    return v->composing ? PrHtmlViewEventResult_Handled : keyDefault(v, target, event);
}

// Fires the keyup of a key, and activates the button that Space pressed if no listener cancels the keyup.
PrHtmlViewEventResult keyUp(HtmlView* v, const PrAppEvent* event) {
    v->typing = false;
    v->untyped = false;
    PrDomElement* target = keyTarget(v);
    if (target == nullptr)
        return PrHtmlViewEventResult_Ignored;
    bool proceed = fireKey(target, "keyup", keyInit(v, target, event));
    if (event->keyboard.key == ' ' && v->spaced != nullptr) {
        PrDomElement* spaced = v->spaced;
        domNodeHold(prDomElementAsNode(spaced));
        releaseSpaced(v);
        prHtmlDocumentSetActive(spaced->document, nullptr);
        if (proceed && spaced == spaced->document->focused)
            fireClick(spaced, modifiersOf(event->modifiers), event->time);
        domNodeUnhold(prDomElementAsNode(spaced));
    }
    return proceed ? PrHtmlViewEventResult_Handled : PrHtmlViewEventResult_Canceled;
}

// Types text into the focused text control. Text that a key typed first fires the keypress of each character, which a
// listener can cancel. The text of a key whose keydown was canceled is dropped, as is the text of a key held with
// Control or Meta, which is a shortcut. The text that a composition commits, and text that comes with no key, as from a
// touch keyboard, dictation or a picker of characters, fires no keypress.
PrHtmlViewEventResult typed(HtmlView* v, const PrAppEvent* event) {
    if (v->committing) {
        v->committing = false;
        return PrHtmlViewEventResult_Handled;
    }
    if (v->untyped)
        return PrHtmlViewEventResult_Ignored;
    bool keyed = v->typing;
    v->typing = false;
    PrDomElement* target = keyTarget(v);
    if (target == nullptr || (keyed && (v->keyModifiers & (PrDomModifier_Control | PrDomModifier_Meta)) != 0))
        return PrHtmlViewEventResult_Ignored;
    bool proceed = true;
    for (size_t at = 0; keyed && at < event->input.text.size;) {
        uint32_t codePoint = 0;
        uint32_t length = prWtf8Decode(event->input.text, at, &codePoint);
        if (codePoint >= 0x20 && codePoint != 0x7f)
            proceed = fireKeypress(v, target, PrStringView{event->input.text.data + at, length}, codePoint,
                event->time) && proceed;
        at += length;
    }
    if (proceed && target == target->document->focused && htmlTextControlIsEditable(target)) {
        htmlTextControlInsert(target, event->input.text, "insertText");
        caretMoved(v, event->time);
    }
    return proceed ? PrHtmlViewEventResult_Handled : PrHtmlViewEventResult_Canceled;
}

// Fires a CompositionEvent of `type` at `element` for input at `time`, whose data is `data`. Only compositionstart can
// be canceled (uievents/#events-compositionevents). Returns true if no listener canceled it.
bool fireComposition(PrDomElement* element, PrStringView type, PrStringView data, PrClockTime time) {
    PrDomUiEventInit init = inputInit(element, type == "compositionstart", time);
    PrDomCompositionEvent* composition = prDomCompositionEventCreate(type, &init, data);
    bool proceed = dispatchTrusted(prDomNodeAsEventTarget(prDomElementAsNode(element)),
        prDomCompositionEventAsEvent(composition));
    prDomEventRelease(prDomCompositionEventAsEvent(composition));
    return proceed;
}

// Fires the events of an input method's composition (uievents/#events-composition-order). The first update starts the
// composition with compositionstart, which continues even if a listener cancels it
// (uievents/#events-composition-canceling).
PrHtmlViewEventResult compose(HtmlView* v, const PrAppEvent* event) {
    PrDomElement* target = keyTarget(v);
    if (target == nullptr)
        return PrHtmlViewEventResult_Ignored;
    if (event->kind == PrAppEventKind_CompositionUpdate) {
        if (!v->composing) {
            v->composing = true;
            fireComposition(target, "compositionstart", "", event->time);
        }
        fireComposition(target, "compositionupdate", event->input.text, event->time);
        if (htmlTextControlIsEditable(target)) {
            htmlTextControlCompose(target, event->input.text);
            caretMoved(v, event->time);
        }
        return PrHtmlViewEventResult_Handled;
    }
    if (!v->composing)
        return PrHtmlViewEventResult_Ignored;
    v->composing = false;
    v->committing = event->input.text.size != 0;
    // The marked text leaves as a composition, and the committed text enters as the user's edit, ahead of
    // compositionend (uievents/#events-composition-order).
    if (htmlTextControlIsEditable(target)) {
        htmlTextControlCompose(target, "");
        DomControl* control = domControlFromElement(target);
        control->markStart = control->markEnd = 0;
        if (event->input.text.size != 0)
            htmlTextControlInsert(target, event->input.text, "insertText");
        caretMoved(v, event->time);
    }
    fireComposition(target, "compositionend", event->input.text, event->time);
    return PrHtmlViewEventResult_Handled;
}

// Returns the layout node of the box of `element`, or kPrLayoutNodeNone.
PrLayoutNode boxOf(HtmlView* v, PrDomElement* element) {
    PrCssPresentation* presentation = presentationOfDocument(v, element->document);
    if (presentation == nullptr)
        return kPrLayoutNodeNone;
    return prCssPresentationLayoutNode(presentation, prDomElementAsNode(element));
}

// Notes a wheel in the view's sequence, and returns true if it continues the sequence (prLayoutWheelSequenceNext) and
// the target keeps the box that it had as the sequence began. A target that leaves the document or loses its box ends
// the sequence.
bool continuesWheel(HtmlView* v, const PrAppEvent* event) {
    bool sequence = prLayoutWheelSequenceNext(&v->wheels, prLayoutVecFromPx(event->scroll.position), event->time,
        wheelPhaseOf(event->scroll.phase));
    return sequence && v->wheelTarget != nullptr && domIsConnected(prDomElementAsNode(v->wheelTarget)) &&
        v->wheelBox != kPrLayoutNodeNone && boxOf(v, v->wheelTarget) == v->wheelBox;
}

// Fires a WheelEvent at `element`, at `point` in the viewport of the element's document, for a scroll by `delta` in CSS
// pixels, which can be canceled if `cancelable`. Returns true if no listener canceled it.
bool fireWheel(HtmlView* v, PrDomElement* element, PrVec2 point, const PrAppEvent* event, PrVec2 delta, bool cancelable) {
    PrDomWheelEventInit init = prDomWheelEventInitDefault();
    init.mouse.ui = inputInit(element, cancelable, event->time);
    init.mouse.screenX = double(event->scroll.position.x);
    init.mouse.screenY = double(event->scroll.position.y);
    init.mouse.clientX = double(point.x);
    init.mouse.clientY = double(point.y);
    init.mouse.buttons = v->buttons;
    init.mouse.modifiers = modifiersOf(event->modifiers);
    init.deltaX = double(delta.x);
    init.deltaY = double(delta.y);
    init.deltaMode = PrDomDeltaMode_Pixel;
    PrDomWheelEvent* wheel = prDomWheelEventCreate("wheel", &init);
    PrDomMousePlace place = placeOf(element, point);
    prDomMouseEventSetPlace(prDomMouseEventQuery(prDomWheelEventAsEvent(wheel)), &place);
    bool proceed = dispatchTrusted(prDomNodeAsEventTarget(prDomElementAsNode(element)), prDomWheelEventAsEvent(wheel));
    prDomEventRelease(prDomWheelEventAsEvent(wheel));
    return proceed;
}

// What happened to an event before the view handles it.
enum {
    ViewEventFlag_Scrolled = 1u << 0,    // the compositor scrolled by this Scroll already
    ViewEventFlag_Moved = 1u << 1,       // and that scroll moved a scroll container
};
typedef uint8_t ViewEventFlags;

// Scrolls a user's wheel in the compositor, on the caller's thread, unless it waits for the document. A wheel that
// turns by lines scrolls smoothly, unless the user prefers reduced motion. Returns what the compositor did.
ViewEventFlags scrollInCompositor(const HtmlViewInbox* inbox, const PrAppEvent* event) {
    if (event->kind != PrAppEventKind_Scroll)
        return 0;
    PrLayoutCompositor* compositor = inbox->compositor;
    uint64_t embed = inbox->embed;
    bool smooth = event->scroll.unit == PrAppScrollUnit_Line && !inbox->reducedMotion.load();
    PrLayoutVec at = prLayoutVecFromPx(event->scroll.position);
    PrLayoutWheelPhase phase = wheelPhaseOf(event->scroll.phase);
    PrClockTime time = event->time;
    if (prLayoutCompositorWheelBlocks(compositor, embed, at, phase, time))
        return 0;
    bool moved = prLayoutCompositorScrollAt(compositor, embed, at,
        prLayoutVecFromPx(prAppEventScrollPixels(event, kPrAppScrollLineHeight)), phase, smooth, time);
    return ViewEventFlag_Scrolled | (moved ? ViewEventFlag_Moved : 0);
}

// Fires the wheel event of a Scroll, and scrolls as its default action unless a listener cancels it or the host
// scrolled already. A wheel sequence keeps the target of its first wheel. The first wheel can be canceled if a listener
// on its path is not passive, and the rest of the sequence can be canceled only if a listener canceled the first. Once
// the first is not canceled, the compositor lets the rest of the sequence scroll without waiting.
PrHtmlViewEventResult wheel(HtmlView* v, const PrAppEvent* event, ViewEventFlags flags) {
    // A gesture's Begin or End that moves nothing fires no wheel event, though it counts in the sequence: a Begin after
    // a pause ends the sequence before it, so that the gesture's first move starts its own. The user's wheel takes over
    // from a coast.
    prAppPanStop(v->pan);
    bool starts = !continuesWheel(v, event);
    PrVec2 moved = prAppEventScrollPixels(event, kPrAppScrollLineHeight);
    if (moved.x == 0 && moved.y == 0) {
        if (starts)
            endWheel(v);
        return PrHtmlViewEventResult_Ignored;
    }
    if (starts) {
        endWheel(v);
        ViewHit hit = hitAt(v, event->scroll.position);
        v->wheelTarget = hit.element;
        v->wheelPoint = hit.point;
        if (v->wheelTarget == nullptr)
            return PrHtmlViewEventResult_Ignored;
        domNodeHold(prDomElementAsNode(v->wheelTarget));
        v->wheelBox = boxOf(v, v->wheelTarget);
    }
    // The target's listeners may end the sequence and drop the view's hold, so the event holds the target too.
    PrDomElement* target = v->wheelTarget;
    domNodeHold(prDomElementAsNode(target));
    bool scrolled = (flags & ViewEventFlag_Scrolled) != 0;
    bool cancelable = !scrolled && (starts ? domWheelPathBlocks(target) : v->wheelCanceled);
    PrVec2 delta = prAppEventScrollPixels(event, kPrAppScrollLineHeight);
    bool proceed = fireWheel(v, target, v->wheelPoint, event, delta, cancelable);
    if (starts) {
        v->wheelCanceled = !proceed;
        if (proceed)
            prLayoutCompositorReleaseWheel(v->compositor);
    }
    // The wheel scrolls from the target's box outward, and the sequence keeps scrolling what it began to scroll.
    bool smooth = event->scroll.unit == PrAppScrollUnit_Line;
    bool took = scrolled ? (flags & ViewEventFlag_Moved) != 0 : proceed && scrollWheel(v, target, delta, event, smooth);
    // The documents learn at once where the compositor scrolled them, so that their scroll events follow the wheel.
    if (scrolled)
        takeScrolls(v);
    if (took)
        prLayoutWheelSequenceMoved(&v->wheels);
    domNodeUnhold(prDomElementAsNode(target));
    return proceed ? PrHtmlViewEventResult_Handled : PrHtmlViewEventResult_Canceled;
}

// What a post to the view carries.
enum {
    ViewPostKind_Event,
    ViewPostKind_Frame,
    ViewPostKind_Traverse,
};
typedef uint8_t ViewPostKind;

// What a thread posted to the view, which a task of the agent applies. An event's text follows the post.
struct ViewPost {
    HtmlViewInbox* inbox;
    ViewPostKind kind;
    ViewEventFlags flags;
    int32_t delta;
    PrAppEvent event;
    PrAppFrame frame;
    float zoom;
};

void releaseInbox(HtmlViewInbox* inbox) {
    if (inbox->references.fetchSub(1) == 1)
        prMemoryFree(inbox);
}

PrHtmlViewEventResult handleEvent(HtmlView* view, const PrAppEvent* event, ViewEventFlags flags);

// Applies a post on the agent's thread, unless its view is gone.
void applyPost(void* PR_NULLABLE context) {
    ViewPost* post = static_cast<ViewPost*>(context);
    if (PrHtmlView* view = post->inbox->view) {
        switch (post->kind) {
            case ViewPostKind_Event:
                prAppEventSetText(&post->event,
                    PrStringView{reinterpret_cast<const char*>(post + 1), prAppEventText(&post->event).size});
                findPages(post->inbox->state);
                handleEvent(post->inbox->state, &post->event, post->flags);
                break;
            case ViewPostKind_Frame:
                prHtmlViewSetViewport(view, post->frame.extent);
                prHtmlViewSetDisplay(view, &post->frame.display);
                prHtmlViewSetUserPreferences(view, &post->frame.preferences);
                prHtmlViewSetPointers(view, post->frame.pointers);
                prHtmlViewSetTime(view, post->frame.time);
                prHtmlViewSetZoom(view, post->zoom);
                break;
            case ViewPostKind_Traverse:
                prHtmlPageTraverse(post->inbox->page, post->delta);
                break;
        }
    }
    releaseInbox(post->inbox);
    prMemoryFree(post);
}

// Returns a post to `inbox` with room for `size` bytes of text after it.
ViewPost* newPost(HtmlViewInbox* inbox, ViewPostKind kind, size_t size) {
    ViewPost* post = static_cast<ViewPost*>(prMemoryAllocZeroed(sizeof(ViewPost) + size));
    inbox->references.fetchAdd(1);
    post->inbox = inbox;
    post->kind = kind;
    return post;
}

// The view's update after each run of the agent's tasks. Runs a press of the primary button in the editable text
// control `element`, at `point` in its document's viewport: one press places the caret, two select a word, three a
// line, and four the text. Shift extends the selection.
void pressText(HtmlView* v, PrDomElement* element, PrVec2 point, const PrAppEvent* event) {
    PrLayoutTree* tree = nullptr;
    PrLayoutNode node = fieldTextOf(v, element, &tree);
    uint32_t offset = 0;
    PrTextAffinity side = 0;
    if (node == kPrLayoutNodeNone || !prLayoutTextOffsetNear(tree, node, prLayoutVecFromPx(point), &offset, &side))
        return;
    const DomControl* control = domTextControlSync(element);
    PrStringView text = domControlText(control);
    PrCssPresentation* shown = presentationOfDocument(v, element->document);
    bool masked = prCssPresentationFieldMasked(shown, element);
    uint32_t at = prTextCodePointStart(text, valueOffset(masked, text, offset));
    PrTextEditSelection s = prTextEditViewSelections(control->view)[0];
    if ((event->modifiers & PrAppModifierFlag_Shift) != 0) {
        v->unit = PrTextUnit_Character;
        v->unitLow = v->unitHigh = s.anchor;
        htmlTextControlSetSelection(element, PrTextEditSelection{.anchor = s.anchor, .caret = at, .affinity = side});
    } else {
        bool multiline = domIsHtml(element, PrDomTag_Textarea);
        v->unit = PrTextUnit_All;
        if (v->presses <= 1)
            v->unit = PrTextUnit_Character;
        else if (masked)
            v->unit = PrTextUnit_All;
        else if (v->presses == 2)
            v->unit = PrTextUnit_Word;
        else if (v->presses == 3 && multiline)
            v->unit = PrTextUnit_Paragraph;
        prTextUnitAround(text, at, v->unit, &v->unitLow, &v->unitHigh);
        uint32_t caret = v->unit == PrTextUnit_Character ? at : v->unitHigh;
        htmlTextControlSetSelection(element, PrTextEditSelection{.anchor = v->unitLow, .caret = caret, .affinity = side});
    }
    caretMoved(v, event->time);
}

// Extends the selection of the control that a press began in to `point` in its document's viewport, keeping whole the
// unit that the press selected.
void dragText(HtmlView* v, PrDomElement* element, PrVec2 point, PrClockTime time) {
    PrLayoutTree* tree = nullptr;
    PrLayoutNode node = fieldTextOf(v, element, &tree);
    uint32_t offset = 0;
    PrTextAffinity side = 0;
    if (node == kPrLayoutNodeNone || !prLayoutTextOffsetNear(tree, node, prLayoutVecFromPx(point), &offset, &side))
        return;
    PrStringView text = domControlText(domTextControlSync(element));
    bool masked = prCssPresentationFieldMasked(presentationOfDocument(v, element->document), element);
    uint32_t at = prTextCodePointStart(text, valueOffset(masked, text, offset));
    uint32_t low = 0;
    uint32_t high = 0;
    prTextUnitAround(text, at, v->unit, &low, &high);
    PrTextEditSelection next{.affinity = side};
    if (at < v->unitLow) {
        next.anchor = v->unitHigh;
        next.caret = low;
    } else {
        next.anchor = v->unitLow;
        next.caret = v->unit == PrTextUnit_Character ? at : high;
    }
    htmlTextControlSetSelection(element, next);
    caretMoved(v, time);
}

// Writes the point `point` of the viewport of the replaced element `element`'s document to `out`, in CSS pixels from
// the top left of its content box, through whatever transforms it is under, and the size of that box to `size`. Returns
// false if the element has no box in its document's last layout.
bool replacedPoint(HtmlView* v, PrDomElement* element, PrVec2 point, PrVec2* out, PrVec2* size) {
    PrCssPresentation* shown = presentationOfDocument(v, element->document);
    PrLayoutTree* tree = shown != nullptr ? prCssPresentationTree(shown) : nullptr;
    if (tree == nullptr)
        return false;
    PrLayoutNode box = prCssPresentationLayoutNode(shown, prDomElementAsNode(element));
    PrLayoutVec local{};
    if (box == kPrLayoutNodeNone || !prLayoutNodeLocalPoint(tree, box, prLayoutVecFromPx(point), &local))
        return false;
    PrRect content = prLayoutRectToPx(prLayoutNodeReplacedContent(tree, box));
    PrVec2 at = prLayoutVecToPx(local);
    *out = PrVec2{at.x - content.left, at.y - content.top};
    *size = PrVec2{content.right - content.left, content.bottom - content.top};
    return true;
}

// Runs a press of the primary button at `point` of the viewport of `element`'s document, in a PDF viewer's document: on
// a page, it selects the page's text, and elsewhere it empties the selection (html_pdf.h). Shift extends the selection.
void pressPdf(HtmlView* v, PrDomElement* element, PrVec2 point, const PrAppEvent* event) {
    PrVec2 local{};
    PrVec2 size{};
    if (htmlPdfIsPage(element) && replacedPoint(v, element, point, &local, &size)) {
        bool extend = (event->modifiers & PrAppModifierFlag_Shift) != 0;
        htmlPdfPress(element, local, size, v->presses, extend);
    } else if (PrHtmlWindow* window = prHtmlDocumentDefaultView(element->document)) {
        htmlPdfDeselect(window);
    }
}

void dragDocument(HtmlView* v, PrVec2 position);

// Extends the selection of the PDF whose page `pressed` a press began on to `position`, a point of the view's viewport:
// to the page under it, or where none is, to the point as the pressed page lies.
void dragPdf(HtmlView* v, PrDomElement* pressed, PrVec2 position) {
    ViewHit hit = hitAt(v, position);
    if (hit.element == nullptr || hit.element->document != pressed->document)
        return;
    PrDomElement* page = htmlPdfIsPage(hit.element) ? hit.element : pressed;
    PrVec2 local{};
    PrVec2 size{};
    if (replacedPoint(v, page, hit.point, &local, &size))
        htmlPdfDrag(page, local, size);
}

// ---------------------------------------------------------------------------------------------------------------------
// The selection of a document's text (selection-api)
//
// A press, a drag and the keys select the text that the user can select (css-ui-4/#content-selection) over the geometry
// of the text boxes that show it, and the view writes the result into the document's selection, as boundary points of
// the document tree. A point in a shadow tree stands at its host's edge there, as the selection takes no point outside
// the document tree.

// The text that a selection of a document moves over: the boxes under `root` that show text the user can select, and
// their geometry, in layout coordinates.
struct SelectableText {
    PrCssPresentation* presentation;
    PrLayoutTree* tree;
    PrLayoutNode root;
    PrLayoutNodeFilter filter;
    PrTextGeometry geometry;
};

// Returns the editing host that holds the element (html/#editing-host): the outermost element of the editable content
// around it. Returns null if the element is not editable.
PrDomElement* PR_NULLABLE editingHost(PrDomElement* element) {
    if (!domElementIsEditable(element))
        return nullptr;
    PrDomElement* host = element;
    for (PrDomElement* at = domElementFromNode(element->parent); at != nullptr && domElementIsEditable(at);
            at = domElementFromNode(at->parent))
        host = at;
    return host;
}

// Opens the text of `document` that a selection that `element` holds moves over: the text of the element's editing host
// if it is in one, which a selection in it stays within, and the document's otherwise. Returns false if the document is
// not laid out. The caller resets the geometry.
bool openText(HtmlView* v, PrDomDocument* document, PrDomElement* PR_NULLABLE element, SelectableText* out) {
    PrCssPresentation* presentation = presentationOfDocument(v, document);
    PrLayoutTree* tree = presentation != nullptr ? prCssPresentationTree(presentation) : nullptr;
    if (tree == nullptr)
        return false;
    PrDomElement* host = element != nullptr ? editingHost(element) : nullptr;
    PrLayoutNode root = host != nullptr ? cssPresentationBox(presentation, host) : PrLayoutNode(kPrLayoutNodeNone);
    if (root == kPrLayoutNodeNone)
        root = prLayoutTreeRoot(tree);
    *out = SelectableText{
        .presentation = presentation,
        .tree = tree,
        .root = root,
        .filter = cssPresentationTextFilter(presentation, CssText_Selectable),
        .geometry = {},
    };
    out->geometry = prLayoutTextGeometry(tree, root, &out->filter);
    return true;
}

// Writes `point`, in the viewport of the text's document, to `out` in the geometry's space: it maps through the
// transforms and scrolls of the text box nearest the point. Returns false if no text is near it.
bool geometryPoint(const SelectableText& text, PrVec2 point, PrVec2* out) {
    PrLayoutVec at = prLayoutVecFromPx(point);
    PrLayoutTextPosition near{};
    PrLayoutVec local{};
    PrLayoutRect box{};
    if (!prLayoutTextPositionFromPoint(text.tree, text.root, at, PrLayoutCoordinates_Viewport, &text.filter, &near) ||
            !prLayoutNodeLocalPoint(text.tree, near.node, at, &local) ||
            prLayoutNodeBoxes(text.tree, near.node, PrLayoutCoordinates_Layout, &box, 1) == 0)
        return false;
    *out = prLayoutVecToPx(PrLayoutVec{box.left + local.x, box.top + local.y});
    return true;
}

// Writes to `out` the position of the text that the boundary point `at` stands at, or else the nearest after it, or
// else before it. Returns false if the text has none.
bool textPositionAt(const SelectableText& text, DomBoundary at, PrTextPosition* out) {
    PrLayoutTextPosition position{};
    if (!cssPresentationTextPosition(text.presentation, at, true, CssText_Selectable, nullptr, &position) &&
            !cssPresentationTextPosition(text.presentation, at, false, CssText_Selectable, nullptr, &position))
        return false;
    *out = PrTextPosition{position.node, position.offset, PrTextAffinity_Downstream};
    return true;
}

// Writes to `out` the selection of the text that the range from `start` to `end` holds, its anchor at the start unless
// `backward`. A range that holds no text is the position at its start. Returns false if the text has no position.
bool textSelectionOf(const SelectableText& text, DomBoundary start, DomBoundary end, bool backward, PrTextSelection* out) {
    PrLayoutTextPosition low{};
    PrLayoutTextPosition high{};
    *out = PrTextSelection{};
    bool collapsed = start.node == end.node && start.offset == end.offset;
    if (collapsed || !cssPresentationTextRange(text.presentation, start, end, CssText_Selectable, &low, &high)) {
        if (!textPositionAt(text, start, &out->anchor))
            return false;
        out->focus = out->anchor;
        return true;
    }
    PrTextPosition first{low.node, low.offset, PrTextAffinity_Downstream};
    PrTextPosition last{high.node, high.offset, PrTextAffinity_Downstream};
    out->anchor = backward ? last : first;
    out->focus = backward ? first : last;
    return true;
}

// Writes to `out` the boundary point of the document tree that a position of the text stands at. A position in a shadow
// tree stands at its host's start or, if `end`, its end. Returns false if the position shows no Text node's data.
bool boundaryOf(const SelectableText& text, PrTextPosition at, bool end, DomBoundary* out) {
    if (!cssPresentationBoundary(text.presentation, PrLayoutTextPosition{PrLayoutNode(at.node), at.offset}, out))
        return false;
    for (const PrDomShadowRoot* shadow = domNodeShadowRoot(domNodeRoot(out->node));
            shadow != nullptr && shadow->host->parent != nullptr; shadow = domNodeShadowRoot(domNodeRoot(out->node))) {
        *out = DomBoundary{shadow->host->parent, domNodeIndex(shadow->host) + (end ? 1 : 0)};
    }
    return true;
}

// Writes the anchor and the focus of the document tree that a selection of the text stands at. Returns false as
// boundaryOf does.
bool boundariesOf(const SelectableText& text, PrTextSelection selection, DomBoundary* anchor, DomBoundary* focus) {
    PrTextPosition start{};
    PrTextPosition end{};
    prTextSelectionRange(&text.geometry, selection, &start, &end);
    bool backward = start.node != selection.anchor.node || start.offset != selection.anchor.offset;
    DomBoundary low{};
    DomBoundary high{};
    if (!boundaryOf(text, start, false, &low) || !boundaryOf(text, end, true, &high))
        return false;
    *anchor = backward ? high : low;
    *focus = backward ? low : high;
    return true;
}

// Returns a new live range of `document` from `start` to `end`, which the caller releases, or null if either is not a
// boundary point of the document any longer.
PrDomRange* PR_NULLABLE newRange(PrDomDocument* document, DomBoundary start, DomBoundary end) {
    PrDomRange* range = prDomRangeCreate(document);
    if (prDomRangeSetStart(range, start.node, start.offset) != PrStatus_Ok ||
            prDomRangeSetEnd(range, end.node, end.offset) != PrStatus_Ok) {
        prDomRangeRelease(range);
        return nullptr;
    }
    return range;
}

// Makes the view's selection that of `document`, emptying that of the document that held it before, which the user
// selects in no longer.
void selectIn(HtmlView* v, PrDomDocument* document) {
    if (v->selectionDocument == document)
        return;
    if (v->selectionDocument != nullptr)
        prDomSelectionRemoveAllRanges(prDomDocumentSelection(v->selectionDocument));
    dropSelection(v);
    v->selectionDocument = document;
    prDomNodeRetain(prDomDocumentAsNode(document));
}

// Gives the selection of `document` a new range from `anchor` to `focus`, which the view holds. Returns false if either
// is no longer a boundary point of the document.
bool setSelection(HtmlView* v, PrDomDocument* document, DomBoundary anchor, DomBoundary focus) {
    selectIn(v, document);
    PrDomRange* range = prDomRangeCreate(document);
    PrDomSelection* selection = prDomDocumentSelection(document);
    if (prDomSelectionSetBaseAndExtent(selection, anchor.node, anchor.offset, focus.node, focus.offset, range) !=
            PrStatus_Ok) {
        prDomRangeRelease(range);
        return false;
    }
    prDomRangeRelease(v->selectionRange);
    v->selectionRange = range;
    return true;
}

// Selects from `anchor` to `focus` in `document` as the user asks to at `time`. A selection that is empty or collapsed
// first fires selectstart at the node where the new selection starts, and stays as it is if a listener cancels it
// (selection-api/#selectstart-event). Returns true if the selection changed.
bool userSelect(HtmlView* v, PrDomDocument* document, DomBoundary anchor, DomBoundary focus, PrClockTime time) {
    if (prDomSelectionIsCollapsed(prDomDocumentSelection(document))) {
        DomBoundary start = domBoundaryCompare(anchor, focus) <= 0 ? anchor : focus;
        PrDomNode* target = start.node;
        domNodeHold(target);
        PrDomEventInit init{.bubbles = true, .cancelable = true, .timeStamp = time};
        PrDomEvent* event = prDomEventCreate("selectstart", &init);
        bool proceed = dispatchTrusted(prDomNodeAsEventTarget(target), event);
        prDomEventRelease(event);
        domNodeUnhold(target);
        if (!proceed)
            return false;
    }
    return setSelection(v, document, anchor, focus);
}

// Collapses the document's selection before a text control that a press goes into, which selects in the control and not
// in the document, as focusing the control does in browsers.
void collapseBefore(HtmlView* v, PrDomElement* element) {
    PrDomNode* parent = element->parent;
    if (parent == nullptr || domNodeShadowRoot(domNodeRoot(element)) != nullptr)
        return;
    DomBoundary before{parent, domNodeIndex(element)};
    v->selecting = false;
    setSelection(v, element->document, before, before);
}

// Returns true if a press on `element` leaves its document's selection alone: on a link, an image or a draggable
// element, which a drag would move rather than select in, on replaced content such as a canvas, which holds no text, on
// a widget other than a text control, or on text that user-select keeps from being selected.
bool pressKeepsSelection(PrCssPresentation* presentation, const PrDomElement* element) {
    PrLayoutTree* tree = prCssPresentationTree(presentation);
    PrLayoutNode box = cssPresentationBox(presentation, element);
    if (tree != nullptr && box != kPrLayoutNodeNone && prLayoutNodeIsValid(tree, box) &&
            prLayoutNodeKind(tree, box) == PrLayoutNodeKind_Replaced)
        return true;
    for (const PrDomNode* at = element; at != nullptr; at = domShadowIncludingParent(at)) {
        const PrDomElement* ancestor = domElementFromNode(at);
        if (ancestor == nullptr)
            continue;
        if (isLink(ancestor) || (ancestor->space == PrDomNamespace_Html &&
                prHtmlElementDraggable(static_cast<const PrHtmlElement*>(ancestor))))
            return true;
    }
    return inWidget(presentation, element) || !cssPresentationSelectable(presentation, element);
}

// Runs a press of the primary button at `point` of the viewport of `element`'s document on its text: one press places a
// caret, two select a word, and three a paragraph. Shift extends the selection from its anchor. A drag from the press
// goes on to select (dragDocument).
void pressDocument(HtmlView* v, PrDomElement* element, PrVec2 point, const PrAppEvent* event) {
    v->selecting = false;
    PrDomDocument* document = element->document;
    PrCssPresentation* presentation = presentationOfDocument(v, document);
    if (presentation == nullptr || pressKeepsSelection(presentation, element))
        return;
    SelectableText text{};
    if (!openText(v, document, element, &text))
        return;
    PrDomSelection* selection = prDomDocumentSelection(document);
    PrDomRange* current = prDomSelectionRangeCount(selection) != 0 ? prDomSelectionRange(selection) : nullptr;
    bool extend = (event->modifiers & PrAppModifierFlag_Shift) != 0 && current != nullptr;
    PrTextUnit unit = PrTextUnit_Character;
    if (!extend && v->presses == 2)
        unit = PrTextUnit_Word;
    else if (!extend && v->presses >= 3)
        unit = PrTextUnit_Paragraph;
    PrVec2 at{};
    PrTextSelection pressed{};
    PrTextSelection made{};
    bool found = geometryPoint(text, point, &at);
    if (found && extend) {
        // A press with Shift keeps the anchor, which a drag after it keeps too.
        PrTextSelection now{};
        bool backward = prDomSelectionDirection(selection) == PrDomSelectionDirection_Backwards;
        found = textSelectionOf(text, current->start, current->end, backward, &now);
        pressed = PrTextSelection{.anchor = now.anchor, .focus = now.anchor};
        found = found && prTextSelectionExtendToPoint(&text.geometry, pressed, at, unit, &made);
    } else if (found) {
        found = prTextSelectionAtPoint(&text.geometry, at, unit, &made);
        pressed = made;
    }
    DomBoundary anchor{};
    DomBoundary focus{};
    DomBoundary low{};
    DomBoundary high{};
    if (!found || !boundariesOf(text, made, &anchor, &focus) || !boundariesOf(text, pressed, &low, &high)) {
        // A document with no text to select has an empty selection.
        if (!found && current != nullptr && !extend)
            prDomSelectionRemoveAllRanges(selection);
        prTextGeometryReset(&text.geometry);
        return;
    }
    prTextGeometryReset(&text.geometry);
    if (domBoundaryCompare(low, high) > 0) {
        DomBoundary swap = low;
        low = high;
        high = swap;
    }
    if (!userSelect(v, document, anchor, focus, event->time))
        return;
    prDomRangeRelease(v->selectionUnit);
    v->selectionUnit = newRange(document, low, high);
    v->unit = unit;
    v->selecting = v->selectionUnit != nullptr;
    v->hasSelectionGoal = false;
}

// Extends the selection that a press in a document's text began to `position`, a point of the view's viewport, keeping
// whole the unit that the press selected.
void dragDocument(HtmlView* v, PrVec2 position) {
    PrDomDocument* document = v->selectionDocument;
    if (!v->selecting || document == nullptr || v->selectionUnit == nullptr)
        return;
    // The point is in the viewport of the document that the press selects in, which a frame's lies inside.
    PrVec2 point = position;
    if (document != documentOf(v)) {
        ViewHit hit = hitAt(v, position);
        if (hit.element == nullptr || hit.element->document != document)
            return;
        point = hit.point;
    }
    PrDomElement* pressed = v->pressed != nullptr && v->pressed->document == document ? v->pressed : nullptr;
    SelectableText text{};
    if (!openText(v, document, pressed, &text))
        return;
    PrVec2 at{};
    PrTextSelection initial{};
    PrTextSelection made{};
    DomBoundary anchor{};
    DomBoundary focus{};
    const PrDomRange* unit = v->selectionUnit;
    bool found = geometryPoint(text, point, &at) && textSelectionOf(text, unit->start, unit->end, false, &initial) &&
        prTextSelectionExtendToPoint(&text.geometry, initial, at, v->unit, &made) && boundariesOf(text, made, &anchor, &focus);
    prTextGeometryReset(&text.geometry);
    if (found)
        setSelection(v, document, anchor, focus);
}

// Runs what a key does to the selection of the document's text, and returns true if it does anything: the shortcut that
// selects all selects the editing host's children or the body's, the one that copies writes the selection's text as
// rendered to the clipboard, and an arrow with Shift extends the selection as the motion moves its focus.
bool selectionKey(HtmlView* v, PrDomElement* target, const PrAppEvent* event) {
    bool extend = false;
    PrTextEditCommand command = prTextEditCommandFromKey(event, &extend);
    PrDomDocument* document = target->document;
    PrDomSelection* selection = prDomDocumentSelection(document);
    if (command == PrTextEditCommand_SelectAll) {
        PrDomElement* host = editingHost(target);
        PrDomElement* scope = host != nullptr ? host : domDocumentBody(document);
        if (scope == nullptr)
            scope = domDocumentElement(document);
        if (scope == nullptr)
            return false;
        DomBoundary start{scope, 0};
        DomBoundary end{scope, domNodeLength(scope)};
        if (userSelect(v, document, start, end, event->time))
            v->hasSelectionGoal = false;
        return true;
    }
    if (command == PrTextEditCommand_Copy) {
        if (prDomSelectionIsCollapsed(selection))
            return false;
        PrRawString text = prCssSelectionToString(selection);
        copyText(v, target, event->time, false, prRawStringView(&text));
        prRawStringReset(&text);
        return true;
    }
    PrDomRange* current = prDomSelectionRangeCount(selection) != 0 ? prDomSelectionRange(selection) : nullptr;
    if (!extend || current == nullptr)
        return false;
    DomBoundary anchorAt{};
    DomBoundary focusAt{};
    domSelectionAnchor(selection, &anchorAt);
    domSelectionFocus(selection, &focusAt);
    SelectableText text{};
    if (!openText(v, document, domElementFromNode(focusAt.node), &text))
        return false;
    bool backward = prDomSelectionDirection(selection) == PrDomSelectionDirection_Backwards;
    PrTextSelection now{};
    bool moved = false;
    DomBoundary shownAnchor{};      // where the text stands the anchor, which the selection keeps as it was
    DomBoundary focus{};
    if (textSelectionOf(text, current->start, current->end, backward, &now)) {
        bool sameFocus = focusAt.node == v->goalFocus.node && focusAt.offset == v->goalFocus.offset;
        now.hasGoal = v->hasSelectionGoal && sameFocus;
        now.goal = v->selectionGoal;
        PrTextMotion motion = prTextEditMotionFromCommand(&text.geometry, now.focus, command,
            PrTextEditArrowMotion_Logical);
        if (motion != PrTextMotion_None) {
            PrTextSelection next = prTextSelectionMove(&text.geometry, now, motion, PrTextSelectionMove_Extend);
            moved = boundariesOf(text, next, &shownAnchor, &focus);
            v->selectionGoal = next.goal;
            v->hasSelectionGoal = next.hasGoal;
        }
    }
    prTextGeometryReset(&text.geometry);
    if (!moved)
        return false;
    // A motion that leaves the focus where it was, at the edge of the text, changes nothing.
    if (focus.node == focusAt.node && focus.offset == focusAt.offset)
        return true;
    if (userSelect(v, document, anchorAt, focus, event->time))
        v->goalFocus = focus;
    return true;
}

// Returns the presentation that shows the caret, or null if no caret is shown or its document's presentation is gone.
PrCssPresentation* PR_NULLABLE caretPresentationOf(const HtmlView* v) {
    return v->caretDocument != nullptr ? cssPresentationOf(v->caretDocument) : nullptr;
}

// Finds where the caret stands in the last layout, in the viewport's coordinates. Returns false if no caret is shown,
// or the layout no longer holds it.
bool caretAt(const HtmlView* v, PrLayoutRect* rect) {
    PrCssPresentation* shown = caretPresentationOf(v);
    PrLayoutTree* tree = shown != nullptr ? prCssPresentationTree(shown) : nullptr;
    return tree != nullptr && prLayoutNodeIsValid(tree, v->caretNode) &&
        prLayoutNodeTextCaret(tree, v->caretNode, v->caretShownAt, v->caretAffinity, PrLayoutCoordinates_Viewport, rect);
}

// Finds where the caret of the text control being edited stands in the last layout.
void placeTextInput(HtmlView* v) {
    v->hasTextInput = false;
    PrLayoutRect rect{};
    if (caretAt(v, &rect)) {
        v->textInput = prLayoutRectToPx(rect);
        v->hasTextInput = true;
    }
}

// Returns the blink of the caret at the time of the last frame. A host that posts no frames sees a steady caret.
PrTextEditCaretBlink caretBlink(const HtmlView* v) {
    if (prClockTimeIsNone(v->time))
        return PrTextEditCaretBlink{.on = true, .next = prClockTimeNone()};
    return prTextEditCaretBlinkAt(v->caretActivity, v->time);
}

// Returns true if the caret stands in the on part of its blink.
bool caretBlinksOn(const HtmlView* v) {
    return v->page->preferences.reducedMotion || caretBlink(v).on;
}

// Shows the selection and the caret of the focused editable text control, and clears those of the last one.
void showTextControl(HtmlView* v) {
    PrDomElement* target = keyTarget(v);
    // The focused element can become editable or not, or get another box, while it keeps the focus. Its document's
    // presentation is brought up to date first, so that its box is there to mark.
    if (target != nullptr && presentationOfDocument(v, target->document) != nullptr)
        htmlFocusUpdateEdited(target->document);
    bool editing = target != nullptr && target == target->document->focused && htmlTextControlIsEditable(target);
    PrCssPresentation* shown = editing ? presentationOfDocument(v, target->document) : nullptr;
    PrLayoutNode node = shown != nullptr ? prCssPresentationFieldText(shown, target) : kPrLayoutNodeNone;
    PrLayoutTree* tree = shown != nullptr ? prCssPresentationTree(shown) : nullptr;
    PrCssPresentation* last = caretPresentationOf(v);
    if (last != nullptr && (last != shown || v->caretNode != node)) {
        PrLayoutTree* lastTree = prCssPresentationTree(last);
        prLayoutTreeSetCarets(lastTree, nullptr, 0);
        if (prLayoutNodeIsValid(lastTree, v->caretNode))
            prLayoutNodeSetHighlights(lastTree, v->caretNode, nullptr, 0);
    }
    PrDomDocument* document = node != kPrLayoutNodeNone ? target->document : nullptr;
    if (document != v->caretDocument) {
        if (document != nullptr)
            prDomNodeRetain(prDomDocumentAsNode(document));
        if (v->caretDocument != nullptr)
            prDomNodeRelease(prDomDocumentAsNode(v->caretDocument));
        v->caretDocument = document;
    }
    v->caretNode = node;
    v->hasTextInput = false;
    if (node == kPrLayoutNodeNone)
        return;
    const DomControl* control = domTextControlSync(target);
    PrTextEditSelection s = prTextEditViewSelections(control->view)[0];
    bool masked = prCssPresentationFieldMasked(shown, target);
    PrStringView text = domControlText(control);
    v->caretShownAt = shownOffset(masked, text, s.caret);
    v->caretShown = caretBlinksOn(v);
    v->caretCollapsed = s.anchor == s.caret;
    v->caretAffinity = s.affinity;
    if (s.anchor != s.caret) {
        PrColor16 color{};
        PrColor16 background{};
        prCssPresentationSelectionColors(shown, target, &color, &background);
        PrLayoutHighlight selection{
            .start = shownOffset(masked, text, prTextEditSelectionStart(s)),
            .end = shownOffset(masked, text, prTextEditSelectionEnd(s)),
            .color = color,
            .background = background,
        };
        prLayoutNodeSetHighlights(tree, node, &selection, 1);
        prLayoutTreeSetCarets(tree, nullptr, 0);
    } else {
        prLayoutNodeSetHighlights(tree, node, nullptr, 0);
        PrLayoutCaret caret{
            .position = {node, v->caretShownAt},
            .affinity = s.affinity,
            .color = prCssPresentationCaretColor(shown, target),
        };
        prLayoutTreeSetCarets(tree, &caret, v->caretHidden ? 0 : 1);
        prLayoutTreeSetCaretsHidden(tree, !v->caretShown);
    }
    v->caretOffset = s.caret;
    v->caretAnchor = s.anchor;
    placeTextInput(v);
}

// Brings the caret that the user moved into view, where the document's layout places it.
void revealCaret(HtmlView* v) {
    v->reveal = false;
    PrDomElement* target = keyTarget(v);
    PrCssPresentation* edited = target != nullptr ? presentationOfDocument(v, target->document) : nullptr;
    if (edited == nullptr)
        return;
    cssPresentationFlush(edited);
    showTextControl(v);
    PrLayoutRect rect{};
    if (!caretAt(v, &rect))
        return;
    rect.right = rect.left + prLayoutUnitFromPx(1);
    prCssPresentationReveal(caretPresentationOf(v), v->caretNode, rect);
}

// Returns true if the focused text control's caret or selection differs from what the view last showed: the caret
// turned in its blink, or a script or the user moved the selection.
bool caretChanged(HtmlView* v) {
    if (v->caretDocument != nullptr && v->caretCollapsed && caretBlinksOn(v) != v->caretShown)
        return true;
    PrDomElement* edited = keyTarget(v);
    if (v->caretDocument == nullptr || edited == nullptr || !htmlTextControlIsEditable(edited))
        return false;
    PrTextEditSelection s = prTextEditViewSelections(domTextControlSync(edited)->view)[0];
    return s.anchor != v->caretAnchor || s.caret != v->caretOffset;
}

// Extends the selection that a press of the primary button began to where the pointer moved since, once for all of its
// moves since the last drag, as their pointermove is fired once (hover). A drag from a press in an editable text
// control, on a page of a PDF, or in a document's text extends its selection.
void drag(HtmlView* view) {
    if (!view->dragDue)
        return;
    view->dragDue = false;
    PrDomElement* pressed = view->pressed;
    if ((view->buttons & buttonBit(0)) == 0 || pressed == nullptr)
        return;
    PrVec2 position = view->lastMove.pointer.position;
    if (htmlTextControlIsEditable(pressed))
        dragText(view, pressed, position, view->lastMove.time);
    else if (htmlPdfIsPage(pressed))
        dragPdf(view, pressed, position);
    else
        dragDocument(view, position);
}

// Returns true if the view has something that only a frame shows (htmlViewWantsFrame). It changes nothing, and finds no
// pages: the compositor holds scrolls only for the embeds that the last frame committed, which the view still holds.
bool wantsFrame(HtmlView* v) {
    if (prHtmlPagePresentation(v->page) == nullptr || prHtmlPageIsRenderBlocked(v->page))
        return false;
    return v->stale || documentOf(v) != v->presented || v->hoverDue || v->dragDue || caretChanged(v) ||
        prAppPanCoasts(v->pan) || prLayoutCompositorHasScrolls(v->compositor, v->embeds.data, v->embeds.count);
}

// Applies what the view took in since its last frame, as a rendering update starts (htmlViewBeginFrame): the offsets
// that the compositor scrolled to, whose scroll events the update fires, one drag for the pointer's moves since the
// last frame, the coast of the last pan, a hover for those moves and for a scroll under the pointer, and a scroll that
// brings the caret that the user moved into view, so the update's scroll steps fire its events. The document is brought
// up to date only for those that read it.
void beginFrame(HtmlView* v) {
    v->frameStarted = prClockNow(prDomAgentClock(v->inbox->agent));
    findPages(v);
    takeScrolls(v);
    PrCssPresentation* presentation = presentationOf(v);
    if (presentation == nullptr || prHtmlPageIsRenderBlocked(v->page))
        return;
    paginate(v, presentation);
    coast(v);
    drag(v);
    if (v->hoverDue) {
        cssPresentationFlush(presentation);
        hover(v);
    }
    if (v->reveal)
        revealCaret(v);
}

// Records the view's documents as the rendering update settled them, and commits them to the compositor as one frame
// (htmlViewPresent): the window's document and each frame's that is not render-blocked, each with its composited
// animations and scroll offsets. A frame whose iframe is gone is dropped from the compositor. Nothing is committed
// while the window's document is render-blocked. The focused text control shows its caret and selection, and the cursor
// follows what the frame shows under the pointer. The presentations time their animations from the time origins of
// their windows (hr-time-3/#sec-time-origin), which each scene's commit gives on the windows' clock, which the
// compositor also reads, except those of scrolled tracks, which are on their scroll's timeline.
void present(HtmlView* v) {
    findPages(v);
    PrCssPresentation* presentation = presentationOf(v);
    if (presentation == nullptr || prHtmlPageIsRenderBlocked(v->page))
        return;
    const PrClock* clock = prDomAgentClock(v->inbox->agent);
    PrClockTime recordStarted = prClockNow(clock);
    PrHtmlViewFrameStats stats{.extent = v->extent};
    v->commitScenes.clear();
    v->tracks.clear();
    v->trackStarts.clear();
    v->scrolls.clear();
    v->scrollStarts.clear();
    v->nextShown.clear();
    for (uint32_t i = 0; i < v->pages.count; ++i) {
        PrHtmlPage* page = v->pages.data[i];
        PrCssPresentation* shown = i == 0 ? presentation : prHtmlPagePresentation(page);
        // A frame that has nothing to show keeps the scene that its slot showed.
        bool committed = shown != nullptr && !prHtmlPageIsRenderBlocked(page);
        PrDomDocument* document = committed ? shown->document : shownDocument(v, v->embeds.data[i]);
        if (document != nullptr) {
            prDomNodeRetain(prDomDocumentAsNode(document));
            v->nextShown.push(HtmlViewShown{v->embeds.data[i], document});
        }
        if (!committed)
            continue;
        // No script runs after the update's last settle, so this finds the document settled unless the view's own steps
        // changed it, and keeps those changes from reaching a frame unsettled.
        prCssPresentationSettle(shown);
        if (i == 0)
            showTextControl(v);
        PrLayoutTree* tree = prCssPresentationTree(shown);
        prLayoutTreeSetMarking(tree, v->marking);
        const PrLayoutScene* scene = prLayoutTreeScene(tree);
        v->trackStarts.push(v->tracks.count);
        uint32_t count = prCssPresentationTracks(shown, nullptr, 0);
        v->tracks.resize(v->tracks.count + count);
        PrLayoutTrack* tracks = v->tracks.data + v->trackStarts.last();
        prCssPresentationTracks(shown, tracks, count);
        v->scrollStarts.push(v->scrolls.count);
        uint32_t scrolls = prLayoutSceneScrolls(tree, scene, nullptr, 0);
        v->scrolls.resize(v->scrolls.count + scrolls);
        prLayoutSceneScrolls(tree, scene, v->scrolls.data + v->scrollStarts.last(), scrolls);
        // The window's document is in its px, which a frame maps to its target, and an embedded one in px of its slot
        // at its zoom.
        bool zoomed = i == 0 && v->embed != 0;
        v->commitScenes.push(PrLayoutCommitScene{
            .embed = v->embeds.data[i],
            .scene = scene,
            .transform = zoomed ? prAffine2Scale(PrVec2{v->zoom, v->zoom}) : prAffine2Identity(),
            .trackCount = count,
            .timelineOrigin = prHtmlPageTimeOrigin(page),
            .scrollCount = scrolls,
        });
        if (i == 0) {
            stats.layout = prLayoutTreeStats(tree);
            stats.laidOut = shown->version != v->presentedVersion;
            v->presentedVersion = shown->version;
            stats.style = cssPresentationTakeFrameStats(shown);
        } else {
            PrCssPresentationStats taken = cssPresentationTakeFrameStats(shown);
            cssPresentationStatsAdd(&stats.framesStyle, &taken);
        }
    }
    // The scenes refer to their tracks and offsets once every scene's are in place, since the arrays move as they grow.
    for (uint32_t i = 0; i < v->commitScenes.count; ++i) {
        PrLayoutCommitScene& committed = v->commitScenes.data[i];
        committed.tracks = committed.trackCount != 0 ? v->tracks.data + v->trackStarts.data[i] : nullptr;
        committed.scrolls = committed.scrollCount != 0 ? v->scrolls.data + v->scrollStarts.data[i] : nullptr;
    }
    // The frames that the last frame showed and this one does not are gone from their slots.
    v->removed.clear();
    for (const HtmlViewShown& last : v->shown) {
        bool kept = false;
        for (uint32_t i = 0; i < v->embeds.count && !kept; ++i)
            kept = v->embeds.data[i] == last.embed;
        if (!kept)
            v->removed.push(last.embed);
        prDomNodeRelease(prDomDocumentAsNode(last.document));
    }
    RawArray<HtmlViewShown> last = v->shown;
    v->shown = v->nextShown;
    v->nextShown = last;
    PrLayoutCommit commit{
        .scenes = v->commitScenes.data,
        .sceneCount = v->commitScenes.count,
        .removed = v->removed.data,
        .removedCount = v->removed.count,
        .scrollsApplied = v->scrollsTaken,
    };
    prLayoutCompositorCommit(v->compositor, &commit);
    for (const PrLayoutCommitScene& committed : v->commitScenes)
        prLayoutSceneRelease(committed.scene);
    stats.documents = v->commitScenes.count;
    v->commitScenes.clear();
    v->stale = false;
    // The frame can put a box with another cursor under a pointer that has not moved, or change the cursor of the box
    // there.
    if (v->pointed && !v->thumbDragging && !v->scrollbarOver)
        v->cursor = cursorOf(hitAt(v, v->pointer));
    placeTextInput(v);
    PrClockTime done = prClockNow(clock);
    stats.millis = done - v->frameStarted;
    stats.presentMillis = done - recordStarted;
    if (v->onPresented != nullptr)
        v->onPresented(v->presentedContext, &stats);
}

// Returns true if an event of `kind` is a pointer's.
bool isPointer(PrAppEventKind kind) {
    return kind == PrAppEventKind_PointerMove || kind == PrAppEventKind_PointerDown || kind == PrAppEventKind_PointerUp ||
        kind == PrAppEventKind_PointerCancel || kind == PrAppEventKind_PointerEnter ||
        kind == PrAppEventKind_PointerLeave;
}

// Handles an event that the compositor treated as `flags` say, as prHtmlViewEvent describes. Input other than a move
// sees the selection that the moves before it dragged.
PrHtmlViewEventResult handleEvent(HtmlView* view, const PrAppEvent* event, ViewEventFlags flags) {
    if (event->kind != PrAppEventKind_PointerMove)
        drag(view);
    // A finger that drags a scrollbar's thumb moves it as the mouse does.
    bool finger = isPointer(event->kind) && !hovers(event->pointer.type) && !view->thumbDragging;
    if (finger && event->kind == PrAppEventKind_PointerMove)
        return moveFinger(view, event);
    if (finger && (event->kind == PrAppEventKind_PointerUp || event->kind == PrAppEventKind_PointerCancel))
        return liftFinger(view, event);
    if (finger && event->kind != PrAppEventKind_PointerDown)
        return PrHtmlViewEventResult_Handled;
    if (event->kind == PrAppEventKind_PointerCancel && !hovers(event->pointer.type))
        return releasePointer(view, event);
    switch (event->kind) {
        case PrAppEventKind_KeyDown:
            return keyDown(view, event);
        case PrAppEventKind_KeyUp:
            return keyUp(view, event);
        case PrAppEventKind_Text:
            return typed(view, event);
        case PrAppEventKind_CompositionUpdate:
        case PrAppEventKind_CompositionEnd:
            return compose(view, event);
        case PrAppEventKind_Paste:
            pasted(view, event);
            return PrHtmlViewEventResult_Handled;
        case PrAppEventKind_PointerMove:
            view->pointer = event->pointer.position;
            view->pointed = hovers(event->pointer.type);
            // A held thumb takes the pointer's moves, and nothing beneath it sees them.
            if (view->thumbDragging) {
                dragThumb(view, event->pointer.position, event->time);
                return PrHtmlViewEventResult_Handled;
            }
            hoverScrollbar(view, event->pointer.position);
            view->hoverDue = true;
            view->moved = true;
            view->lastMove = *event;
            prAppEventSetText(&view->lastMove, PrStringView{nullptr, 0});
            view->dragDue = view->dragDue || ((view->buttons & buttonBit(0)) != 0 && view->pressed != nullptr);
            return PrHtmlViewEventResult_Handled;
        case PrAppEventKind_Scroll:
            return wheel(view, event, flags);
        case PrAppEventKind_PointerDown:
            return pressPointer(view, event);
        case PrAppEventKind_PointerUp:
            return releasePointer(view, event);
        case PrAppEventKind_PointerCancel:
            cancelPointer(view, event);
            return PrHtmlViewEventResult_Handled;
        case PrAppEventKind_PointerLeave:
            leavePointer(view, event);
            return PrHtmlViewEventResult_Handled;
        default:
            return PrHtmlViewEventResult_Ignored;
    }
}

// Returns true if the compositor holds the scenes of the documents as they now are: the view's last frame committed the
// window's document as the last rendering update left it, which left each document of the frame tree as it now is
// (htmlWindowSettled), and how the view shows them has not changed since.
bool settled(const HtmlView* v) {
    PrHtmlWindow* window = prHtmlPageWindow(v->page);
    return !v->stale && prHtmlWindowDocument(window) == v->presented && htmlWindowSettled(window);
}

} // namespace

bool htmlViewWantsFrame(HtmlView* view) {
    return wantsFrame(view);
}

void htmlViewBeginFrame(HtmlView* view) {
    beginFrame(view);
}

void htmlViewPresent(HtmlView* view) {
    present(view);
}

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrHtmlView : HtmlView {};

PrHtmlView* prHtmlViewCreate(const PrHtmlViewDesc* desc) {
    PR_ASSERT(prHtmlPageWindow(desc->page)->parent == nullptr);
    PrHtmlView* v = allocZeroed<PrHtmlView>();
    v->page = desc->page;
    v->compositor = desc->compositor;
    v->embed = desc->embed;
    v->zoom = 1;
    v->extent = desc->page->viewport;
    v->stale = true;
    v->onPresented = desc->presented;
    v->presentedContext = desc->presentedContext;
    v->inbox = allocZeroed<HtmlViewInbox>();
    v->inbox->references.store(1);
    v->inbox->view = v;
    v->inbox->state = v;
    v->inbox->page = v->page;
    v->inbox->agent = prHtmlPageAgent(v->page);
    v->inbox->compositor = v->compositor;
    v->inbox->embed = v->embed;
    PrLayoutScrollerHost host{
        .context = static_cast<HtmlView*>(v),
        .describe = describeLink,
        .move = moveLink,
        .glide = glideLink,
        .heading = headingOfLink,
    };
    v->scroller = prLayoutScrollerCreate(&host);
    PrAppPanOptions pan = prAppPanOptionsDefault();
    v->pan = prAppPanCreate(&pan);
    PR_ASSERT(v->page->view == nullptr);
    v->page->view = v;
    return v;
}

void prHtmlViewDestroy(PrHtmlView* PR_NULLABLE view) {
    if (view == nullptr)
        return;
    if (view->window != nullptr)
        prAppCancel(prAppWindowApp(view->window), static_cast<HtmlView*>(view));
    view->page->view = nullptr;
    view->inbox->view = nullptr;
    view->inbox->state = nullptr;
    releaseInbox(view->inbox);
    release(view);
    releaseSpaced(view);
    dropSelection(view);
    endWheel(view);
    endScrollbar(view);
    if (view->hovered != nullptr)
        domNodeUnhold(prDomElementAsNode(view->hovered));
    if (view->caretDocument != nullptr)
        prDomNodeRelease(prDomDocumentAsNode(view->caretDocument));
    if (view->presented != nullptr)
        prDomNodeRelease(prDomDocumentAsNode(view->presented));
    htmlPointersReset(view->page);
    // The frames' slots, and an embedded document's slot, show nothing once the view is gone.
    view->removed.clear();
    for (const HtmlViewShown& shown : view->shown) {
        if (shown.embed != view->embed)
            view->removed.push(shown.embed);
        prDomNodeRelease(prDomDocumentAsNode(shown.document));
    }
    if (view->embed != 0)
        view->removed.push(view->embed);
    PrLayoutCommit commit{.removed = view->removed.data, .removedCount = view->removed.count};
    if (commit.removedCount != 0)
        prLayoutCompositorCommit(view->compositor, &commit);
    prLayoutScrollerDestroy(view->scroller);
    prAppPanDestroy(view->pan);
    view->panChain.reset();
    for (const HtmlViewFinger& finger : view->fingers)
        domNodeUnhold(prDomElementAsNode(finger.target));
    view->fingers.reset();
    view->chain.reset();
    view->pages.reset();
    view->found.reset();
    view->embeds.reset();
    view->shown.reset();
    view->nextShown.reset();
    view->commitScenes.reset();
    view->tracks.reset();
    view->trackStarts.reset();
    view->scrolls.reset();
    view->scrollStarts.reset();
    view->removed.reset();
    cssPageBoxesReset(view->pageBoxes);
    prMemoryFree(view);
}

void prHtmlViewSetViewport(PrHtmlView* view, PrVec2 extent) {
    if (extent.x != view->extent.x || extent.y != view->extent.y)
        setViewport(view, extent);
}

void prHtmlViewSetZoom(PrHtmlView* view, float zoom) {
    view->stale = view->stale || zoom != view->zoom;
    view->zoom = zoom;
}

void prHtmlViewSetDisplay(PrHtmlView* view, const PrAppDisplay* display) {
    if (display->pixelRatio != view->page->display.pixelRatio)
        view->stale = true;
    prHtmlPageSetDisplay(view->page, display);
}

void prHtmlViewSetUserPreferences(PrHtmlView* view, const PrAppUserPreferences* preferences) {
    prHtmlPageSetUserPreferences(view->page, preferences);
    view->inbox->reducedMotion.store(preferences->reducedMotion);
}

void prHtmlViewSetPointers(PrHtmlView* view, PrAppPointers pointers) {
    prHtmlPageSetPointers(view->page, pointers);
}

void prHtmlViewSetWindow(PrHtmlView* view, PrAppWindow* PR_NULLABLE window) {
    if (view->window != nullptr && view->window != window)
        prAppCancel(prAppWindowApp(view->window), static_cast<HtmlView*>(view));
    view->window = window;
}

void prHtmlViewSetCaretHidden(PrHtmlView* view, bool hidden) {
    view->stale = view->stale || view->caretHidden != hidden;
    view->caretHidden = hidden;
}

void prHtmlViewSetMarking(PrHtmlView* view, PrLayoutMarking marking) {
    view->stale = view->stale || view->marking != marking;
    view->marking = marking;
}

void prHtmlViewSetTime(PrHtmlView* view, PrClockTime time) {
    view->time = time;
}

void prHtmlViewFlush(PrHtmlView* view) {
    PrHtmlWindow* window = prHtmlPageWindow(view->page);
    if (htmlWindowWantsFrame(window))
        htmlWindowRunFrame(window, htmlWindowClockNow(window));
}

void prHtmlViewPrepare(PrHtmlView* view) {
    findPages(view);
    PrCssPresentation* presentation = presentationOf(view);
    if (presentation == nullptr || prHtmlPageIsRenderBlocked(view->page))
        return;
    paginate(view, presentation);
    cssPresentationFlush(presentation);
    if (view->reveal)
        revealCaret(view);
    showTextControl(view);
    if (view->paged)
        cssPresentationSettlePages(presentation);
    else
        cssPresentationFlush(presentation);
}

void prHtmlViewSetPaged(PrHtmlView* view, const PrLayoutPageBox* PR_NULLABLE initial, float gap) {
    // The presentation is found as the view was, so that what follows paginates it once.
    PrCssPresentation* presentation = presentationOf(view);
    view->paged = initial != nullptr;
    view->pageGap = prLayoutUnitFromPx(gap);
    if (initial != nullptr)
        view->initial = *initial;
    // The first page's area is the paper's until the document's @page rules are resolved (prHtmlViewPageCount).
    PrHtmlPrintDesc print{};
    if (initial != nullptr) {
        print.paper = prLayoutVecToPx(initial->extent);
        print.firstArea = prLayoutVecToPx(prLayoutPageBoxArea(initial));
    }
    prHtmlPageSetPrint(view->page, initial != nullptr ? &print : nullptr);
    if (presentation == nullptr)
        return;
    // A view that shows the screen has no page-margin boxes.
    if (!view->paged)
        cssPresentationClearPageMargins(presentation);
    PrLayoutPagination pagination{.box = pageBoxOf, .context = view, .gap = view->pageGap};
    cssPresentationSetPagination(presentation, view->paged ? &pagination : nullptr);
    view->stale = true;
}

uint32_t prHtmlViewPageCount(PrHtmlView* view) {
    PrCssPresentation* presentation = presentationOf(view);
    if (!view->paged || presentation == nullptr || prHtmlPageIsRenderBlocked(view->page))
        return 0;
    paginate(view, presentation);
    PrLayoutTree* tree = prCssPresentationTree(presentation);
    // New page boxes lay the document out again.
    CssPageBoxes boxes{};
    cssPageBoxesResolve(documentOf(view), &view->page->window->media, tree, view->initial, boxes);
    bool same = cssPageBoxesEqual(boxes, view->pageBoxes);
    cssPageBoxesReset(view->pageBoxes);
    view->pageBoxes = boxes;
    // The first page's area is the initial containing block, which styles read before the layout that asks for the
    // page's box. Its name comes from the computed `page` values, which no length relative to the area changes, so the
    // area found from the styles as they are holds once they are restyled for it.
    cssPresentationUpdateBoxes(presentation, prLayoutVecFromPx(htmlPageContainingExtent(view->page)));
    cssPresentationRestyleDeferredContents(presentation);
    PrLayoutPageBox first = cssPageBoxesFind(view->pageBoxes, prLayoutNodeStartPage(tree, presentation->root),
        view->initial);
    PrHtmlPrintDesc print{
        .paper = prLayoutVecToPx(view->initial.extent),
        .firstArea = prLayoutVecToPx(prLayoutPageBoxArea(&first)),
    };
    prHtmlPageSetPrint(view->page, &print);
    PrLayoutPagination pagination{.box = pageBoxOf, .context = view, .gap = view->pageGap};
    if (!same)
        cssPresentationSetPagination(presentation, &pagination);
    prHtmlViewPrepare(view);
    // The margin boxes show what the layout gave each page, such as the page count, and are laid out after the content,
    // which they leave as it is.
    cssPresentationSetPageMargins(presentation, view->pageBoxes, !same);
    prHtmlViewPrepare(view);
    return prLayoutTreePageCount(tree);
}

PrLayoutPage prHtmlViewPage(PrHtmlView* view, uint32_t index) {
    PrCssPresentation* presentation = presentationOf(view);
    PR_ASSERT(presentation != nullptr);
    return prLayoutTreePage(prCssPresentationTree(presentation), index);
}

void prHtmlViewPaintPage(PrHtmlView* view, uint32_t index, PrDrawList* list) {
    PrCssPresentation* presentation = presentationOf(view);
    PR_ASSERT(presentation != nullptr);
    PrLayoutTree* tree = prCssPresentationTree(presentation);
    prLayoutTreeSetMarking(tree, view->marking);
    prLayoutTreePaintPage(tree, index, list);
}

bool prHtmlViewWriteDocument(PrHtmlView* view, PrDrawWriter* writer, PrDrawWriterWriteFn write, void* PR_NULLABLE context) {
    PrCssPresentation* presentation = presentationOf(view);
    if (presentation == nullptr || prHtmlPageIsRenderBlocked(view->page))
        return false;
    PR_PERF_BEGIN(paint, "html.view.paint");
    PrLayoutMarking marking = view->marking;
    prHtmlViewSetMarking(view, PrLayoutMarking_Content);
    RawArray<PrDrawPage> pages;
    if (view->paged) {
        uint32_t count = prHtmlViewPageCount(view);
        for (uint32_t i = 0; i < count; ++i) {
            PrDrawList* list = prDrawListCreate();
            prHtmlViewPaintPage(view, i, list);
            PrLayoutPage printed = prHtmlViewPage(view, i);
            PrLayoutPageSheet sheet = prLayoutPageBoxSheet(&printed.box);
            pages.push(PrDrawPage{
                .list = list,
                .extent = prLayoutVecToPx(sheet.extent),
                .bleed = prLayoutRectToPx(sheet.bleed),
                .trim = prLayoutRectToPx(sheet.trim),
            });
        }
    } else {
        PrDrawList* list = prDrawListCreate();
        prHtmlViewFlush(view);
        prLayoutCompositorPlay(view->compositor, view->embed, prAffine2Identity(), list);
        pages.push(PrDrawPage{.list = list, .extent = view->extent});
    }
    PR_PERF_END(paint);
    PR_PERF_BEGIN(semantics, "html.view.semantics");
    PrSemanticTree* structure = prSemanticTreeCreate(nullptr);
    prHtmlSemanticsAppend(view->page, structure, kPrSemanticRoot, 0);
    prHtmlViewSetMarking(view, marking);
    PrRawString title = prDomDocumentTitle(documentOf(view));
    PrDrawDocumentDesc desc{
        .write = write,
        .context = context,
        .semantics = structure,
        .title = prRawStringView(&title),
        .language = prSemanticTreeNodeDesc(structure, kPrSemanticRoot).language,
    };
    PR_PERF_END(semantics);
    PR_PERF_BEGIN(written, "html.view.write");
    prDrawWriterWrite(writer, &desc, pages.data, pages.count);
    PR_PERF_END(written);
    for (uint32_t i = 0; i < pages.count; ++i)
        prDrawListRelease(const_cast<PrDrawList*>(pages.data[i].list));
    pages.reset();
    prRawStringReset(&title);
    prSemanticTreeDestroy(structure);
    return true;
}

PrAppOutput prHtmlViewOutput(const PrHtmlView* view) {
    // A blinking caret needs a frame when it next turns, whose time the frame posts (prHtmlViewPostFrame). The page's
    // event loop runs its rendering updates of its own accord, and the compositor asks for the frames that show them.
    bool blinks = view->hasTextInput && view->caretCollapsed && !view->caretHidden &&
        !view->page->preferences.reducedMotion;
    return PrAppOutput{
        .cursor = view->cursor,
        .settling = !settled(view),
        .hasTextInput = view->hasTextInput,
        .textInput = view->textInput,
        .frameTime = blinks ? caretBlink(view).next : prClockTimeNone(),
    };
}

PrHtmlViewEventResult prHtmlViewEvent(PrHtmlView* view, const PrAppEvent* event) {
    // The events that the view fires carry the event's time, which their windows read on their own clock.
    PR_ASSERT(event->time.clock == prClockNow(prHtmlPageClock(view->page)).clock);
    findPages(view);
    return handleEvent(view, event, scrollInCompositor(view->inbox, event));
}

bool prHtmlViewMapFromWindow(PrHtmlView* view, PrHtmlWindow* window, PrVec2 point, PrVec2* out) {
    findPages(view);
    PrDVec2 at{double(point.x), double(point.y)};
    for (PrHtmlWindow* frame = window; frame != prHtmlPageWindow(view->page);) {
        PrDomElement* container = htmlFrameContainer(prHtmlWindowDocument(frame));
        PrHtmlWindow* parent = prHtmlWindowParent(frame);
        PrCssPresentation* presentation =
            container != nullptr && parent != nullptr ? presentationOfDocument(view, container->document) : nullptr;
        if (presentation == nullptr)
            return false;
        PrLayoutTree* tree = prCssPresentationTree(presentation);
        PrLayoutNode box = prCssPresentationLayoutNode(presentation, prDomElementAsNode(container));
        if (box == kPrLayoutNodeNone)
            return false;
        PrRect content = prLayoutRectToPx(prLayoutNodeReplacedContent(tree, box));
        at = PrDVec2{at.x + double(content.left), at.y + double(content.top)};
        if (!prLayoutNodeMapFromBox(tree, box, &at, 1))
            return false;
        frame = parent;
    }
    *out = PrVec2{float(at.x), float(at.y)};
    return true;
}

void prHtmlMouseEventResolvePlace(PrDomMouseEvent* event) {
    PrDomMousePlace place{};
    if (!prDomMouseEventPlace(event, &place) || place.resolved)
        return;
    PrDomEvent* base = prDomMouseEventAsEvent(event);
    PrDomElement* element = prDomElementQuery(prDomEventTarget(base));
    PrDomMouseEventInit members = prDomMouseEventMembers(event);
    if (element != nullptr)
        resolvePlace(element, PrVec2{float(members.clientX), float(members.clientY)}, &place);
    place.resolved = true;
    prDomMouseEventSetPlace(event, &place);
}

void prHtmlViewPostEvent(PrHtmlView* view, const PrAppEvent* event) {
    ViewEventFlags flags = scrollInCompositor(view->inbox, event);
    PrStringView text = prAppEventText(event);
    size_t size = text.data != nullptr ? text.size : 0;
    ViewPost* post = newPost(view->inbox, ViewPostKind_Event, size);
    post->event = *event;
    prAppEventSetText(&post->event, PrStringView{nullptr, size});
    post->flags = flags;
    if (size != 0)
        prMemCopy(post + 1, text.data, size);
    prDomAgentPost(view->inbox->agent, applyPost, post);
}

void prHtmlViewPostFrame(PrHtmlView* view, const PrAppFrame* frame, float zoom) {
    ViewPost* post = newPost(view->inbox, ViewPostKind_Frame, 0);
    post->frame = *frame;
    post->zoom = zoom;
    prDomAgentPost(view->inbox->agent, applyPost, post);
}

void prHtmlViewPostTraverse(PrHtmlView* view, int32_t delta) {
    ViewPost* post = newPost(view->inbox, ViewPostKind_Traverse, 0);
    post->delta = delta;
    prDomAgentPost(view->inbox->agent, applyPost, post);
}
