// HTML views: a top-level browsing context's document on a host's screen.

#include "pr/html_view.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/atomic.h"
#include "pr/draw_list.h"
#include "pr/html.h"
#include "pr/html_forms.h"
#include "pr/layout_query.h"
#include "pr/layout_scene.h"
#include "pr/layout_worker.h"
#include "pr/raw_array.h"
#include "pr/text_buffer.h"
#include "pr/text_edit.h"
#include "pr/text_edit_command.h"
#include "pr/text_edit_layout.h"
#include "pr/text_edit_motion.h"
#include "pr/time.h"
#include "pr/unicode_grapheme.h"
#include "pr/utf8.h"

#include "css/src/css_page.h"
#include "css/src/css_presentation.h"
#include "css/src/css_presentation_page.h"
#include "css/src/css_serialize.h"
#include "dom/src/dom_agent.h"
#include "dom/src/dom_control.h"
#include "dom/src/dom_element_state.h"
#include "dom/src/dom_event.h"
#include "dom/src/dom_node.h"
#include "html/src/html_focus.h"
#include "html/src/html_forms.h"
#include "html/src/html_page.h"
#include "html/src/html_window.h"

namespace pr_impl {

namespace {

// The browsing context of an iframe that the view presents in its iframe's slot.
struct ViewFrame {
    PrHtmlPage* page;
    uint64_t embed;                 // the id by which its scenes fill the slot
    PrVec2 extent;                  // its viewport: the iframe's content box in the last scene around it
    bool posted;                    // true if its presentation has a job whose scene the view has not committed
};

// The default size of an iframe's viewport, used until a scene around the iframe gives its size
// (html/#the-iframe-element).
constexpr PrVec2 kFrameExtent{300, 150};

// The least time between the hit tests that keep the cursor up to date with the scenes, in milliseconds.
constexpr double kCursorInterval = 100;

// The part of a view that other threads post to (prHtmlViewPostEvent). The view holds a reference, and so does each
// post that has not run. The view clears `view` as it is destroyed, on the agent's thread, where the posts run.
struct ViewInbox {
    Atomic<uint32_t> references;
    PrHtmlView* PR_NULLABLE view;
    PrHtmlPage* page;
    PrDomAgent* agent;
    PrLayoutCompositor* PR_NULLABLE compositor;
    PrHtmlViewUpdatedFn PR_NULLABLE updated;
    void* PR_NULLABLE updatedContext;
};

struct HtmlView {
    PrHtmlPage* page;

    // A paged view's box of a page before its @page rules apply, the space between its pages, and the page boxes that
    // the rules give its document, which the tree's layout reads (prHtmlViewSetPaged).
    bool paged;
    PrLayoutPageBox initial;
    PrLayoutUnit pageGap;
    CssPageBoxes pageBoxes;

    ViewInbox* inbox;
    PrLayoutCompositor* PR_NULLABLE compositor;
    double jobBudget;
    bool canvasFilled;                           // as the description gives it
    PrLayoutMarking marking;                     // what the trees of its documents mark
    PrCssPresentation* PR_NULLABLE presentation; // the browsing context's presentation, as the view last saw it
    PrVec2 extent;                               // in CSS pixels
    bool posted;                                 // true if the presentation has a job whose scene the view has not
                                                 // committed
    PrVec2 jobExtent;                            // the viewport of the last job posted
    bool changed;                                // true if the viewport or the presentation changed since the last job
                                                 // started
    uint32_t scrollsTaken;                       // the value that prLayoutCompositorTakeScrolls last returned
    RawArray<PrLayoutTrack> tracks;              // scratch: the presentation's composited animations
    RawArray<PrLayoutSceneScroll> scrolls;       // scratch: the offsets that a commit gives
    RawArray<ViewFrame> frames;                  // the iframes' browsing contexts, including nested ones, in the order
                                                 // found
    RawArray<PrHtmlPage*> found;                 // scratch: the frames of one browsing context
    RawArray<PrLayoutSceneEmbed> embeds;         // scratch: the slots of a scene

    // The pointer's state: its position as the document last saw it, the element that it hovers, and the element that
    // the main button was pressed on, each in the innermost document that the pointer is over. The view holds the
    // hovered and the pressed elements.
    PrVec2 pointer;
    bool pointed;                   // true once the pointer has been over the view
    bool cursorStale;               // true if a committed scene may have changed the cursor under the pointer
    double cursorTested;            // when the hit test for the last such scene ran
    bool hoverDue;                  // true if the pointer moved, or the document scrolled under it, since last hovering
    bool moved;                     // true if the pointer moved since last hovering, which reports it with mousemove
    PrAppEvent lastMove;            // the last move of the pointer, without its text
    PrDomElement* PR_NULLABLE hovered;
    PrDomElement* PR_NULLABLE pressed;
    uint16_t buttons;               // the buttons held, as bits of MouseEvent's buttons
    PrAppCursor cursor;             // the cursor at the pointer, as of the last hover or the last hit test of a commit

    // The keyboard's state: the code and modifiers of the last key pressed, and the element that Space pressed, which
    // the view holds.
    PrAppKeyCode keyCode;
    PrDomModifiers keyModifiers;
    PrDomElement* PR_NULLABLE spaced;

    // The tree and the text node that show the focused text control's selection and caret, the caret's offset, and
    // where the caret stands.
    PrLayoutTree* PR_NULLABLE caretTree;
    PrCssPresentation* PR_NULLABLE caretPresentation;   // the presentation of `caretTree`
    PrLayoutNode caretNode;
    uint32_t caretOffset;
    uint32_t caretAnchor;
    uint32_t caretShownAt;          // the caret's offset in the text that the field shows
    PrLayoutTextAffinity caretAffinity;
    PrRect textInput;
    bool hasTextInput;

    // The layout tree and the node of the focused element that takes text input. The tree shows that node as edited
    // (prLayoutTreeSetEdited).
    PrLayoutTree* PR_NULLABLE editedTree;
    PrLayoutNode editedNode;
    bool caretCollapsed;            // true if the control has a caret rather than a selection
    bool caretShown;                // true if the caret stands in the on part of its blink
    bool caretHidden;               // true if the host keeps the caret out of renders
    bool reveal;                    // true if the user moved the caret, which comes into view
    bool revealPosted;              // true if the job posted last holds that caret, and brings it into view
    double time;                    // the time of the last frame
    double caretActivity;           // when the user last moved the caret, which its blink counts from

    // The presses of the sequence of the last press of the primary button, and what it selected in a text control.
    uint32_t presses;
    const PrDomElement* PR_NULLABLE pressElement;   // compared only: it may be gone
    PrTextEditUnit unit;
    uint32_t unitLow;
    uint32_t unitHigh;

    PrAppWindow* PR_NULLABLE window; // whose application's clipboard the view reads and writes

    bool typing;                    // true from a keydown that no listener canceled until its text or its release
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

    // The scroll container that the sequence's first moving wheel scrolled, in the document `wheelDocument`, which the
    // view holds while the sequence lasts. It takes the rest of the sequence alone, so that a gesture scrolls one
    // container, and stops at its end.
    PrDomDocument* PR_NULLABLE wheelDocument;
    PrLayoutNode wheelScroller;

    // The scrollbar that the pointer is over, if `scrollbarOver`, of the scroll container `scrollbarNode` in the
    // document `scrollbarDocument`, which the view holds, and the drag of its thumb that the primary button holds, if
    // `thumbDragging`: the offset at the press, and where along the axis the press was.
    PrDomDocument* PR_NULLABLE scrollbarDocument;
    PrDomElement* PR_NULLABLE scrollbarElement;     // the container's element, or the root's for the viewport, held
    PrLayoutNode scrollbarNode;
    PrLayoutScrollbarHit scrollbarHit;
    bool scrollbarOver;
    bool thumbDragging;
    PrLayoutVec thumbStart;
    float thumbOrigin;
    double scrollbarFrame;          // when a scrollbar's fade next needs a frame, or zero
};

PrDomDocument* documentOf(HtmlView* v) {
    return prHtmlWindowDocument(prHtmlPageWindow(v->page));
}

// Returns the browsing context's presentation, which a navigation replaces, with the view's job budget set on it.
PrCssPresentation* PR_NULLABLE presentationOf(HtmlView* v) {
    PrCssPresentation* presentation = prHtmlPagePresentation(v->page);
    if (presentation != v->presentation) {
        v->presentation = presentation;
        v->posted = false;
        v->changed = true;
        if (presentation != nullptr)
            prCssPresentationSetJobBudget(presentation, v->jobBudget);
    }
    return presentation;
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
    v->changed = true;
}

// Returns the frame whose scenes fill the slots of `embed`, or null if there is none.
ViewFrame* PR_NULLABLE frameOf(HtmlView* v, uint64_t embed) {
    for (uint32_t i = 0; i < v->frames.count; ++i) {
        if (v->frames.data[i].embed == embed)
            return &v->frames.data[i];
    }
    return nullptr;
}

// Returns a frame's presentation, with the view's job budget set on it, or null if the frame's host gives none.
PrCssPresentation* PR_NULLABLE frameRender(HtmlView* v, const ViewFrame& frame) {
    PrCssPresentation* presentation = prHtmlPagePresentation(frame.page);
    if (presentation != nullptr)
        prCssPresentationSetJobBudget(presentation, v->jobBudget);
    return presentation;
}

// Finds the iframes' browsing contexts in the window and in their own windows, and keeps the view's state for those
// that it already knew. Drops what the compositor held for those that are gone.
void findFrames(HtmlView* v) {
    RawArray<ViewFrame> last = v->frames;
    v->frames = {};
    v->frames.push(ViewFrame{v->page, 0, v->extent, false});
    for (uint32_t at = 0; at < v->frames.count; ++at) {
        v->found.clear();
        htmlPageFrames(v->frames.data[at].page, &v->found);
        for (uint32_t i = 0; i < v->found.count; ++i) {
            uint64_t embed = htmlPageEmbed(v->found.data[i]);
            htmlPageFollowFrameScheme(v->frames.data[at].page, v->found.data[i]);
            ViewFrame frame{v->found.data[i], embed, kFrameExtent, false};
            for (uint32_t k = 0; k < last.count; ++k) {
                if (last.data[k].embed == embed)
                    frame = last.data[k];
            }
            v->frames.push(frame);
        }
    }
    // The first entry stood for the window itself while the frames were being found.
    v->frames.erase(0);
    for (uint32_t k = 0; k < last.count; ++k) {
        if (frameOf(v, last.data[k].embed) == nullptr && v->compositor != nullptr)
            prLayoutCompositorRemove(v->compositor, last.data[k].embed);
    }
    last.reset();
}

// Sizes the frames whose slots `scene` holds to those slots, as the scene's layout determined them.
void sizeFrames(HtmlView* v, const PrLayoutScene* scene) {
    uint32_t count = prLayoutSceneEmbeds(scene, nullptr, 0);
    v->embeds.resize(count);
    prLayoutSceneEmbeds(scene, v->embeds.data, count);
    for (uint32_t i = 0; i < count; ++i) {
        ViewFrame* frame = frameOf(v, v->embeds.data[i].embed);
        PrVec2 extent = prLayoutVecToPx(v->embeds.data[i].extent);
        if (frame == nullptr || (frame->extent.x == extent.x && frame->extent.y == extent.y))
            continue;
        frame->extent = extent;
        prHtmlPageSetViewport(frame->page, extent);
        v->changed = true;
    }
}

// Sets `out` to the presentation's scroll offsets for the containers of `scene`.
void sceneScrolls(PrCssPresentation* presentation, const PrLayoutScene* scene, RawArray<PrLayoutSceneScroll>& out) {
    const PrLayoutTree* tree = prCssPresentationTree(presentation);
    out.resize(prLayoutSceneScrolls(tree, scene, nullptr, 0));
    prLayoutSceneScrolls(tree, scene, out.data, out.count);
}

// The maximum number of offsets that the view takes from a presentation at once.
constexpr uint32_t kTakenScrolls = 16;

// Commits the scene that the presentation recorded for `embed`, if it recorded one, with the presentation's composited
// animations and scroll offsets. Sizes the frames whose slots the scene holds. Returns true if it committed a scene.
bool commitScene(HtmlView* v, PrCssPresentation* presentation, uint64_t embed, PrAffine2 transform) {
    const PrLayoutScene* scene = prCssPresentationTakeScene(presentation);
    if (scene == nullptr)
        return false;
    sizeFrames(v, scene);
    if (v->compositor != nullptr) {
        uint32_t count = prCssPresentationTracks(presentation, nullptr, 0);
        v->tracks.resize(count);
        prCssPresentationTracks(presentation, v->tracks.data, count);
        sceneScrolls(presentation, scene, v->scrolls);
        PrLayoutCommit commit{
            .embed = embed,
            .scene = scene,
            .transform = transform,
            .tracks = v->tracks.data,
            .trackCount = count,
            .scrolls = v->scrolls.data,
            .scrollCount = v->scrolls.count,
            .scrollsApplied = v->scrollsTaken,
        };
        prLayoutCompositorCommit(v->compositor, &commit);
    }
    prLayoutSceneRelease(scene);
    return true;
}

// Gives the compositor the offsets that the document of `presentation` scrolled itself to since they were last taken,
// for `embed`. No job is needed for these offsets.
void forwardScrolls(HtmlView* v, PrCssPresentation* presentation, uint64_t embed) {
    PrLayoutSceneScroll taken[kTakenScrolls];
    for (;;) {
        uint32_t count = prCssPresentationTakeScrolls(presentation, taken, kTakenScrolls);
        if (count == 0)
            break;
        if (v->compositor != nullptr)
            prLayoutCompositorSetScrolls(v->compositor, embed, taken, count, v->scrollsTaken);
    }
}

void paintEmbedded(void* PR_NULLABLE context, uint64_t embed, PrLayoutVec extent, PrDrawList* list);

PrColor16 playTree(HtmlView* v, PrCssPresentation* presentation, PrDrawList* list, bool canvasFilled);

// Plays a paged view's pages as its viewport shows them (prHtmlViewSetPaged): each page that the viewport shows on the
// paper of its sheet, with what it shows of its box (prLayoutPageBoxPaint) and its content clipped to its bleed area,
// as prLayoutTreePaintPage records it. Returns the canvas's color.
PrColor16 playPages(HtmlView* v, PrCssPresentation* presentation, PrDrawList* list) {
    PrLayoutTree* tree = prCssPresentationTree(presentation);
    PrLayoutScrollInfo info{};
    prLayoutNodeScrollInfo(tree, kPrLayoutNodeNone, &info);
    PrVec2 port = prLayoutVecToPx(info.portExtent);
    // The scene scrolls the viewport by whole target pixels, and the pages move with it.
    float ratio = v->page->display.pixelRatio > 0 ? v->page->display.pixelRatio : 1;
    PrVec2 scroll = prLayoutVecToPx(info.offset);
    scroll = PrVec2{prF32Round(scroll.x * ratio) / ratio, prF32Round(scroll.y * ratio) / ratio};
    const PrLayoutScene* scene = prLayoutTreeScene(tree);
    PrColor16 canvas = prLayoutSceneCanvasColor(scene);
    prLayoutSceneRelease(scene);
    for (uint32_t i = 0; i < prLayoutTreePageCount(tree); ++i) {
        PrLayoutPage page = prLayoutTreePage(tree, i);
        PrLayoutPageSheet sheet = prLayoutPageBoxSheet(&page.box);
        PrVec2 at = prLayoutVecToPx(page.offset - PrLayoutVec{sheet.trim.left, sheet.trim.top});
        at = PrVec2{at.x - scroll.x, at.y - scroll.y};
        PrRect paper = prRectAt(at, prLayoutVecToPx(sheet.extent));
        if (paper.right <= 0 || paper.bottom <= 0 || paper.left >= port.x || paper.top >= port.y)
            continue;
        prDrawListRect(list, paper, {.color = PrColor{1, 1, 1, 1}, .edges = PrDrawEdges_Snapped});
        prLayoutPageBoxPaint(&page.box, canvas, at, list);
        prDrawListPushClipRect(list, prRectOffset(prLayoutRectToPx(sheet.bleed), at), PrDrawEdges_Snapped);
        playTree(v, presentation, list, true);
        prDrawListPopClip(list);
    }
    return canvas;
}

// Plays the scene of the presentation's tree into `list` at the tree's scroll offsets, with its composited animations
// sampled at the presentation's time and each frame's document in its slot, and without a fill for its canvas if
// `canvasFilled` is true. Returns the scene's canvas color.
PrColor16 playTree(HtmlView* v, PrCssPresentation* presentation, PrDrawList* list, bool canvasFilled) {
    prLayoutTreeSetMarking(prCssPresentationTree(presentation), v->marking);
    const PrLayoutScene* scene = prLayoutTreeScene(prCssPresentationTree(presentation));
    RawArray<PrLayoutSceneScroll> scrolls;
    sceneScrolls(presentation, scene, scrolls);
    RawArray<PrLayoutTrack> tracks;
    tracks.resize(prCssPresentationTracks(presentation, nullptr, 0));
    prCssPresentationTracks(presentation, tracks.data, tracks.count);
    RawArray<PrLayoutSceneEffect> effects;
    double time = cssAnimations(presentation->document).time;
    effects.resize(prLayoutSceneSampleTracks(scene, tracks.data, tracks.count, time, nullptr, 0));
    prLayoutSceneSampleTracks(scene, tracks.data, tracks.count, time, effects.data, effects.count);
    PrLayoutScenePlayOptions options = prLayoutScenePlayOptionsDefault();
    options.effects = effects.data;
    options.effectCount = effects.count;
    options.scrolls = scrolls.data;
    options.scrollCount = scrolls.count;
    // The scrollbars show as the user prefers, and a fade asks for the frames that it needs.
    PrLayoutScrollbarActivity* activity = prCssPresentationScrollbarActivity(presentation);
    prLayoutScrollbarActivityNoteScrolls(activity, scrolls.data, scrolls.count, v->time);
    double next = 0;
    RawArray<PrLayoutScrollbarState> states;
    states.resize(prLayoutScrollbarActivityStates(activity, v->time, nullptr, 0, &options.scrollbarOpacity, &next));
    prLayoutScrollbarActivityStates(activity, v->time, states.data, states.count, &options.scrollbarOpacity, &next);
    options.scrollbars = states.data;
    options.scrollbarCount = states.count;
    if (next != 0 && (v->scrollbarFrame == 0 || next < v->scrollbarFrame))
        v->scrollbarFrame = next;
    options.embed = paintEmbedded;
    options.embedContext = v;
    options.canvasFilled = canvasFilled;
    prLayoutScenePlay(scene, list, &options);
    PrColor16 canvas = prLayoutSceneCanvasColor(scene);
    scrolls.reset();
    states.reset();
    tracks.reset();
    effects.reset();
    prLayoutSceneRelease(scene);
    return canvas;
}

// Applies an offset that the compositor scrolled to, for the window's document or a frame's document.
void applyScroll(void* PR_NULLABLE context, const PrLayoutScroll* scroll) {
    HtmlView* v = static_cast<HtmlView*>(context);
    PrCssPresentation* presentation = nullptr;
    if (scroll->embed == 0)
        presentation = presentationOf(v);
    else if (const ViewFrame* frame = frameOf(v, scroll->embed))
        presentation = frameRender(v, *frame);
    if (presentation != nullptr)
        prCssPresentationSetScroll(presentation, scroll->node, scroll->offset);
}

// Plays a frame's document into its slot in the same way that prHtmlViewPaint records a document: brought up to date on
// the caller's thread, at the slot's extent.
void paintEmbedded(void* PR_NULLABLE context, uint64_t embed, PrLayoutVec extent, PrDrawList* list) {
    HtmlView* v = static_cast<HtmlView*>(context);
    ViewFrame* frame = frameOf(v, embed);
    PrCssPresentation* presentation = frame != nullptr ? frameRender(v, *frame) : nullptr;
    if (presentation == nullptr || prHtmlPageIsRenderBlocked(frame->page))
        return;
    PrVec2 size = prLayoutVecToPx(extent);
    if (size.x != frame->extent.x || size.y != frame->extent.y) {
        frame->extent = size;
        prHtmlPageSetViewport(frame->page, size);
    }
    prHtmlPresentationUpdate(presentation, extent);
    playTree(v, presentation, list, false);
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
    set(documentOf(v), designated(documentOf(v)));
    for (uint32_t i = 0; i < v->frames.count; ++i) {
        PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(v->frames.data[i].page));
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

// Returns true if the used value of the element's user-select is not none (css-ui-4/#content-selection). The value auto
// takes the parent's used value, so the nearest value along the ancestors that is not auto decides.
bool selectable(const PrCssPresentation* presentation, const PrDomElement* element) {
    for (const PrDomNode* at = element; at != nullptr; at = domShadowIncludingParent(at)) {
        const PrDomElement* ancestor = domElementFromNode(at);
        const CssComputedStyle* style = ancestor != nullptr ? cssPresentationStyle(presentation, ancestor) : nullptr;
        if (style == nullptr)
            continue;
        PrCssKeyword value = cssComputedFirstKeyword(style, PrCssProperty_UserSelect);
        if (value != PrCssKeyword_Auto)
            return value != PrCssKeyword_None;
    }
    return true;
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
    bool text = hit.text && selectable(hit.presentation, hit.element) && !inWidget(hit.presentation, hit.element);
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
void fireBoundaries(HtmlView* v, PrDomElement* PR_NULLABLE from, PrDomElement* PR_NULLABLE to, PrVec2 point);

// Hovers the element under the pointer, and takes the cursor there. The pointer's entry and exit fire their boundary
// events, and its move a mousemove, one for the moves since the last hover, as a browser coalesces them into a frame
// (pointerevents4/#mouse-event-order).
void hover(HtmlView* v) {
    v->hoverDue = false;
    bool moved = v->moved;
    v->moved = false;
    ViewHit hit = hitAt(v, v->pointer);
    // The pointer on a scrollbar, or holding its thumb, is over the scrollbar's element, and nothing beneath it.
    bool scrollbar = (v->scrollbarOver || v->thumbDragging) && v->scrollbarElement != nullptr;
    v->cursor = scrollbar ? PrAppCursor_Arrow : cursorOf(hit);
    PrDomElement* element = scrollbar ? v->scrollbarElement : hit.element;
    if (element != v->hovered) {
        PrDomElement* left = v->hovered;
        v->hovered = element;
        if (element != nullptr)
            prDomNodeRetain(prDomElementAsNode(element));
        designate(v, element, prHtmlDocumentSetHover);
        fireBoundaries(v, left, element, hit.point);
        if (left != nullptr)
            prDomNodeRelease(prDomElementAsNode(left));
    }
    if (moved && element != nullptr && domIsConnected(element))
        fireMouse(v, "mousemove", element, hit.point, &v->lastMove);
}

// Scrolls by a wheel of the current sequence. The sequence's first wheel that moves a container scrolls as a user's
// scroll does, and latches the first container that it moved. The rest of the sequence scrolls only that container,
// whose end stops it. `smooth` is PrCssUserScrollFlag_Smooth for a wheel that turns by notches, which scrolls smoothly,
// and zero for a trackpad's, which the system smooths itself.
bool scrollWheel(HtmlView* v, PrDomElement* target, PrVec2 delta, PrCssUserScrollFlags smooth) {
    PrLayoutVec rest = prLayoutVecFromPx(delta);
    if (v->wheelDocument != nullptr) {
        PrCssPresentation* presentation = presentationOfDocument(v, v->wheelDocument);
        return presentation != nullptr &&
            prCssPresentationScrollFrom(presentation, v->wheelScroller, rest, smooth).moved;
    }
    bool moved = false;
    for (PrDomElement* at = target; at != nullptr && rest != PrLayoutVec{}; at = htmlFrameContainer(at->document)) {
        PrCssPresentation* presentation = presentationOfDocument(v, at->document);
        if (presentation == nullptr)
            break;
        PrLayoutNode node = prCssPresentationLayoutNode(presentation, prDomElementAsNode(at));
        PrCssUserScroll scrolled = prCssPresentationScrollFrom(presentation, node, rest, PrCssUserScrollFlag_Chains | smooth);
        if (scrolled.moved && v->wheelDocument == nullptr) {
            v->wheelDocument = at->document;
            prDomNodeRetain(prDomDocumentAsNode(at->document));
            v->wheelScroller = scrolled.mover;
        }
        moved = moved || scrolled.moved;
        rest = scrolled.rest;
    }
    return moved;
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
        prDomNodeRelease(prDomElementAsNode(v->pressed));
    v->pressed = nullptr;
}

// Ends the wheel sequence, and drops the view's hold on its target. Returns the activity of the scrollbars of the
// document of the scrollbar that the pointer is on, or null if none.
PrLayoutScrollbarActivity* PR_NULLABLE scrollbarActivityOf(HtmlView* v) {
    if (v->scrollbarDocument == nullptr)
        return nullptr;
    PrCssPresentation* presentation = presentationOfDocument(v, v->scrollbarDocument);
    return presentation != nullptr ? prCssPresentationScrollbarActivity(presentation) : nullptr;
}

// Tells the activity of the scrollbars where the pointer is on them, at `time`.
void noteScrollbarPointer(HtmlView* v, double time) {
    PrLayoutScrollbarActivity* activity = scrollbarActivityOf(v);
    if (activity == nullptr)
        return;
    bool on = v->scrollbarOver || v->thumbDragging;
    PrLayoutScrollFlags axis = on ? v->scrollbarHit.axis : PrLayoutScrollFlags(0);
    PrLayoutScrollFlags thumb = v->scrollbarHit.part == PrLayoutScrollbarPart_Thumb ? axis : PrLayoutScrollFlags(0);
    prLayoutScrollbarActivityNotePointer(activity, on ? v->scrollbarNode : kPrLayoutNodeNone,
        v->scrollbarOver ? axis : PrLayoutScrollFlags(0), v->scrollbarOver ? thumb : PrLayoutScrollFlags(0),
        v->thumbDragging ? axis : PrLayoutScrollFlags(0), time);
    v->changed = true;
}

// Finds the scrollbar under the pointer at `point`, unless a thumb is held, among those that show: of the scroll
// containers from the element under the point outward, and then of its document's viewport. Tells the activity of the
// document that the pointer leaves, and of the one that it is on.
void hoverScrollbar(HtmlView* v, PrVec2 point, double time) {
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
        PrLayoutScrollbarActivity* activity = prCssPresentationScrollbarActivity(presentation);
        PrLayoutVec p = prLayoutVecFromPx(hit.point);
        auto test = [&](PrLayoutNode node) {
            return prLayoutScrollbarActivityShows(activity, node, time) && prLayoutNodeScrollbarHit(tree, node, p, &at);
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
        noteScrollbarPointer(v, time);
        prDomNodeRelease(prDomDocumentAsNode(v->scrollbarDocument));
        v->scrollbarDocument = nullptr;
        if (v->scrollbarElement != nullptr)
            prDomNodeRelease(prDomElementAsNode(v->scrollbarElement));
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
            prDomNodeRetain(prDomElementAsNode(owner));
        if (v->scrollbarElement != nullptr)
            prDomNodeRelease(prDomElementAsNode(v->scrollbarElement));
        v->scrollbarElement = owner;
    }
    noteScrollbarPointer(v, time);
}

// Scrolls the container of the scrollbar under the pointer to `offset` along the scrollbar's axis, as a user's scroll.
void scrollbarScrollTo(HtmlView* v, float offset) {
    if (v->scrollbarDocument == nullptr)
        return;
    PrCssPresentation* presentation = presentationOfDocument(v, v->scrollbarDocument);
    if (presentation == nullptr)
        return;
    PrLayoutScrollInfo info{};
    if (!prLayoutNodeScrollInfo(prCssPresentationTree(presentation), v->scrollbarNode, &info))
        return;
    PrVec2 now = prLayoutVecToPx(info.offset);
    PrVec2 delta{};
    if (v->scrollbarHit.axis == PrLayoutScrollFlag_X)
        delta.x = offset - now.x;
    else
        delta.y = offset - now.y;
    prCssPresentationScrollFrom(presentation, v->scrollbarNode, prLayoutVecFromPx(delta), 0);
}

// Returns the scroll offset of the container of the scrollbar under the pointer, or false if it has none.
bool scrollbarOffset(HtmlView* v, PrLayoutVec* out) {
    PrCssPresentation* presentation = v->scrollbarDocument != nullptr ? presentationOfDocument(v, v->scrollbarDocument) : nullptr;
    PrLayoutScrollInfo info{};
    if (presentation == nullptr || !prLayoutNodeScrollInfo(prCssPresentationTree(presentation), v->scrollbarNode, &info))
        return false;
    *out = info.offset;
    return true;
}

// Presses the scrollbar under the pointer and holds its thumb for a drag. A press on the track first moves the thumb's
// center to the pointer. Returns false if the pointer is on no scrollbar.
bool pressScrollbar(HtmlView* v, PrVec2 point, double time) {
    hoverScrollbar(v, point, time);
    if (!v->scrollbarOver)
        return false;
    PrLayoutVec offset{};
    if (v->scrollbarHit.part == PrLayoutScrollbarPart_Corner || v->scrollbarHit.perPx == 0 || !scrollbarOffset(v, &offset))
        return true;
    bool x = v->scrollbarHit.axis == PrLayoutScrollFlag_X;
    float along = x ? point.x : point.y;
    if (v->scrollbarHit.part != PrLayoutScrollbarPart_Thumb) {
        PrVec2 at = prLayoutVecToPx(offset);
        scrollbarScrollTo(v, (x ? at.x : at.y) + (along - v->scrollbarHit.thumbCenter) * v->scrollbarHit.perPx);
        v->scrollbarHit.part = PrLayoutScrollbarPart_Thumb;
        scrollbarOffset(v, &offset);
    }
    v->thumbDragging = true;
    v->thumbStart = offset;
    v->thumbOrigin = along;
    noteScrollbarPointer(v, time);
    return true;
}

// Moves the held thumb with the pointer at `point`.
void dragThumb(HtmlView* v, PrVec2 point) {
    bool x = v->scrollbarHit.axis == PrLayoutScrollFlag_X;
    PrVec2 start = prLayoutVecToPx(v->thumbStart);
    float along = x ? point.x : point.y;
    scrollbarScrollTo(v, (x ? start.x : start.y) + (along - v->thumbOrigin) * v->scrollbarHit.perPx);
}

// Lets go of the held thumb.
void releaseThumb(HtmlView* v, PrVec2 point, double time) {
    v->thumbDragging = false;
    noteScrollbarPointer(v, time);
    hoverScrollbar(v, point, time);
}

// Drops the view's hold on the document of the scrollbar under the pointer.
void endScrollbar(HtmlView* v) {
    if (v->scrollbarDocument != nullptr)
        prDomNodeRelease(prDomDocumentAsNode(v->scrollbarDocument));
    v->scrollbarDocument = nullptr;
    if (v->scrollbarElement != nullptr)
        prDomNodeRelease(prDomElementAsNode(v->scrollbarElement));
    v->scrollbarElement = nullptr;
    v->scrollbarOver = false;
    v->thumbDragging = false;
}

void endWheel(HtmlView* v) {
    if (v->wheelTarget != nullptr)
        prDomNodeRelease(prDomElementAsNode(v->wheelTarget));
    v->wheelTarget = nullptr;
    if (v->wheelDocument != nullptr)
        prDomNodeRelease(prDomDocumentAsNode(v->wheelDocument));
    v->wheelDocument = nullptr;
}

// Drops the view's hold on the element that Space pressed.
void releaseSpaced(HtmlView* v) {
    if (v->spaced != nullptr)
        prDomNodeRelease(prDomElementAsNode(v->spaced));
    v->spaced = nullptr;
}

// Dispatches `event` at `target` as an event that the engine fires, which is trusted. Returns true if no listener
// canceled it.
bool dispatchTrusted(PrDomEventTarget* target, PrDomEvent* event) {
    event->trusted = true;
    return domEventDispatch(target, event);
}

// Returns the init of an event that input fires at `target`: one that bubbles, can be canceled if `cancelable`, and
// crosses shadow boundaries, with the window of the target's document as its view.
PrDomUiEventInit inputInit(const PrDomElement* target, bool cancelable) {
    PrDomUiEventInit init = prDomUiEventInitDefault();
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

// Fires a MouseEvent of `type` at `element` for the pointer's action, at `point` in the viewport of the element's
// document.
bool fireMouse(HtmlView* v, PrStringView type, PrDomElement* element, PrVec2 point, const PrAppEvent* event,
        PrDomElement* PR_NULLABLE related) {
    PrDomMouseEventInit init = prDomMouseEventInitDefault();
    init.ui = inputInit(element, true);
    // mouseenter and mouseleave neither bubble nor cross shadow boundaries, and cannot be canceled.
    if (type == "mouseenter" || type == "mouseleave") {
        init.ui.event.bubbles = false;
        init.ui.event.cancelable = false;
        init.ui.event.composed = false;
    }
    init.relatedTarget = related != nullptr ? prDomNodeAsEventTarget(prDomElementAsNode(related)) : nullptr;
    init.ui.detail = (type == "mousedown" || type == "mouseup") && v->presses != 0 ? int32_t(v->presses) : 1;
    init.screenX = double(event->pointer.position.x);
    init.screenY = double(event->pointer.position.y);
    init.clientX = double(point.x);
    init.clientY = double(point.y);
    init.button = mouseButtonOf(event->pointer.button);
    init.buttons = v->buttons;
    init.modifiers = modifiersOf(event->modifiers);
    PrDomMouseEvent* mouse = prDomMouseEventCreate(type, &init);
    bool proceed = dispatchTrusted(prDomNodeAsEventTarget(prDomElementAsNode(element)), prDomMouseEventAsEvent(mouse));
    prDomEventRelease(prDomMouseEventAsEvent(mouse));
    return proceed;
}

// Returns true if `ancestor` is a shadow-including inclusive ancestor of `node`.
bool includesShadow(const PrDomNode* ancestor, const PrDomNode* node) {
    for (const PrDomNode* at = node; at != nullptr; at = domShadowIncludingParent(at)) {
        if (at == ancestor)
            return true;
    }
    return false;
}

// Fires the boundary events of the pointer's move from `from` to `to`, either of which may be null
// (pointerevents4/#mouse-event-order): mouseout at the element left, and mouseleave at it and each of its
// shadow-including ancestors that does not hold the element entered, innermost first; then mouseover at the element
// entered, and mouseenter at each of its ancestors that does not hold the element left, outermost first. An element
// that left the document hears nothing.
void fireBoundaries(HtmlView* v, PrDomElement* PR_NULLABLE from, PrDomElement* PR_NULLABLE to, PrVec2 point) {
    const PrAppEvent* event = &v->lastMove;
    if (from != nullptr && domIsConnected(from)) {
        fireMouse(v, "mouseout", from, point, event, to);
        for (PrDomNode* at = prDomElementAsNode(from); at != nullptr; at = domShadowIncludingParent(at)) {
            PrDomElement* element = domElementFromNode(at);
            if (to != nullptr && includesShadow(at, prDomElementAsNode(to)))
                break;
            if (element != nullptr)
                fireMouse(v, "mouseleave", element, point, event, to);
        }
    }
    if (to == nullptr || !domIsConnected(to))
        return;
    fireMouse(v, "mouseover", to, point, event, from);
    RawArray<PrDomElement*> entered;
    for (PrDomNode* at = prDomElementAsNode(to); at != nullptr; at = domShadowIncludingParent(at)) {
        if (from != nullptr && includesShadow(at, prDomElementAsNode(from)))
            break;
        if (PrDomElement* element = domElementFromNode(at))
            entered.push(element);
    }
    for (uint32_t i = entered.count; i > 0; --i) {
        if (domIsConnected(entered.data[i - 1]))
            fireMouse(v, "mouseenter", entered.data[i - 1], point, event, from);
    }
    entered.reset();
}

// Fires a synthetic click at `element`, as a key activates it (html/#fire-a-synthetic-pointer-event). The click runs
// the element's activation behavior.
void fireClick(PrDomElement* element, PrDomModifiers modifiers) {
    PrDomMouseEventInit init = prDomMouseEventInitDefault();
    init.ui = inputInit(element, true);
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
    init.ui = inputInit(target, true);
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

// Fires a keypress at `element` for `character`, which the last key pressed typed (uievents/#event-type-keypress). Its
// legacy codes are the character's code point. Returns true if no listener canceled it.
bool fireKeypress(HtmlView* v, PrDomElement* element, PrStringView character, uint32_t codePoint) {
    PrDomKeyboardEventInit init = prDomKeyboardEventInitDefault();
    init.ui = inputInit(element, true);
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

// The ways in which a key scrolls.
enum {
    KeyScroll_None,
    KeyScroll_Line,     // a line along the arrow's axis
    KeyScroll_Page,     // a page less a line's overlap
    KeyScroll_End,      // to the start or the end of the range
};
typedef uint8_t KeyScroll;

// Scrolls as the key of `event` does, from the box of `element`. The key scrolls the nearest scroll container that can
// move its way, as far as that container can move: in the element's document, or else in the documents around it, from
// the frame that holds each. A container whose overscroll behavior contains the scroll along the key's axis, the
// viewport of a frame's document too, keeps it from the containers around it (css-overscroll-1/#scroll-chaining). The
// scroll is smooth if `smooth` is PrCssUserScrollFlag_Smooth, and goes on from where a smooth scroll is heading.
void scrollByKey(HtmlView* v, PrDomElement* element, const PrAppEvent* event, PrCssUserScrollFlags smooth) {
    bool shift = (event->modifiers & PrAppModifierFlag_Shift) != 0;
    bool command = (event->modifiers & (PrAppModifierFlag_Control | PrAppModifierFlag_Super)) != 0;
    if ((event->modifiers & PrAppModifierFlag_Alt) != 0)
        return;
    KeyScroll way = KeyScroll_None;
    PrVec2 direction{};
    switch (event->keyboard.key) {
        case PrAppKey_Up: way = command ? KeyScroll_End : KeyScroll_Line; direction.y = -1; break;
        case PrAppKey_Down: way = command ? KeyScroll_End : KeyScroll_Line; direction.y = 1; break;
        case PrAppKey_Left: way = command ? KeyScroll_None : KeyScroll_Line; direction.x = -1; break;
        case PrAppKey_Right: way = command ? KeyScroll_None : KeyScroll_Line; direction.x = 1; break;
        case PrAppKey_PageUp: way = KeyScroll_Page; direction.y = -1; break;
        case PrAppKey_PageDown: way = KeyScroll_Page; direction.y = 1; break;
        case PrAppKey_Home: way = KeyScroll_End; direction.y = -1; break;
        case PrAppKey_End: way = KeyScroll_End; direction.y = 1; break;
        case ' ': way = command ? KeyScroll_None : KeyScroll_Page; direction.y = shift ? -1 : 1; break;
        default: break;
    }
    if (way == KeyScroll_None)
        return;
    // The nearest container that can move along the key's direction takes the scroll. `room` is how far it can move.
    bool back = direction.x + direction.y < 0;
    PrLayoutScrollFlags axis = direction.x != 0 ? PrLayoutScrollFlag_X : PrLayoutScrollFlag_Y;
    for (PrDomElement* at = element; at != nullptr; at = htmlFrameContainer(at->document)) {
        PrCssPresentation* presentation = presentationOfDocument(v, at->document);
        if (presentation == nullptr)
            return;
        PrLayoutTree* tree = prCssPresentationTree(presentation);
        PrLayoutNode node = prCssPresentationLayoutNode(presentation, prDomElementAsNode(at));
        PrLayoutScrollInfo info{};
        if (node != kPrLayoutNodeNone && !(prLayoutNodeScrollInfo(tree, node, &info) && info.scrollContainer))
            node = prLayoutNodeScrollContainer(tree, node);
        PrLayoutUnit room{};
        bool contained = false;
        for (;;) {
            bool scrolls = prLayoutNodeScrollInfo(tree, node, &info) && info.scrollContainer;
            if (scrolls && (info.userAxes & axis) != 0) {
                // The room is measured from where a smooth scroll that runs is heading, which the key's scroll goes on
                // from.
                PrLayoutVec heading{};
                prCssPresentationScrollTarget(presentation, node, &heading);
                PrLayoutUnit offset = direction.x != 0 ? heading.x : heading.y;
                if (back)
                    room = offset - (direction.x != 0 ? info.range.left : info.range.top);
                else
                    room = (direction.x != 0 ? info.range.right : info.range.bottom) - offset;
            }
            contained = scrolls && (info.chainAxes & axis) == 0;
            if (room > PrLayoutUnit{} || contained || node == kPrLayoutNodeNone)
                break;
            node = prLayoutNodeScrollContainer(tree, node);
        }
        if (room <= PrLayoutUnit{}) {
            if (contained)
                return;
            continue;
        }
        PrVec2 port = prLayoutVecToPx(info.portExtent);
        float distance = kScrollKeyLine;
        if (way == KeyScroll_Page && (direction.x != 0 ? port.x : port.y) > 2 * kScrollKeyLine)
            distance = (direction.x != 0 ? port.x : port.y) - kScrollKeyLine;
        if (way == KeyScroll_End || distance > prLayoutUnitToPx(room))
            distance = prLayoutUnitToPx(room);
        prCssPresentationScrollFrom(presentation, node, prLayoutVecFromPx(PrVec2{
            direction.x * distance,
            direction.y * distance,
        }), PrCssUserScrollFlag_Chains | smooth);
        return;
    }
}

// How a clipboard event is fired: it bubbles, can be canceled and crosses shadow roots.
constexpr PrDomEventInit kClipboardInit{.bubbles = true, .cancelable = true, .composed = true};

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
void caretMoved(HtmlView* v, double time) {
    v->changed = true;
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
    PrTextEditGeometry geometry{};
    if (shown) {
        geometry = prTextEditGeometryFromLayoutText(tree, node, text);
    } else {
        PrLayoutLineInfo info{};
        if (node != kPrLayoutNodeNone)
            prLayoutNodeLineInfo(tree, node, 0, &info);
        geometry = prTextEditGeometryFromText(text, info.direction);
    }
    PrTextEditPosition at{node, s.caret, s.affinity};
    PrTextEditMotion motion = prTextEditMotionFromCommand(&geometry, at, command, PrTextEditArrowMotion_Logical);
    if (secret) {
        switch (motion) {
            case PrTextEditMotion_WordLeft: motion = PrTextEditMotion_LineLeft; break;
            case PrTextEditMotion_WordRight: motion = PrTextEditMotion_LineRight; break;
            default: break;
        }
    }
    bool between = motion == PrTextEditMotion_LinePrevious || motion == PrTextEditMotion_LineNext;
    if (motion != PrTextEditMotion_None && (multiline || !between)) {
        PrTextEditSelectionMove kind = extend ? PrTextEditSelectionMove_Extend : PrTextEditSelectionMove_Collapse;
        htmlTextControlSetSelection(target, prTextEditSelectionMove(&geometry, node, s, motion, kind));
    }
    prTextEditGeometryReset(&geometry);
    return motion != PrTextEditMotion_None;
}

// Posts the clipboard's text to the view's agent as a Paste event, and requests the frame that shows it. The read
// answers on the window's thread. A read that fails pastes nothing.
void pasteRead(void* PR_NULLABLE context, PrStatus status, PrStringView text) {
    HtmlView* v = static_cast<HtmlView*>(context);
    PrHtmlView* view = v->inbox->view;
    if (status != PrStatus_Ok || text.size == 0 || view == nullptr)
        return;
    PrAppEvent event{.kind = PrAppEventKind_Paste, .input = {.text = text}};
    prHtmlViewPostEvent(view, &event);
    if (v->window != nullptr)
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
            htmlTextControlDelete(target, prTextEditClusterAfter(text, s.caret), "deleteContentForward");
            break;
        case PrTextEditCommand_DeleteWordBefore:
            htmlTextControlDelete(target, secret ? 0 : prTextEditWordBefore(text, s.caret), "deleteWordBackward");
            break;
        case PrTextEditCommand_DeleteWordAfter:
            htmlTextControlDelete(target, secret ? uint32_t(text.size) : prTextEditWordAfter(text, s.caret),
                "deleteWordForward");
            break;
        case PrTextEditCommand_InsertLineBreak:
            if (!multiline)
                return false;
            if (fireKeypress(v, target, "Enter", '\r'))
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
                // A listener that cancels the event writes the clipboard itself, through its data, and a cut leaves the
                // selection alone (clipboard-apis/#copy-action).
                bool cut = command == PrTextEditCommand_Cut;
                PrStringView type = cut ? "cut" : "copy";
                PrDomClipboardEvent* fired = prDomClipboardEventCreate(type, &kClipboardInit, PrStringView{});
                bool proceed = dispatchTrusted(prDomNodeAsEventTarget(prDomElementAsNode(target)),
                    prDomClipboardEventAsEvent(fired));
                PrDomDataTransfer* data = prDomClipboardEventClipboardData(fired);
                if (v->window != nullptr && proceed)
                    prAppDataWriteText(prAppWindowApp(v->window), kPrAppDataSourceClipboard,
                        PrStringView{text.data + low, high - low});
                else if (v->window != nullptr && prDomDataTransferHasText(data))
                    prAppDataWriteText(prAppWindowApp(v->window), kPrAppDataSourceClipboard,
                        prDomDataTransferText(data));
                prDomEventRelease(prDomClipboardEventAsEvent(fired));
                if (proceed && cut)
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
    PrDomClipboardEvent* paste = prDomClipboardEventCreate("paste", &kClipboardInit, event->input.text);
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
// button, which its release activates. The keys that scroll do.
PrHtmlViewEventResult keyDefault(HtmlView* v, PrDomElement* target, const PrAppEvent* event) {
    PrDomModifiers modifiers = modifiersOf(event->modifiers);
    bool focused = target == target->document->focused;
    if (focused && htmlTextControlIsEditable(target) && editKey(v, target, event))
        return PrHtmlViewEventResult_Handled;
    if (event->keyboard.key == PrAppKey_Tab &&
            (event->modifiers & (PrAppModifierFlag_Control | PrAppModifierFlag_Alt | PrAppModifierFlag_Super)) == 0) {
        bool back = (event->modifiers & PrAppModifierFlag_Shift) != 0;
        bool moved = htmlFocusNavigate(documentOf(v), back ? HtmlFocusDirection_Backward : HtmlFocusDirection_Forward);
        return moved ? PrHtmlViewEventResult_Handled : PrHtmlViewEventResult_FocusLeft;
    }
    if (event->keyboard.key == PrAppKey_Enter) {
        // Enter types no text, and fires its keypress as a key that does (uievents/#event-type-keypress).
        bool proceed = fireKeypress(v, target, "Enter", '\r');
        if (proceed && focused && (isLink(target) || isButton(target)))
            fireClick(target, modifiers);
        return PrHtmlViewEventResult_Handled;
    }
    if (event->keyboard.key == ' ' && isButton(target) && focused) {
        releaseSpaced(v);
        v->spaced = target;
        prDomNodeRetain(prDomElementAsNode(target));
        prHtmlDocumentSetActive(target->document, target);
        return PrHtmlViewEventResult_Handled;
    }
    // In editable content, the key's scroll moves at once, as bringing the caret into view does.
    if (!takesScrollKeys(target)) {
        PrCssUserScrollFlags smooth = domElementIsEditable(target) ? 0 : PrCssUserScrollFlag_Smooth;
        scrollByKey(v, htmlKeyScrollOrigin(target), event, smooth);
    }
    return PrHtmlViewEventResult_Handled;
}

// Fires the events of a key going down, and runs its default actions if no listener cancels the keydown.
PrHtmlViewEventResult keyDown(HtmlView* v, const PrAppEvent* event) {
    v->typing = false;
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
    return v->composing ? PrHtmlViewEventResult_Handled : keyDefault(v, target, event);
}

// Fires the keyup of a key, and activates the button that Space pressed if no listener cancels the keyup.
PrHtmlViewEventResult keyUp(HtmlView* v, const PrAppEvent* event) {
    v->typing = false;
    PrDomElement* target = keyTarget(v);
    if (target == nullptr)
        return PrHtmlViewEventResult_Ignored;
    bool proceed = fireKey(target, "keyup", keyInit(v, target, event));
    if (event->keyboard.key == ' ' && v->spaced != nullptr) {
        PrDomElement* spaced = v->spaced;
        prDomNodeRetain(prDomElementAsNode(spaced));
        releaseSpaced(v);
        prHtmlDocumentSetActive(spaced->document, nullptr);
        if (proceed && spaced == spaced->document->focused)
            fireClick(spaced, modifiersOf(event->modifiers));
        prDomNodeRelease(prDomElementAsNode(spaced));
    }
    return proceed ? PrHtmlViewEventResult_Handled : PrHtmlViewEventResult_Canceled;
}

// Fires the keypress of each character of text that a key typed. The text of a key whose keydown was canceled is
// dropped, as is the text of a key held with Control or Meta, which is a shortcut. The text that a composition commits
// fires no keypress. No element takes the text yet.
PrHtmlViewEventResult typed(HtmlView* v, const PrAppEvent* event) {
    if (v->committing) {
        v->committing = false;
        return PrHtmlViewEventResult_Handled;
    }
    if (!v->typing)
        return PrHtmlViewEventResult_Ignored;
    v->typing = false;
    PrDomElement* target = keyTarget(v);
    if (target == nullptr || (v->keyModifiers & (PrDomModifier_Control | PrDomModifier_Meta)) != 0)
        return PrHtmlViewEventResult_Ignored;
    bool proceed = true;
    for (size_t at = 0; at < event->input.text.size;) {
        uint32_t codePoint = 0;
        uint32_t length = prWtf8Decode(event->input.text, at, &codePoint);
        if (codePoint >= 0x20 && codePoint != 0x7f)
            proceed = fireKeypress(v, target, PrStringView{event->input.text.data + at, length}, codePoint) && proceed;
        at += length;
    }
    if (proceed && target == target->document->focused && htmlTextControlIsEditable(target)) {
        htmlTextControlInsert(target, event->input.text, "insertText");
        caretMoved(v, event->time);
    }
    return proceed ? PrHtmlViewEventResult_Handled : PrHtmlViewEventResult_Canceled;
}

// Fires a CompositionEvent of `type` at `element`, whose data is `data`. Only compositionstart can be canceled
// (uievents/#events-compositionevents). Returns true if no listener canceled it.
bool fireComposition(PrDomElement* element, PrStringView type, PrStringView data) {
    PrDomUiEventInit init = inputInit(element, type == "compositionstart");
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
            fireComposition(target, "compositionstart", "");
        }
        fireComposition(target, "compositionupdate", event->input.text);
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
    fireComposition(target, "compositionend", event->input.text);
    return PrHtmlViewEventResult_Handled;
}

// Returns the layout node of the box of `element`, or kPrLayoutNodeNone.
PrLayoutNode boxOf(HtmlView* v, PrDomElement* element) {
    PrCssPresentation* presentation = presentationOfDocument(v, element->document);
    if (presentation == nullptr)
        return kPrLayoutNodeNone;
    return prCssPresentationLayoutNode(presentation, prDomElementAsNode(element));
}

// Returns where a wheel of `phase` falls in its sequence (PrLayoutWheelPhase).
PrLayoutWheelPhase wheelPhaseOf(PrAppScrollPhase phase) {
    switch (phase) {
        case PrAppScrollPhase_Begin: return PrLayoutWheelPhase_Begin;
        case PrAppScrollPhase_None: return PrLayoutWheelPhase_Unknown;
        default: return PrLayoutWheelPhase_Continue;
    }
}

// Notes a wheel in the view's sequence, and returns true if it continues the sequence (prLayoutWheelSequenceNext) and
// the target keeps the box that it had as the sequence began. A target that leaves the document or loses its box ends
// the sequence.
bool continuesWheel(HtmlView* v, const PrAppEvent* event) {
    bool sequence = prLayoutWheelSequenceNext(&v->wheels, prLayoutVecFromPx(event->scroll.position), event->time * 1000,
        wheelPhaseOf(event->scroll.phase));
    return sequence && v->wheelTarget != nullptr && domIsConnected(prDomElementAsNode(v->wheelTarget)) &&
        v->wheelBox != kPrLayoutNodeNone && boxOf(v, v->wheelTarget) == v->wheelBox;
}

// Fires a WheelEvent at `element`, at `point` in the viewport of the element's document, for a scroll by `delta` in CSS
// pixels, which can be canceled if `cancelable`. Returns true if no listener canceled it.
bool fireWheel(HtmlView* v, PrDomElement* element, PrVec2 point, const PrAppEvent* event, PrVec2 delta, bool cancelable) {
    PrDomWheelEventInit init = prDomWheelEventInitDefault();
    init.mouse.ui = inputInit(element, cancelable);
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
    bool proceed = dispatchTrusted(prDomNodeAsEventTarget(prDomElementAsNode(element)), prDomWheelEventAsEvent(wheel));
    prDomEventRelease(prDomWheelEventAsEvent(wheel));
    return proceed;
}

// Fires the wheel event of a Scroll, and scrolls as its default action unless a listener cancels it or the host
// scrolled already. A wheel sequence keeps the target of its first wheel. The first wheel can be canceled if a listener
// on its path is not passive, and the rest of the sequence can be canceled only if a listener canceled the first. Once
// the first is not canceled, the compositor lets the rest of the sequence scroll without waiting.
PrHtmlViewEventResult wheel(HtmlView* v, const PrAppEvent* event, PrHtmlViewEventFlags flags) {
    // A gesture's Begin or End that moves nothing fires no wheel event, though it counts in the sequence: a Begin after
    // a pause ends the sequence before it, so that the gesture's first move starts its own.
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
        prDomNodeRetain(prDomElementAsNode(v->wheelTarget));
        v->wheelBox = boxOf(v, v->wheelTarget);
    }
    // The target's listeners may end the sequence and drop the view's hold, so the event holds the target too.
    PrDomElement* target = v->wheelTarget;
    prDomNodeRetain(prDomElementAsNode(target));
    bool scrolled = (flags & PrHtmlViewEventFlag_Scrolled) != 0;
    bool cancelable = !scrolled && (starts ? domWheelPathBlocks(target) : v->wheelCanceled);
    PrVec2 delta = prAppEventScrollPixels(event, kPrAppScrollLineHeight);
    bool proceed = fireWheel(v, target, v->wheelPoint, event, delta, cancelable);
    if (starts) {
        v->wheelCanceled = !proceed;
        if (proceed && v->compositor != nullptr)
            prLayoutCompositorReleaseWheel(v->compositor);
    }
    // The wheel scrolls from the target's box outward, and the sequence keeps scrolling what it began to scroll.
    PrCssUserScrollFlags smooth = event->scroll.unit == PrAppScrollUnit_Line ? PrCssUserScrollFlag_Smooth : 0;
    bool took = scrolled ? (flags & PrHtmlViewEventFlag_Moved) != 0 : proceed && scrollWheel(v, target, delta, smooth);
    if (took)
        prLayoutWheelSequenceMoved(&v->wheels);
    prDomNodeRelease(prDomElementAsNode(target));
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
    ViewInbox* inbox;
    ViewPostKind kind;
    PrHtmlViewEventFlags flags;
    int32_t delta;
    PrAppEvent event;
    PrAppFrame frame;
};

void releaseInbox(ViewInbox* inbox) {
    if (inbox->references.fetchSub(1) == 1)
        prMemoryFree(inbox);
}

// Applies a post on the agent's thread, unless its view is gone.
void applyPost(void* PR_NULLABLE context) {
    ViewPost* post = static_cast<ViewPost*>(context);
    if (PrHtmlView* view = post->inbox->view) {
        switch (post->kind) {
            case ViewPostKind_Event:
                prAppEventSetText(&post->event,
                    PrStringView{reinterpret_cast<const char*>(post + 1), prAppEventText(&post->event).size});
                prHtmlViewEvent(view, &post->event, post->flags);
                break;
            case ViewPostKind_Frame:
                prHtmlViewSetViewport(view, post->frame.extent);
                prHtmlViewSetDisplay(view, &post->frame.display);
                prHtmlViewSetUserPreferences(view, &post->frame.preferences);
                prHtmlViewSetTime(view, post->frame.time);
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
ViewPost* newPost(ViewInbox* inbox, ViewPostKind kind, size_t size) {
    ViewPost* post = static_cast<ViewPost*>(prMemoryAllocZeroed(sizeof(ViewPost) + size));
    inbox->references.fetchAdd(1);
    post->inbox = inbox;
    post->kind = kind;
    return post;
}

// The view's update after each run of the agent's tasks.
void updateView(void* PR_NULLABLE context) {
    ViewInbox* inbox = static_cast<ViewInbox*>(context);
    PrHtmlViewUpdate update = prHtmlViewUpdate(inbox->view);
    if (inbox->updated != nullptr)
        inbox->updated(inbox->updatedContext, &update);
}

// Runs a press of the primary button in the editable text control `element`, at `point` in its document's viewport: one
// press places the caret, two select a word, three a line, and four the text. Shift extends the selection.
void pressText(HtmlView* v, PrDomElement* element, PrVec2 point, const PrAppEvent* event) {
    PrLayoutTree* tree = nullptr;
    PrLayoutNode node = fieldTextOf(v, element, &tree);
    uint32_t offset = 0;
    PrLayoutTextAffinity side = 0;
    if (node == kPrLayoutNodeNone || !prLayoutTextOffsetNear(tree, node, prLayoutVecFromPx(point), &offset, &side))
        return;
    const DomControl* control = domTextControlSync(element);
    PrStringView text = domControlText(control);
    PrCssPresentation* shown = presentationOfDocument(v, element->document);
    bool masked = prCssPresentationFieldMasked(shown, element);
    uint32_t at = prTextEditCodePointStart(text, valueOffset(masked, text, offset));
    PrTextEditSelection s = prTextEditViewSelections(control->view)[0];
    if ((event->modifiers & PrAppModifierFlag_Shift) != 0) {
        v->unit = PrTextEditUnit_Character;
        v->unitLow = v->unitHigh = s.anchor;
        htmlTextControlSetSelection(element, PrTextEditSelection{.anchor = s.anchor, .caret = at, .affinity = side});
    } else {
        bool multiline = domIsHtml(element, PrDomTag_Textarea);
        v->unit = PrTextEditUnit_All;
        if (v->presses <= 1)
            v->unit = PrTextEditUnit_Character;
        else if (masked)
            v->unit = PrTextEditUnit_All;
        else if (v->presses == 2)
            v->unit = PrTextEditUnit_Word;
        else if (v->presses == 3 && multiline)
            v->unit = PrTextEditUnit_Line;
        prTextEditUnitAround(text, at, v->unit, &v->unitLow, &v->unitHigh);
        uint32_t caret = v->unit == PrTextEditUnit_Character ? at : v->unitHigh;
        htmlTextControlSetSelection(element, PrTextEditSelection{.anchor = v->unitLow, .caret = caret, .affinity = side});
    }
    caretMoved(v, event->time);
}

// Extends the selection of the control that a press began in to `point` in its document's viewport, keeping whole the
// unit that the press selected.
void dragText(HtmlView* v, PrDomElement* element, PrVec2 point, double time) {
    PrLayoutTree* tree = nullptr;
    PrLayoutNode node = fieldTextOf(v, element, &tree);
    uint32_t offset = 0;
    PrLayoutTextAffinity side = 0;
    if (node == kPrLayoutNodeNone || !prLayoutTextOffsetNear(tree, node, prLayoutVecFromPx(point), &offset, &side))
        return;
    PrStringView text = domControlText(domTextControlSync(element));
    bool masked = prCssPresentationFieldMasked(presentationOfDocument(v, element->document), element);
    uint32_t at = prTextEditCodePointStart(text, valueOffset(masked, text, offset));
    uint32_t low = 0;
    uint32_t high = 0;
    prTextEditUnitAround(text, at, v->unit, &low, &high);
    PrTextEditSelection next{.affinity = side};
    if (at < v->unitLow) {
        next.anchor = v->unitHigh;
        next.caret = low;
    } else {
        next.anchor = v->unitLow;
        next.caret = v->unit == PrTextEditUnit_Character ? at : high;
    }
    htmlTextControlSetSelection(element, next);
    caretMoved(v, time);
}

// Finds where the caret of the text control being edited stands in the last layout.
void placeTextInput(HtmlView* v) {
    v->hasTextInput = false;
    PrLayoutRect rect{};
    if (v->caretTree != nullptr && prLayoutNodeIsValid(v->caretTree, v->caretNode) &&
            prLayoutNodeTextCaret(v->caretTree, v->caretNode, v->caretShownAt, v->caretAffinity,
                PrLayoutCoordinates_Viewport, &rect)) {
        v->textInput = prLayoutRectToPx(rect);
        v->hasTextInput = true;
    }
}

// Returns true if the caret stands in the on part of its blink. The clock is the time of the last frame, so a host that
// posts no frames sees a steady caret.
bool caretBlinksOn(const HtmlView* v) {
    return v->page->preferences.reducedMotion || prTextEditCaretBlinkAt(v->caretActivity, v->time).on;
}

// Shows the selection and the caret of the focused editable text control, and clears those of the last one.
void showTextControl(HtmlView* v) {
    PrDomElement* target = keyTarget(v);
    // The focused element is edited only if it takes text input and, for a text control, is editable.
    PrDomElement* focused = target != nullptr ? target->document->focused : nullptr;
    bool isControl =
        focused != nullptr && (domIsHtml(focused, PrDomTag_Input) || domIsHtml(focused, PrDomTag_Textarea));
    if (focused != nullptr && (!htmlTakesTextInput(focused) || (isControl && !htmlTextControlIsEditable(focused))))
        focused = nullptr;
    PrCssPresentation* focusedShown = focused != nullptr ? presentationOfDocument(v, focused->document) : nullptr;
    PrLayoutTree* editedTree = nullptr;
    PrLayoutNode edited = kPrLayoutNodeNone;
    if (focusedShown != nullptr) {
        editedTree = prCssPresentationTree(focusedShown);
        edited = prCssPresentationLayoutNode(focusedShown, prDomElementAsNode(focused));
    }
    if (v->editedTree != nullptr && (v->editedTree != editedTree || v->editedNode != edited))
        prLayoutTreeSetEdited(v->editedTree, kPrLayoutNodeNone);
    v->editedTree = edited != kPrLayoutNodeNone ? editedTree : nullptr;
    v->editedNode = edited;
    if (v->editedTree != nullptr)
        prLayoutTreeSetEdited(v->editedTree, edited);
    bool editing = target != nullptr && target == target->document->focused && htmlTextControlIsEditable(target);
    PrCssPresentation* shown = editing ? presentationOfDocument(v, target->document) : nullptr;
    PrLayoutNode node = shown != nullptr ? prCssPresentationFieldText(shown, target) : kPrLayoutNodeNone;
    PrLayoutTree* tree = shown != nullptr ? prCssPresentationTree(shown) : nullptr;
    if (v->caretTree != nullptr && (v->caretTree != tree || v->caretNode != node)) {
        prLayoutTreeSetCarets(v->caretTree, nullptr, 0);
        if (v->caretNode != kPrLayoutNodeNone && prLayoutNodeIsValid(v->caretTree, v->caretNode))
            prLayoutNodeSetHighlights(v->caretTree, v->caretNode, nullptr, 0);
    }
    v->caretTree = node != kPrLayoutNodeNone ? tree : nullptr;
    v->caretPresentation = node != kPrLayoutNodeNone ? shown : nullptr;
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
    v->revealPosted = v->reveal;
    v->reveal = false;
    placeTextInput(v);
}

// Brings the caret that the user moved into view, once a layout holds it (revealPosted).
void revealCaret(HtmlView* v) {
    PrLayoutRect rect{};
    if (!v->revealPosted || v->caretTree == nullptr || !prLayoutNodeIsValid(v->caretTree, v->caretNode) ||
            !prLayoutNodeTextCaret(v->caretTree, v->caretNode, v->caretShownAt, v->caretAffinity,
                PrLayoutCoordinates_Viewport, &rect))
        return;
    v->revealPosted = false;
    rect.right = rect.left + prLayoutUnitFromPx(1);
    prCssPresentationReveal(v->caretPresentation, v->caretNode, rect);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrHtmlView : HtmlView {};

PrHtmlView* prHtmlViewCreate(const PrHtmlViewDesc* desc) {
    PrHtmlView* v = allocZeroed<PrHtmlView>();
    v->page = desc->page;
    v->compositor = desc->compositor;
    v->jobBudget = desc->jobBudget;
    v->canvasFilled = desc->canvasFilled;
    v->extent = desc->page->viewport;
    v->changed = true;
    v->inbox = allocZeroed<ViewInbox>();
    v->inbox->references.store(1);
    v->inbox->view = v;
    v->inbox->page = v->page;
    v->inbox->agent = prHtmlPageAgent(v->page);
    v->inbox->updated = desc->updated;
    v->inbox->updatedContext = desc->updatedContext;
    v->inbox->compositor = v->compositor;
    if (v->compositor != nullptr)
        prDomAgentAddUpdate(v->inbox->agent, updateView, v->inbox);
    return v;
}

void prHtmlViewDestroy(PrHtmlView* PR_NULLABLE view) {
    if (view == nullptr)
        return;
    if (view->window != nullptr)
        prAppCancel(prAppWindowApp(view->window), static_cast<HtmlView*>(view));
    if (view->compositor != nullptr)
        prDomAgentRemoveUpdate(view->inbox->agent, updateView, view->inbox);
    view->inbox->view = nullptr;
    releaseInbox(view->inbox);
    prHtmlViewWait(view);
    release(view);
    releaseSpaced(view);
    endWheel(view);
    endScrollbar(view);
    if (view->hovered != nullptr)
        prDomNodeRelease(prDomElementAsNode(view->hovered));
    for (uint32_t i = 0; i < view->frames.count && view->compositor != nullptr; ++i)
        prLayoutCompositorRemove(view->compositor, view->frames.data[i].embed);
    view->tracks.reset();
    view->scrolls.reset();
    view->frames.reset();
    view->found.reset();
    view->embeds.reset();
    cssPageBoxesReset(view->pageBoxes);
    prMemoryFree(view);
}

void prHtmlViewSetViewport(PrHtmlView* view, PrVec2 extent) {
    if (extent.x != view->extent.x || extent.y != view->extent.y)
        setViewport(view, extent);
}

void prHtmlViewSetDisplay(PrHtmlView* view, const PrAppDisplay* display) {
    if (display->pixelRatio != view->page->display.pixelRatio)
        view->changed = true;
    prHtmlPageSetDisplay(view->page, display);
}

void prHtmlViewSetUserPreferences(PrHtmlView* view, const PrAppUserPreferences* preferences) {
    prHtmlPageSetUserPreferences(view->page, preferences);
}

PrHtmlViewUpdate prHtmlViewUpdate(PrHtmlView* view) {
    PrHtmlViewUpdate update{.extent = view->extent};
    // The caret's blink is a change of what the view shows, and so is a selection that a script set.
    if (view->caretTree != nullptr && view->caretCollapsed && caretBlinksOn(view) != view->caretShown)
        view->changed = true;
    PrDomElement* edited = keyTarget(view);
    if (view->caretTree != nullptr && edited != nullptr && htmlTextControlIsEditable(edited)) {
        PrTextEditSelection s = prTextEditViewSelections(domTextControlSync(edited)->view)[0];
        if (s.anchor != view->caretAnchor || s.caret != view->caretOffset)
            view->changed = true;
    }
    // The offsets that the compositor scrolled to reach the documents now, and the scenes of the next jobs show them.
    if (view->compositor != nullptr) {
        uint32_t taken = prLayoutCompositorTakeScrolls(view->compositor, applyScroll, view);
        view->hoverDue = view->hoverDue || (view->pointed && taken != view->scrollsTaken);
        view->scrollsTaken = taken;
    }
    PrCssPresentation* presentation = presentationOf(view);
    if (presentation == nullptr || prHtmlPageIsRenderBlocked(view->page))
        return update;
    if (prCssPresentationIsBusy(presentation)) {
        update.busy = true;
        return update;
    }
    // The moves since the last update, and the scrolls under the pointer, cause one hover, in the next job.
    if (view->hoverDue)
        hover(view);
    // The documents' own scrolls go to the compositor as they are, with no job, before any scene. The scenes' offsets
    // then include them.
    forwardScrolls(view, presentation, 0);
    for (uint32_t i = 0; i < view->frames.count; ++i) {
        if (PrCssPresentation* inner = frameRender(view, view->frames.data[i]))
            forwardScrolls(view, inner, view->frames.data[i].embed);
    }
    // The completed jobs go to the compositor together: the window's scene, then the scenes of its frames, each sized
    // by the scene around it.
    if (view->posted) {
        view->posted = false;
        update.layout = prLayoutTreeStats(prCssPresentationTree(presentation));
        update.committedExtent = view->jobExtent;
        update.committedMillis = prLayoutWorkerJobTime(domAgentLayoutWorker(view->inbox->agent),
            prCssPresentationTree(presentation));
        float ratio = view->page->display.pixelRatio;
        update.committed = commitScene(view, presentation, 0, prAffine2Scale(PrVec2{ratio, ratio}));
        for (uint32_t i = 0; i < view->frames.count; ++i) {
            ViewFrame& frame = view->frames.data[i];
            PrCssPresentation* inner = frame.posted ? frameRender(view, frame) : nullptr;
            frame.posted = false;
            if (inner != nullptr) {
                update.framesBlocks += prLayoutTreeStats(prCssPresentationTree(inner)).blocksLaidOut;
                commitScene(view, inner, frame.embed, prAffine2Identity());
            }
        }
        // A new scene can put a box with another cursor under a pointer that has not moved, or change the cursor of the
        // box there.
        view->cursorStale = view->pointed;
        placeTextInput(view);
        revealCaret(view);
    }
    findFrames(view);
    update.startedForView = view->changed;
    update.startedForPage = !prCssPresentationIsCurrent(presentation);
    for (uint32_t i = 0; i < view->frames.count; ++i) {
        PrCssPresentation* inner = frameRender(view, view->frames.data[i]);
        if (inner != nullptr && !prHtmlPageIsRenderBlocked(view->frames.data[i].page) &&
                !prCssPresentationIsCurrent(inner))
            ++update.startedForFrames;
    }
    bool current = !update.startedForView && !update.startedForPage && update.startedForFrames == 0;
    // A hit test walks the boxes, so scenes that follow each other closely, as a load's do, share one. The last of them
    // always takes one, since no scene follows it.
    double time = prTimeMonotonicMilliseconds();
    if (view->cursorStale && (current || time - view->cursorTested >= kCursorInterval)) {
        view->cursorStale = false;
        view->cursorTested = time;
        view->cursor = cursorOf(hitAt(view, view->pointer));
    }
    if (current) {
        update.current = true;
        return update;
    }
    // Every document's changes go into the tree before any job is posted, so that the jobs run back to back.
    htmlPresentationPrepareJob(presentation, prLayoutVecFromPx(htmlPageContainingExtent(view->page)));
    for (uint32_t i = 0; i < view->frames.count; ++i) {
        ViewFrame& frame = view->frames.data[i];
        PrCssPresentation* inner = frameRender(view, frame);
        frame.posted = inner != nullptr && !prHtmlPageIsRenderBlocked(frame.page);
        if (frame.posted)
            htmlPresentationPrepareJob(inner, prLayoutVecFromPx(frame.extent));
    }
    showTextControl(view);
    cssPresentationPostJob(presentation, prLayoutVecFromPx(htmlPageContainingExtent(view->page)),
        prLayoutVecFromPx(htmlPageViewport(view->page)));
    update.style = prCssPresentationStats(presentation);
    for (uint32_t i = 0; i < view->frames.count; ++i) {
        const ViewFrame& frame = view->frames.data[i];
        if (frame.posted) {
            PrCssPresentation* inner = prHtmlPagePresentation(frame.page);
            cssPresentationPostJob(inner, prLayoutVecFromPx(frame.extent), prLayoutVecFromPx(frame.extent));
            PrCssPresentationStats stats = prCssPresentationStats(inner);
            update.framesStyled += stats.elementsStyled;
            update.framesAnimated += stats.elementsAnimated;
        }
    }
    update.started = true;
    update.busy = true;
    update.startMillis = prTimeMonotonicMilliseconds() - time;
    view->jobExtent = view->extent;
    view->posted = true;
    view->changed = false;
    return update;
}

void prHtmlViewSetWindow(PrHtmlView* view, PrAppWindow* PR_NULLABLE window) {
    if (view->window != nullptr && view->window != window)
        prAppCancel(prAppWindowApp(view->window), static_cast<HtmlView*>(view));
    view->window = window;
}

void prHtmlViewSetCaretHidden(PrHtmlView* view, bool hidden) {
    view->changed = view->changed || view->caretHidden != hidden;
    view->caretHidden = hidden;
}

void prHtmlViewSetMarking(PrHtmlView* view, PrLayoutMarking marking) {
    view->changed = view->changed || view->marking != marking;
    view->marking = marking;
}

void prHtmlViewSetTime(PrHtmlView* view, double time) {
    view->time = time;
}

void prHtmlViewWait(PrHtmlView* view) {
    if (PrCssPresentation* presentation = presentationOf(view))
        prCssPresentationWait(presentation);
}

PrColor16 prHtmlViewPaint(PrHtmlView* view, PrDrawList* list) {
    PrCssPresentation* presentation = presentationOf(view);
    if (presentation == nullptr || prHtmlPageIsRenderBlocked(view->page))
        return PrColor16{};
    prHtmlViewPrepare(view);
    if (view->paged)
        return playPages(view, presentation, list);
    view->scrollbarFrame = 0;
    return playTree(view, presentation, list, view->canvasFilled);
}

PrLayoutPainter prHtmlViewPainter(PrHtmlView* view) {
    // The document is laid out at the inline size, and keeps the block size that it was last painted at while the
    // inline size stays, so that measuring and painting lay it out in one viewport. The document's box is as tall as
    // its content, so its viewport shows no scrollbars.
    auto measure = [](void* PR_NULLABLE context, float inlineSize) {
        PrHtmlView* v = static_cast<PrHtmlView*>(context);
        prHtmlViewSetViewport(v, PrVec2{inlineSize, v->extent.x == inlineSize ? v->extent.y : 0});
        htmlPageSetViewportScrollbars(v->page, false);
        prHtmlViewPrepare(v);
        PrCssPresentation* presentation = presentationOf(v);
        if (presentation == nullptr)
            return 0.0f;
        PrLayoutScrollInfo info{};
        if (!prLayoutNodeScrollInfo(prCssPresentationTree(presentation), kPrLayoutNodeNone, &info))
            return 0.0f;
        return prLayoutUnitToPx(info.content.bottom);
    };
    auto paint = [](void* PR_NULLABLE context, PrVec2 extent, PrDrawList* list) {
        PrHtmlView* v = static_cast<PrHtmlView*>(context);
        prHtmlViewSetViewport(v, extent);
        htmlPageSetViewportScrollbars(v->page, false);
        prHtmlViewPaint(v, list);
    };
    return PrLayoutPainter{.context = view, .paint = paint, .measure = measure};
}

PrLayoutPainter prHtmlViewViewportPainter(PrHtmlView* view) {
    auto paint = [](void* PR_NULLABLE context, PrVec2 extent, PrDrawList* list) {
        PrHtmlView* v = static_cast<PrHtmlView*>(context);
        prHtmlViewSetViewport(v, extent);
        htmlPageSetViewportScrollbars(v->page, true);
        prHtmlViewPaint(v, list);
    };
    return PrLayoutPainter{.context = view, .paint = paint};
}

void prHtmlViewPrepare(PrHtmlView* view) {
    PrCssPresentation* presentation = presentationOf(view);
    if (presentation == nullptr || prHtmlPageIsRenderBlocked(view->page))
        return;
    findFrames(view);
    // A host that paints the document itself takes what updates give a compositor here: the layout, and then the
    // control's caret and selection and the scroll that reveals the caret, which the layout must hold.
    PrLayoutVec extent = prLayoutVecFromPx(htmlPageContainingExtent(view->page));
    PrLayoutVec viewport = prLayoutVecFromPx(htmlPageViewport(view->page));
    htmlPresentationUpdate(presentation, extent, viewport);
    showTextControl(view);
    revealCaret(view);
    htmlPresentationUpdate(presentation, extent, viewport);
    view->changed = false;
    view->posted = false;
}

void prHtmlViewSetPaged(PrHtmlView* view, const PrLayoutPageBox* PR_NULLABLE initial, float gap) {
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
    PrCssPresentation* presentation = presentationOf(view);
    if (presentation == nullptr)
        return;
    prHtmlViewWait(view);
    // A view that shows the screen has no page-margin boxes.
    if (!view->paged)
        cssPresentationClearPageMargins(presentation);
    PrLayoutPagination pagination{.box = pageBoxOf, .context = view, .gap = view->pageGap};
    prLayoutTreeSetPagination(prCssPresentationTree(presentation), view->paged ? &pagination : nullptr);
    view->changed = true;
}

uint32_t prHtmlViewPageCount(PrHtmlView* view) {
    PrCssPresentation* presentation = presentationOf(view);
    if (!view->paged || presentation == nullptr || prHtmlPageIsRenderBlocked(view->page))
        return 0;
    prHtmlViewWait(view);
    PrLayoutTree* tree = prCssPresentationTree(presentation);
    // The page boxes are resolved on this thread, which layout then reads on any thread. New boxes lay the document out
    // again.
    CssPageBoxes boxes{};
    cssPageBoxesResolve(documentOf(view), &view->page->window->media, tree, view->initial, boxes);
    bool same = cssPageBoxesEqual(boxes, view->pageBoxes);
    cssPageBoxesReset(view->pageBoxes);
    view->pageBoxes = boxes;
    // The first page's area is the initial containing block, which styles read before the layout that asks for the
    // page's box. Its name comes from the computed `page` values, which no length relative to the area changes, so the
    // area found from the styles as they are holds once they are restyled for it.
    cssPresentationUpdateBoxes(presentation, prLayoutVecFromPx(htmlPageContainingExtent(view->page)));
    PrLayoutPageBox first = cssPageBoxesFind(view->pageBoxes, prLayoutNodeStartPage(tree, presentation->root),
        view->initial);
    PrHtmlPrintDesc print{
        .paper = prLayoutVecToPx(view->initial.extent),
        .firstArea = prLayoutVecToPx(prLayoutPageBoxArea(&first)),
    };
    prHtmlPageSetPrint(view->page, &print);
    PrLayoutPagination pagination{.box = pageBoxOf, .context = view, .gap = view->pageGap};
    if (!same)
        prLayoutTreeSetPagination(tree, &pagination);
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

PrAppOutput prHtmlViewOutput(const PrHtmlView* view) {
    // The earlier of two times at which a frame is wanted, either of which may be zero for none.
    auto earliestFrame = [](double a, double b) { return a == 0 ? b : b == 0 ? a : a < b ? a : b; };
    // A blinking caret needs a frame when it next turns, and a change or a job that a later update takes to the window
    // needs one now.
    bool blinks = view->hasTextInput && view->caretCollapsed && !view->caretHidden &&
        !view->page->preferences.reducedMotion;
    return PrAppOutput{
        .cursor = view->cursor,
        .wantsFrame = view->changed || view->posted,
        .hasTextInput = view->hasTextInput,
        .textInput = view->textInput,
        .frameTime = earliestFrame(blinks ? prTextEditCaretBlinkAt(view->caretActivity, view->time).next : 0,
            view->scrollbarFrame),
    };
}

PrHtmlViewEventResult prHtmlViewEvent(PrHtmlView* view, const PrAppEvent* event, PrHtmlViewEventFlags flags) {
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
            view->pointed = true;
            // A held thumb takes the pointer's moves, and nothing beneath it sees them.
            if (view->thumbDragging) {
                dragThumb(view, event->pointer.position);
                return PrHtmlViewEventResult_Handled;
            }
            hoverScrollbar(view, event->pointer.position, event->time);
            view->hoverDue = true;
            view->moved = true;
            view->lastMove = *event;
            prAppEventSetText(&view->lastMove, PrStringView{nullptr, 0});
            // A drag from a press in an editable text control extends its selection.
            if ((view->buttons & buttonBit(0)) != 0 && view->pressed != nullptr &&
                    htmlTextControlIsEditable(view->pressed))
                dragText(view, view->pressed, event->pointer.position, event->time);
            return PrHtmlViewEventResult_Handled;
        case PrAppEventKind_Scroll:
            return wheel(view, event, flags);
        case PrAppEventKind_PointerDown: {
            view->pointer = event->pointer.position;
            view->pointed = true;
            // A press on a scrollbar is the scrollbar's, and reaches nothing beneath it.
            if (event->pointer.button == 0 && pressScrollbar(view, event->pointer.position, event->time))
                return PrHtmlViewEventResult_Handled;
            ViewHit hit = hitAt(view, event->pointer.position);
            PrDomElement* element = hit.element;
            if (element == nullptr)
                return PrHtmlViewEventResult_Ignored;
            int16_t button = mouseButtonOf(event->pointer.button);
            view->buttons = uint16_t(view->buttons | buttonBit(button));
            designate(view, element, prHtmlDocumentSetActive);
            if (button == 0) {
                // A multi-click continues only on the element that it began on.
                view->presses = element == view->pressElement && event->pointer.clicks > 1 ? event->pointer.clicks : 1;
                view->pressElement = element;
            }
            // A press that no listener cancels moves the focus (html/#focus-processing-model).
            notifyActivation(element);
            if (fireMouse(view, "mousedown", element, hit.point, event)) {
                htmlFocusPress(element);
                if (button == 0 && htmlTextControlIsEditable(element))
                    pressText(view, element, hit.point, event);
            }
            if (button == 0) {
                release(view);
                view->pressed = element;
                prDomNodeRetain(prDomElementAsNode(element));
            }
            return PrHtmlViewEventResult_Handled;
        }
        case PrAppEventKind_PointerUp: {
            view->pointer = event->pointer.position;
            view->pointed = true;
            if (event->pointer.button == 0 && view->thumbDragging) {
                releaseThumb(view, event->pointer.position, event->time);
                return PrHtmlViewEventResult_Handled;
            }
            int16_t button = mouseButtonOf(event->pointer.button);
            view->buttons = uint16_t(view->buttons & ~buttonBit(button));
            designate(view, nullptr, prHtmlDocumentSetActive);
            ViewHit hit = hitAt(view, event->pointer.position);
            PrDomElement* element = hit.element;
            if (element != nullptr) {
                fireMouse(view, "mouseup", element, hit.point, event);
                // pointerevents4/#click: a click goes to the nearest element that contained both the press and the
                // release.
                if (button == 0 && view->pressed != nullptr) {
                    PrDomNode* common = prDomElementAsNode(element);
                    while (common != nullptr && !prDomNodeContains(common, prDomElementAsNode(view->pressed)))
                        common = prDomNodeParentNode(common);
                    PrDomElement* clicked = common != nullptr ? prDomElementQuery(prDomNodeAsEventTarget(common)) : nullptr;
                    if (clicked != nullptr)
                        fireMouse(view, "click", clicked, hit.point, event);
                }
            }
            if (button == 0)
                release(view);
            return element != nullptr ? PrHtmlViewEventResult_Handled : PrHtmlViewEventResult_Ignored;
        }
        default:
            return PrHtmlViewEventResult_Ignored;
    }
}

void prHtmlViewPostEvent(PrHtmlView* view, const PrAppEvent* event) {
    PrHtmlViewEventFlags flags = 0;
    PrLayoutCompositor* compositor = view->inbox->compositor;
    if (event->kind == PrAppEventKind_Scroll && compositor != nullptr) {
        PrLayoutVec at = prLayoutVecFromPx(event->scroll.position);
        PrLayoutWheelPhase phase = wheelPhaseOf(event->scroll.phase);
        if (!prLayoutCompositorWheelBlocks(compositor, at, phase)) {
            bool moved = prLayoutCompositorScrollAt(compositor, at,
                prLayoutVecFromPx(prAppEventScrollPixels(event, kPrAppScrollLineHeight)), phase);
            flags = PrHtmlViewEventFlag_Scrolled | (moved ? PrHtmlViewEventFlag_Moved : 0);
        }
    }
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

void prHtmlViewPostFrame(PrHtmlView* view, const PrAppFrame* frame) {
    ViewPost* post = newPost(view->inbox, ViewPostKind_Frame, 0);
    post->frame = *frame;
    prDomAgentPost(view->inbox->agent, applyPost, post);
}

void prHtmlViewPostTraverse(PrHtmlView* view, int32_t delta) {
    ViewPost* post = newPost(view->inbox, ViewPostKind_Traverse, 0);
    post->delta = delta;
    prDomAgentPost(view->inbox->agent, applyPost, post);
}
