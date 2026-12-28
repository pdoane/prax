// Layout trees: nodes styled by records, laid out into fragments and painted into draw lists.
//
// A tree is plain data. A node is an element, a text node, a replaced element or a line break. An element generates
// boxes according to its record's display value. A text node is styled by its parent's record. A replaced element
// (CSS2/#replaced-element) is a childless box whose content the client supplies as data, sized from that content's
// natural dimensions. Nodes hold no pointers to client objects, so a client can build, compare and modify trees as
// plain data. A client maps its own objects to nodes with keys (prLayoutNodeSetKey).
//
// Layout runs on the boxes with no parent that it is given: the viewport's root, the boxes of its top layer over it,
// and embedded roots, each in a containing block of its own. The tree's scenes show the viewport. Painting
// (pr/layout_scene.h) and geometry queries (pr/layout_query.h) read the result of the last prLayoutTreeLayout, so a
// layout must follow every change before painting or querying. Geometry is in layout units (PrLayoutUnit), relative to
// the top left of the containing block of the node's root: the initial containing block for the viewport's root and the
// boxes of its top layer.

#pragma once

#include "pr/base.h"
#include "pr/draw.h"
#include "pr/geom.h"
#include "pr/layout_style.h"
#include "pr/raw_string.h"
#include "pr/string_view.h"
#include "pr/text_geometry.h"
#include "pr/texture_cache.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Trees

// A handle to a node of a tree. Handles are never reused: after the node is erased, its handle refers to no node. This
// makes it safe to hold handles across erases, as a compositor does for the nodes in its committed scenes.
typedef uint64_t PrLayoutNode;

// The null node handle.
enum { kPrLayoutNodeNone = 0 };

// The physical axes of a size query container's content box that its descendants may query.
enum {
    PrLayoutQueryAxisFlag_Width = 1 << 0,
    PrLayoutQueryAxisFlag_Height = 1 << 1,
};
typedef uint8_t PrLayoutQueryAxisFlags;

// What the descendants of a size query container may read of it (PrLayoutBoxStyle::containerType): the size of its
// content box, physical, in the axes that it is a container in and whose size its record contains (containInline,
// containBlock): its inline axis for inline-size, and both for size. A client gives a box that it makes a container the
// size containment of its axes wherever containment applies (css-contain-2/#containment-size), and a box without it has
// no axis there. A box that math layout sizes, whose content decides its inline size, has no axes. A query of an axis
// that the state lacks is unknown (css-conditional-5/#size-container). `contentBox` is 0 in the axes that it does not
// have. A container that breaks across fragmentainers is queried by the content box that it would have unbroken.
typedef struct PrLayoutQueryState {
    PrLayoutVec contentBox;
    PrLayoutQueryAxisFlags axes;
} PrLayoutQueryState;

// What a tree asks of its client while it lays out, for the styles that depend on layout. Layout calls it on the thread
// that lays out, between the layouts of the boxes that it is laying out. A verification's layout calls it too
// (prLayoutTreeVerify).
typedef struct PrLayoutStyler {
    void* PR_NULLABLE context;

    // Brings the descendants of the size query container `container` to `state`: sets their records, and creates,
    // erases, inserts and removes nodes among them, as their styles for that state call for. Layout calls it each time
    // it lays out the content of a box whose record makes it a container, before that content, so that the content is
    // laid out in the styles of the state that it is laid out for, and a layout ends with each container's descendants
    // in the styles of the state that its laid-out box has. A box laid out as an inline box, which is not atomic, is
    // never called for, and a query of it is unknown.
    //
    // The function changes nothing but the descendants of `container`: not the container, its ancestors or anything
    // else that layout has placed. It changes nothing if they are already in the styles of `state`, since the styles of
    // a container's descendants are a function of its state. It neither lays the tree out nor reads its layout. Null if
    // the client has no size query containers.
    void (*PR_NULLABLE styleContents)(void* PR_NULLABLE context, PrLayoutNode container, const PrLayoutQueryState* state);
} PrLayoutStyler;

// What a tree lays text out with, and the target pixel ratio that it lays out and paints for. The tree holds a
// reference to `font`. It shapes with `shaper`, which outlives it, on the thread that uses it.
//
// A tree that lays out no text needs neither. A font group with no text font, of its own or from `font`, has no faces.
// Its size is 0, and its struts and baselines are at its line's edge. Text needs `shaper`, and a text font for each
// font group that sets it.
typedef struct PrLayoutTreeDesc {
    PrTextFont* PR_NULLABLE font;       // the text font of a font group that names none
    PrTextShaper* PR_NULLABLE shaper;
    float targetPixelRatio;             // target pixels per px, which font metrics snap to; zero if not yet known
    PrLayoutStyler styler;              // what styles the content of size query containers
} PrLayoutTreeDesc;

// Creates an empty tree whose tables of records and groups hold only their defaults. One thread uses a tree at a time.
PrLayoutTree* prLayoutTreeCreate(const PrLayoutTreeDesc* desc);

// Destroys the tree, its nodes, and what it interned.
void prLayoutTreeDestroy(PrLayoutTree* PR_NULLABLE tree);

// Sets or returns the target pixels per px that the tree's font metrics and leading snap to, finite and above zero. A
// tree created without one returns zero until it is set, and must have one by its first layout. Setting a new ratio
// lays the tree out again at its next layout.
void prLayoutTreeSetTargetPixelRatio(PrLayoutTree* tree, float ratio);
float prLayoutTreeTargetPixelRatio(const PrLayoutTree* tree);

// Sets the texture cache that the tree's paints draw images from, or null for none. The cache must be on the device of
// the renderer that draws the paints. It must stay valid until the tree is destroyed or another call replaces it.
// Without a cache, images draw nothing.
//
// A paint leaves out an image whose texture has not arrived (prLayoutTreePaintsPending). The tree keeps that paint
// until the cache reports an arrival (prTextureCacheArrivals), and the next paint then records the image. Each paint in
// between asks for the texture again, so a trim of the cache does not cancel its realization.
void prLayoutTreeSetTextures(PrLayoutTree* tree, PrTextureCache* PR_NULLABLE textures);

// Returns the texture cache that the tree's paints draw images from, or null for none. A view in the tree that draws
// images of its own draws them from the same cache, so that the view and the tree share one texture for an image.
PrTextureCache* PR_NULLABLE prLayoutTreeTextures(const PrLayoutTree* tree);

// Returns true if the tree's next paint records again because of its textures: the cache moved to another device, or
// reported an arrival while a recording waits for one. An arrival is a texture that was on its way, or the next picture
// of an image that plays. A host that paints only when something changed paints when this returns true.
bool prLayoutTreeTexturesStale(const PrLayoutTree* tree);

// Returns true if the last paint left out an image, or drew a preview of one, because its texture had not arrived. The
// host paints again when the texture arrives (PrTextureCacheDesc::arrived). An image whose texture failed is not
// pending.
bool prLayoutTreePaintsPending(const PrLayoutTree* tree);

// Sets or returns the color of the canvas beneath the viewport's root, straight alpha, which is transparent until it is
// set. The canvas shows it wherever the root's background does not cover it, as a document's canvas shows the Canvas
// system color (css-backgrounds-3/#special-backgrounds). A scene reports the color that fills its canvas
// (prLayoutSceneCanvasColor).
void prLayoutTreeSetCanvasColor(PrLayoutTree* tree, PrColor16 color);
PrColor16 prLayoutTreeCanvasColor(const PrLayoutTree* tree);

// What a paint labels with marks (prDrawListPushMark), whose keys are the nodes' keys (prLayoutNodeSetKey).
enum {
    PrLayoutMarking_None,
    PrLayoutMarking_Content,    // each text fragment's glyphs and each replaced box's content, by its node's key
};
typedef uint8_t PrLayoutMarking;

// Sets or returns what the tree's paints mark, which is nothing until it is set. A tree marks its content for a writer
// of documents, which joins the marks to a semantic tree of the nodes' keys (pr/semantic.h). A node without a key
// paints unmarked. A paint that marks also gives each glyph run its text. Setting a new value records every box again
// at the next paint.
void prLayoutTreeSetMarking(PrLayoutTree* tree, PrLayoutMarking marking);
PrLayoutMarking prLayoutTreeMarking(const PrLayoutTree* tree);

// Sets or returns whether a user's wheel anywhere over the viewport waits for the tree's document, which may cancel it,
// as a wheel over a box of PrLayoutWheelEvents_Blocking does. It is passive until it is set. A scene holds the value.
void prLayoutTreeSetViewportWheelEvents(PrLayoutTree* tree, PrLayoutWheelEvents events);
PrLayoutWheelEvents prLayoutTreeViewportWheelEvents(const PrLayoutTree* tree);

// The scrollbars of a tree's scroll containers: none, scrollbars that take room beside the scrollport, or overlays that
// show over the content and take none (PrLayoutScrollbarActivity). A new tree has none, as a printed page or an image
// does.
enum {
    PrLayoutScrollbarKind_None,
    PrLayoutScrollbarKind_Room,
    PrLayoutScrollbarKind_Overlay,
};
typedef uint8_t PrLayoutScrollbarKind;

// The widths, in px, of scrollbars that take room, for scrollbar-width auto and thin: the same on every platform, so
// that content lays out alike everywhere, at the widths that content made for the web commonly meets.
PR_CONSTANT float kPrLayoutScrollbarWidth = 15.0f;
PR_CONSTANT float kPrLayoutScrollbarThinWidth = 11.0f;

// The width, in px, of the strip along a box's edge where an overlay scrollbar is drawn. The scrollbar takes up no
// space, so content that must not be covered by it, such as a table's last column, leaves this much space clear.
PR_CONSTANT float kPrLayoutScrollbarOverlayBand = 12.0f;

// Sets or returns the kind of the tree's scrollbars. Setting another kind lays the tree out and paints it again at its
// next layout.
void prLayoutTreeSetScrollbarKind(PrLayoutTree* tree, PrLayoutScrollbarKind kind);
PrLayoutScrollbarKind prLayoutTreeScrollbarKind(const PrLayoutTree* tree);

// Sets or returns whether the tree's scrollbars show only while their container is active, and otherwise always
// (PrLayoutScrollbarActivity), as the user prefers. They show always until this is set. A scene holds the value, which
// the compositor that presents it follows.
void prLayoutTreeSetScrollbarsWhileActive(PrLayoutTree* tree, bool whileActive);
bool prLayoutTreeScrollbarsWhileActive(const PrLayoutTree* tree);

// Sets or returns whether the viewport shows scrollbars, as the root's overflow asks. It does until this is set. A
// viewport whose extent follows its content, as that of a document painted in a box of its size does, shows none.
// Setting another value lays the tree out again at its next layout.
void prLayoutTreeSetViewportScrollbars(PrLayoutTree* tree, bool shows);
bool prLayoutTreeViewportScrollbars(const PrLayoutTree* tree);

// Returns the text font of a font group that names none (PrLayoutTreeDesc::font), or null if the tree has none.
PrTextFont* PR_NULLABLE prLayoutTreeDefaultFont(const PrLayoutTree* tree);

// ---------------------------------------------------------------------------------------------------------------------
// Nodes

// The kind of a node. Its flags say whether the node is a box that its record styles, rather than content of its
// parent's lines, and whether it is an element, whose children are laid out in it.
enum {
    PrLayoutNodeKindFlag_Box = 1u << 2,
    PrLayoutNodeKindFlag_Element = 1u << 3,

    PrLayoutNodeKind_Text = 0,
    PrLayoutNodeKind_LineBreak = 1,     // a forced line break, as HTML renders br
    PrLayoutNodeKind_Replaced = PrLayoutNodeKindFlag_Box,
    PrLayoutNodeKind_Element = PrLayoutNodeKindFlag_Box | PrLayoutNodeKindFlag_Element,

    // An element that HTML lays out as a widget (html/#button-layout). In block flow at a justify-self of normal, its
    // auto inline size is its fit-content size rather than the stretch-fit size. Everywhere else it is laid out as an
    // element.
    PrLayoutNodeKind_SemiReplaced = PrLayoutNodeKind_Element | 1,
};
typedef uint8_t PrLayoutNodeKind;

// Creates a node as the last child of element `parent`, or detached if `parent` is kPrLayoutNodeNone. The node is an
// element styled by record `style`, a text node of `text`, or a replaced element styled by `style` with no natural
// dimensions and no content. Creating a tree in order, each node under its parent, is cheaper than inserting each node
// afterward.
PrLayoutNode prLayoutNodeCreateElement(PrLayoutTree* tree, PrLayoutNode parent, PrLayoutStyleIndex style);
PrLayoutNode prLayoutNodeCreateText(PrLayoutTree* tree, PrLayoutNode parent, PrStringView text);
PrLayoutNode prLayoutNodeCreateReplaced(PrLayoutTree* tree, PrLayoutNode parent, PrLayoutStyleIndex style);

// Creates a semi-replaced element in the same way as prLayoutNodeCreateElement creates an element.
PrLayoutNode prLayoutNodeCreateSemiReplaced(PrLayoutTree* tree, PrLayoutNode parent, PrLayoutStyleIndex style);

// Creates a line break in the same way as prLayoutNodeCreateElement creates an element. A line break has no children
// and forces a line break in its inline formatting context, whatever its white space. Only its `clear` and its display
// are read from its record. Its line is set in its parent's font, like the text around it.
PrLayoutNode prLayoutNodeCreateLineBreak(PrLayoutTree* tree, PrLayoutNode parent, PrLayoutStyleIndex style);

// Creates a copy of the subtree of `node` as the last child of element `parent`, and returns the copy of `node`. Each
// node of the copy has its original's kind, record, record for the first formatted line, text, natural dimensions,
// content and rendered flags, and no key. The cost is the size of the subtree.
PrLayoutNode prLayoutTreeCopy(PrLayoutTree* tree, PrLayoutNode node, PrLayoutNode parent);

// Removes the node from its parent and destroys it and its descendants.
void prLayoutTreeErase(PrLayoutTree* tree, PrLayoutNode node);

// Returns true if `node` is a node the tree created and has not erased.
bool prLayoutNodeIsValid(const PrLayoutTree* tree, PrLayoutNode node);

// Returns the kind of a node.
PrLayoutNodeKind prLayoutNodeKind(const PrLayoutTree* tree, PrLayoutNode node);

// Returns the viewport's root in the last layout (prLayoutTreeLayout), or kPrLayoutNodeNone.
PrLayoutNode prLayoutTreeRoot(const PrLayoutTree* tree);

// Inserts detached `node` as a child of element `parent`, before child `before`, or last if `before` is
// kPrLayoutNodeNone. The node is not the viewport's root or an embedded root of the last layout. A box of the
// viewport's top layer leaves it, and the next layout lays it out where it is inserted.
void prLayoutTreeInsert(PrLayoutTree* tree, PrLayoutNode parent, PrLayoutNode node, PrLayoutNode before);

// Detaches the node from its parent. The node and its descendants remain valid and can be inserted again.
void prLayoutTreeRemove(PrLayoutTree* tree, PrLayoutNode node);

// Tree navigation. Each returns kPrLayoutNodeNone if there is no such node.
PrLayoutNode prLayoutNodeParent(const PrLayoutTree* tree, PrLayoutNode node);
PrLayoutNode prLayoutNodeFirstChild(const PrLayoutTree* tree, PrLayoutNode node);
PrLayoutNode prLayoutNodeLastChild(const PrLayoutTree* tree, PrLayoutNode node);
PrLayoutNode prLayoutNodePreviousSibling(const PrLayoutTree* tree, PrLayoutNode node);
PrLayoutNode prLayoutNodeNextSibling(const PrLayoutTree* tree, PrLayoutNode node);

// Returns a negative number if `a` comes before `b` in preorder, a positive number if it comes after, and zero if they
// are the same node or in no tree together. An ancestor comes before its descendants. The cost follows the depth of the
// nodes and the siblings between the children of their deepest common ancestor that hold them.
int32_t prLayoutNodeCompareOrder(const PrLayoutTree* tree, PrLayoutNode a, PrLayoutNode b);

// ---------------------------------------------------------------------------------------------------------------------
// Styles and text

// Sets the record of a node, or the text of a text node. A text node's record is the one its text is set and painted
// in. It may be kPrLayoutStyleNone, meaning its parent's record, which the text node uses until one is set. A producer
// gives this to text whose properties inherit from an element that generates no box, such as an element with display
// contents (css-display-4/#valdef-display-contents). Every other node has a record.
void prLayoutNodeSetStyle(PrLayoutTree* tree, PrLayoutNode node, PrLayoutStyleIndex style);
void prLayoutNodeSetText(PrLayoutTree* tree, PrLayoutNode text, PrStringView value);

// Records that the descendants of the size query container `container` are to be styled again, for a change that the
// client has yet to apply to them (PrLayoutStyler::styleContents). The next layout lays out the container's content
// again, even if its box is unchanged, and so calls the styler for it first.
void prLayoutNodeRestyleContents(PrLayoutTree* tree, PrLayoutNode container);

// Sets the record that styles `element` on the first formatted line of its block container
// (css-pseudo-4/#first-line-styling), or kPrLayoutStyleNone for none. The text directly in the element is set and
// painted in that record on that line. A block container's record for the line styles its root inline box there: the
// text directly in the container and the line's strut. The producer gives each element on the line a record that
// inherits from its parent's record for the line. An element without one is styled by its own record there.
void prLayoutNodeSetFirstLineStyle(PrLayoutTree* tree, PrLayoutNode element, PrLayoutStyleIndex style);

// Returns the record of a node as set, or kPrLayoutStyleNone for a text node that takes its parent's; or the text of a
// text node, which is valid until any text in the tree changes.
PrLayoutStyleIndex prLayoutNodeStyle(const PrLayoutTree* tree, PrLayoutNode node);
PrStringView prLayoutNodeText(const PrLayoutTree* tree, PrLayoutNode text);

// ---------------------------------------------------------------------------------------------------------------------
// Highlights and the caret
//
// A position in text is a caret before a byte of a text node's text, at an offset from 0 to the text's size. The
// queries of pr/layout_query.h say where the last layout puts a position.

// A position in the text of the text node `node`, as a caret before byte `offset`.
typedef struct PrLayoutTextPosition {
    PrLayoutNode node;
    uint32_t offset;
} PrLayoutTextPosition;

// A highlight of a range of a text node's text, such as a selection (css-pseudo-4/#highlight-pseudos): the bytes from
// `start` to `end`, whose boxes (prLayoutNodeTextRangeBoxes) are filled with `background` behind the text, and whose
// glyphs are painted in `color`. A color with zero alpha keeps the text's own color. A highlight may also draw a line
// under its text, as a spelling error's does (css-text-decor-4/#valdef-text-decoration-line-spelling-error), in front
// of the glyphs.
PR_NO_PADDING_BEGIN
typedef struct PrLayoutHighlight {
    uint32_t start;
    uint32_t end;
    PrColor16 color;
    PrColor16 background;
    PrColor16 underline;                // the color of the line under the text, or zero alpha for none
    PrDrawDecorationStyle underlineStyle;
    uint8_t _pad[7];
} PrLayoutHighlight;
PR_NO_PADDING_END

// Sets the highlights of a text node, copied from `highlights`, which paint in order, each over those before it. A
// count of zero removes them. The part of a glyph that a highlight covers is painted in the highlight's color, so a
// highlight may divide a glyph.
void prLayoutNodeSetHighlights(PrLayoutTree* tree, PrLayoutNode text, const PrLayoutHighlight* PR_NULLABLE highlights,
    uint32_t count);

// Returns the number of highlights of a text node, and writes up to `capacity` of them to `out`.
uint32_t prLayoutNodeHighlights(const PrLayoutTree* tree, PrLayoutNode text, PrLayoutHighlight* PR_NULLABLE out,
    uint32_t capacity);

// A caret that a tree paints (css-ui-4/#caret): a bar 1 px wide at `position`, which `affinity` places where the
// position stands at two places, in `color`, across the content area of the text there. A caret paints over its text
// and the text's highlights. A caret is an input of painting and never of layout.
typedef struct PrLayoutCaret {
    PrLayoutTextPosition position;
    PrTextAffinity affinity;
    PrColor16 color;
} PrLayoutCaret;

// Sets the carets that the tree paints, replacing those it had. A caret whose node is erased paints nowhere.
void prLayoutTreeSetCarets(PrLayoutTree* tree, const PrLayoutCaret* PR_NULLABLE carets, uint32_t count);

// Writes up to `capacity` of the tree's carets to `out`, and returns how many the tree has.
uint32_t prLayoutTreeCarets(const PrLayoutTree* tree, PrLayoutCaret* PR_NULLABLE out, uint32_t capacity);

// Sets or returns whether the tree's carets keep their places and paint nothing, as in the off part of a blink. The
// carets blink together. A change of this state records nothing, so its cost does not depend on the text. A frame may
// be open when it is set.
void prLayoutTreeSetCaretsHidden(PrLayoutTree* tree, bool hidden);
bool prLayoutTreeCaretsHidden(const PrLayoutTree* tree);

// Set and return the element that the user is editing, or kPrLayoutNodeNone. While an element is edited, the block
// containers inside it clip the content at the end of their lines and show no ellipsis
// (css-overflow-4/#ellipsis-interaction). They do the same while they hold a caret. Scroll anchoring chooses the edited
// element first for the containers that show it (css-scroll-anchoring-1/#anchor-priority-candidates).
void prLayoutTreeSetEdited(PrLayoutTree* tree, PrLayoutNode element);
PrLayoutNode prLayoutTreeEdited(const PrLayoutTree* tree);

// ---------------------------------------------------------------------------------------------------------------------
// Keys

// What a node is to the rendered text steps (html/#rendered-text-collection-steps), which its box does not say.
enum {
    PrLayoutRenderedFlag_Skipped = 1u << 0,         // no part of the text, as generated content is
    PrLayoutRenderedFlag_ChildrenSkipped = 1u << 1, // its children are no part of the text, as a control's value is
    PrLayoutRenderedFlag_Paragraph = 1u << 2,       // two line breaks set it apart, whatever its box
    PrLayoutRenderedFlag_Inline = 1u << 3,          // part of the text around it, whatever its box
};
typedef uint8_t PrLayoutRenderedFlags;

// Sets what `node` is to the rendered text steps. This does not affect layout.
void prLayoutNodeSetRendered(PrLayoutTree* tree, PrLayoutNode node, PrLayoutRenderedFlags flags);

// Sets or returns the client's key for a node. The tree stores keys but never interprets them. Zero, the initial value,
// means no key; a nonzero key must be unique within the tree.
void prLayoutNodeSetKey(PrLayoutTree* tree, PrLayoutNode node, uint64_t key);
uint64_t prLayoutNodeKey(const PrLayoutTree* tree, PrLayoutNode node);

// Returns the node with key `key`, or kPrLayoutNodeNone if there is none.
PrLayoutNode prLayoutNodeFromKey(const PrLayoutTree* tree, uint64_t key);

// ---------------------------------------------------------------------------------------------------------------------
// Replaced elements

// The type of a replaced element's content.
enum {
    PrLayoutContentKind_None,       // nothing is drawn
    PrLayoutContentKind_DrawList,   // a draw list
    PrLayoutContentKind_Painter,    // a painter, drawn at the size that fitting the natural size gives it
    PrLayoutContentKind_Embed,      // a slot that the scene's player fills (PrLayoutScenePlayOptions)
    PrLayoutContentKind_Image,      // an image, stretched over the natural size
    PrLayoutContentKind_Path,       // a path, scaled from its view box over the natural size
};
typedef uint8_t PrLayoutContentKind;

// One part of a replaced element's paths: a path in the space of the view box, and its stroke width in the view box's
// units. A width of zero fills the path.
typedef struct PrLayoutPathPart {
    const PrPath* path;
    float strokeWidth;
} PrLayoutPathPart;

// The paths that a replaced element draws, such as an icon made of several strokes and fills. The parts paint in order,
// in one color. They are in the space of a view box, which is scaled over the content's natural space. The fill rule
// applies to the parts that fill, and the joins and caps apply to the parts that stroke.
//
// The tree keeps its own copy of the parts, with a clone of each path. A clone shares its path's id (prPathId). Paths
// that come from the same source in every round, such as a cache of path data (prPathCacheFind), therefore reuse what
// the renderer derived from them.
typedef struct PrLayoutPath {
    const PrLayoutPathPart* parts;
    uint32_t partCount;
    PrVec2 viewBox;
    PrColor16 color;
    PrPathFillRule rule;
    PrPathJoin join;
    PrPathCap cap;
} PrLayoutPath;

// A replaced element's content. A draw list is in the content's natural coordinate space, with its origin at the top
// left and its size the natural size; an axis with no natural size uses the content box's size. An image and a path's
// view box cover that space. Painting maps the space onto the content box according to object-fit and object-position,
// and clips to the content box. A painter draws at the size that the mapping gives the space, rather than being scaled
// to it, and the tree caches its drawing until that size changes or the client calls prLayoutNodeInvalidateContent.
typedef struct PrLayoutContent {
    PrLayoutContentKind kind;
    union {
        PrDrawList* list;             // DrawList: the tree freezes it and retains a reference
        PrLayoutPainter painter;      // Painter: the tree retains a reference if the painter shares its context
        uint64_t embed;               // Embed: a nonzero id the player uses to look up what fills the slot
        const PrTextureSource* image; // Image: the tree retains a reference
        PrLayoutPath path;            // Path: the tree keeps a clone of the path
    };

    // Image: the brightest color that the image paints, as a multiple of SDR white, or zero for no limit
    // (PrDrawImageFill::limit).
    float limit;

    PrLayoutImageRendering rendering;   // Image

    // Image: how soon the image's texture is needed (PrTextureCacheAsk::priority).
    PrTextureCachePriority priority;

    // Image: true to show the first picture of an image that changes over time, such as an animated GIF, and not to
    // play it (prTextureCachePlay).
    bool still;

    // Image: the timeline that an image whose picture changes plays on, which the client owns, as a widget or a
    // document does to pause or seek it. A zero id plays the image on the texture cache's own timeline of it. Content
    // set again with the timeline as it is now, after a pause or a seek, is drawn again.
    PrTextureTimeline timeline;

    // Image: true if the image is shown with its orientation applied (PrTextureDesc::orientation), and false if it is
    // shown as its stored texels.
    bool upright;

    // A number that the client changes whenever the content draws something else while its other members stay the same,
    // as a painter's drawing does. Content set again at another revision is drawn again.
    uint64_t revision;

    // Returns the text of the element, which has no text in the tree, for the rendered text steps. The caller releases
    // the string. Called with `textContext`, only as the text is read. Null gives no text.
    PrRawString (*PR_NULLABLE text)(void* PR_NULLABLE textContext);
    void* PR_NULLABLE textContext;
} PrLayoutContent;

// Sets a replaced element's natural dimensions or its content. Natural dimensions invalidate layout; content
// invalidates only painting.
void prLayoutNodeSetNaturalSize(PrLayoutTree* tree, PrLayoutNode replaced, PrLayoutNaturalSize size);
void prLayoutNodeSetContent(PrLayoutTree* tree, PrLayoutNode replaced, const PrLayoutContent* content);

// Returns a replaced element's natural dimensions or its content.
PrLayoutNaturalSize prLayoutNodeNaturalSize(const PrLayoutTree* tree, PrLayoutNode replaced);
PrLayoutContent prLayoutNodeContent(const PrLayoutTree* tree, PrLayoutNode replaced);

// Invalidates the cached drawing of a replaced element's painter, so the next paint calls it again. A client calls this
// when state the painter reads has changed.
void prLayoutNodeInvalidateContent(PrLayoutTree* tree, PrLayoutNode replaced);

// Records every box again at the next paint, without laying anything out, as the arrival of a texture that a recording
// waited for does. What the tree keeps of its painters' drawings stays. A tool calls this to measure what a repaint
// keeps.
void prLayoutTreeRepaint(PrLayoutTree* tree);

// Draws again, at the next paint, what the tree draws with each painter whose revision changed since the last call
// (PrLayoutPainter::revision): the replaced elements whose content it is, the boxes whose background, mask or mask
// border layers it paints, and the canvas if the root's background is among them. Returns true if anything is to be
// drawn again. A tree that holds no painter with a revision returns false at once. A client that runs painters whose
// revisions change calls this before each layout.
bool prLayoutTreeRepaintPainters(PrLayoutTree* tree);

// ---------------------------------------------------------------------------------------------------------------------
// Scrolling

// Sets or returns the scroll offset of an element's scroll container, or of the viewport for kPrLayoutNodeNone. The
// viewport scrolls the document and uses the root's overflow value; the root itself does not clip
// (css-overflow-3/#overflow-propagation). The tree stores the offset unclamped, though for a container other than a
// window of a longer content (prLayoutNodeSetVirtualScroll) only as far as a unit reaches, which is past any range it
// has. Painting and queries clamp it to the scroll range of the last layout. Setting an offset drops the container's
// scroll anchor (prLayoutTreeLayout), so the next layout chooses another from where the container then shows.
void prLayoutNodeSetScroll(PrLayoutTree* tree, PrLayoutNode element, PrLayoutScrollVec offset);
PrLayoutScrollVec prLayoutNodeScroll(const PrLayoutTree* tree, PrLayoutNode element);

// A scroll container's content as a window of a longer content, as a list that lays out only the items near what it
// shows is. Along `axes`, the longer content's scrollable overflow reaches from `start` to `end`, in the container's
// unscrolled space, as it would if all of it were laid out, and the content that the container lays out has its origin
// at `base` in it. The other fields along other axes are not read.
typedef struct PrLayoutVirtualScroll {
    PrLayoutScrollFlags axes;
    PrLayoutScrollVec start;
    PrLayoutScrollVec end;
    PrLayoutScrollVec base;
} PrLayoutVirtualScroll;

// Makes the content of the element's scroll container a window of a longer content as `desc` says, or makes it the
// whole content again if `desc` has no axes. Along the window's axes, the container's scroll range is the range of the
// longer content, its offsets are offsets in it, and the scrollbars, keys and smooth scrolls go over all of it. At an
// offset, what the container lays out scrolls by the offset less `base`, which stays within the range of what it lays
// out: past it, the container shows the end of what it lays out, as a compositor's scroll ahead of the client does,
// until the client lays out the window there. The container's offset stays as it is, so a new base moves what it lays
// out under it. Scroll anchoring passes over the container, whose client knows what it shows.
void prLayoutNodeSetVirtualScroll(PrLayoutTree* tree, PrLayoutNode element, PrLayoutVirtualScroll desc);

// Sets the scroll containers, of `count` nodes or the viewport for kPrLayoutNodeNone, whose offsets drive what a
// compositor cannot compute from a scene, as an animation that a scroll drives and the compositor does not play is. A
// compositor moves none of them: it hands the client what each takes of a scroll (PrLayoutScroll), and a frame shows
// each at the client's committed offset, with what the offset drives. Replaces the containers set before. A scene holds
// them.
void prLayoutTreeSetDependentScrolls(PrLayoutTree* tree, const PrLayoutNode* PR_NULLABLE nodes, uint32_t count);

// A move of a scroll container's offset that scroll anchoring made: the element's, or the viewport's for
// kPrLayoutNodeNone.
typedef struct PrLayoutScrollAdjustment {
    PrLayoutNode node;
    PrLayoutScrollVec delta;
} PrLayoutScrollAdjustment;

// Writes to `out` up to `capacity` of the moves that scroll anchoring made since the last call, one for each container,
// and returns how many it wrote. A client calls it until it writes none. A document fires its scroll events for them.
uint32_t prLayoutTreeTakeScrollAdjustments(PrLayoutTree* tree, PrLayoutScrollAdjustment* PR_NULLABLE out, uint32_t capacity);

// ---------------------------------------------------------------------------------------------------------------------
// Layout

// The content of a viewport: the root, a box with no parent or kPrLayoutNodeNone for a viewport with no content, the
// extent of the viewport, and the viewport's top layer, the boxes with no parent rendered over the root, from the
// bottom (css-position-4/#top-layer). A viewport with no root has no top layer.
typedef struct PrLayoutViewport {
    PrLayoutNode root;
    PrLayoutVec extent;
    const PrLayoutNode* PR_NULLABLE topLayer;
    uint32_t topLayerCount;
} PrLayoutViewport;

// A root embedded in the content of a replaced element: a box with no parent, an element or a replaced element such as
// the root svg element of an SVG document, and the extent of its containing block.
typedef struct PrLayoutRoot {
    PrLayoutNode node;
    PrLayoutVec extent;
} PrLayoutRoot;

// Lays out the viewport and `count` embedded roots, committing an open frame first (pr/layout_frame.h).
//
// The viewport's root is laid out in the viewport, whose scrollport is the initial containing block
// (css-display-4/#initial-containing-block), in flow whatever its position. Its background is the canvas's, the
// viewport scrolls it and takes its overflow, and fixed boxes are placed in the viewport. A scene shows it.
//
// Each box of the top layer is laid out after the root, as if it were the root's sibling (css-position-4/#top-styling):
// out of flow in the initial containing block, whose writing mode is the root's (css-writing-modes-4/#principal-flow),
// from a static position at its start corner, or in the viewport if its position is fixed. Its containing block holds
// every box out of flow under it that no box in it holds. The viewport's scene shows the top layer over the root, in
// its order, and none of the root's effects applies to it. A fixed box of the top layer stays in place in the viewport,
// with what it holds, as a fixed box does. Any other scrolls with the viewport's content.
//
// Each embedded root is laid out in flow in a containing block of its extent, which holds every box out of flow under
// it, as an embedded document's root is: by a replaced element's painter (prLayoutNodeDraw), which draws it in its
// content. Viewport units in it are still the viewport's.
//
// Layout is incremental: a block box reuses its cached result, subtree included, when nothing in the subtree changed
// and its constraint space is the same. A change confined to a record's paint groups invalidates no layout.
//
// A layout keeps what each scrolled container shows in place as content moves (css-scroll-anchoring-1). Before it lays
// out, it chooses an anchor for each container whose offset is away from its origin in its block axis and has none,
// from the last layout's boxes: the deepest node near the start of what the container shows. After it lays out, it
// moves the container's offset by as far as the anchor moved in that axis, unless a change that suppresses anchoring
// reached the anchor in a layout in the same viewport extent (css-scroll-anchoring-1/#suppression-triggers). A layout
// that has nothing to lay out anchors nothing.
void prLayoutTreeLayout(PrLayoutTree* tree, const PrLayoutViewport* viewport, const PrLayoutRoot* PR_NULLABLE roots,
    uint32_t count);

// Work counts for the last layout and paint, for tests, benchmarks and debugging. The counters name the work that the
// implementation does, and change when it does.
typedef struct PrLayoutTreeStats {
    uint32_t blocksLaidOut;         // block boxes laid out
    uint32_t blocksReused;          // block boxes whose cached result was reused, subtree included
    uint32_t blocksRestarted;       // block boxes laid out again to place floats where the margins before them resolve
    uint32_t linesLaidOut;          // lines laid out in inline formatting contexts
    uint32_t linesBroken;           // lines broken: one for each line laid out, and one for each retry of a line
    uint32_t linesReused;           // lines taken from the last layout of their context at another block size
    uint32_t inlinesShaped;         // inline formatting contexts whose text was shaped rather than taken from cache
    uint32_t inlinesLeveled;        // of those, the contexts whose bidi levels were resolved, which may reorder
    uint32_t intrinsicsComputed;    // boxes whose intrinsic sizes were computed
    uint32_t intrinsicsReused;      // boxes whose cached intrinsic sizes were reused
    uint32_t measuresComputed;      // measurements of flex items and table cells computed rather than cached
    uint32_t measuresReused;        // measurements taken from cache
    uint32_t measuresReplaced;      // measurements kept in place of an older one of the same box, which is lost
    uint32_t handoffsTaken;         // final layouts that took the layout a measurement made
    uint32_t flexSolved;            // flex containers solved for a measurement, without their items' final layouts
    uint32_t flexLaidOut;           // flex containers laid out
    uint32_t flexItemsFlexed;       // items visited by the rounds of resolving flexible lengths, one per item a round
    uint32_t tablesLaidOut;         // tables whose grids were laid out, not counting their cells' layouts
    uint32_t tableRowsSized;        // rows sized from their cells, one for each row of each table sized
    uint32_t tableRowsPlaced;       // rows placed in a fragment of their table, one for each fragment that holds a row
    uint32_t gridsSolved;           // grid containers solved for a measurement, without their items' final layouts
    uint32_t gridsLaidOut;          // grid containers laid out
    uint32_t boxFragmentsMade;      // fragments made of block containers, flex containers, anonymous and replaced boxes
    uint32_t childrenPublished;     // placements recorded when the layout published its final tree

    // A frame's commit (pr/layout_frame.h): the number of created nodes that continued a committed node and of those
    // created new; of the nodes continued, the number that the frame found away from the next committed node in
    // preorder; the number of committed nodes that no creation continued, erased with their subtrees; and the number of
    // committed parents whose children it relinked.
    uint32_t frameNodesKept;
    uint32_t frameNodesMade;
    uint32_t frameNodesJumped;
    uint32_t frameNodesGone;
    uint32_t frameParentsRelinked;

    uint32_t layersRecorded;        // layer recordings recorded
    uint32_t layersReused;          // layer recordings reused from cache
    uint32_t subtreesRecorded;      // block subtree recordings recorded and cached for later paints
    uint32_t subtreesReused;        // block subtree recordings reused from cache
    uint32_t commandsRecorded;      // draw commands recorded rather than reused

    // Text, for judging how text divides into placed pieces. Leaves are the parts of a text item on a line that are
    // placed separately, and are temporary. Text fragments are what placing leaves creates, and what painting records.
    uint32_t textLeavesPlaced;      // text leaves placed on lines laid out
    uint32_t textFragmentsMade;     // text fragments made, and the bytes of their allocations
    uint64_t textFragmentBytes;
    uint32_t lineChildrenMade;      // children of the line fragments made: text, inline box parts and atomic inlines
    uint32_t textFragmentsRecorded; // text fragments recorded, and the glyph commands they recorded, of the commands
    uint32_t glyphCommandsRecorded;

    // Boxes and text nodes recorded again in a paint that followed no layout change, although nothing they or their
    // descendants paint had changed: work that a finer cache would avoid.
    uint32_t boxesRepaintedUnchanged;

    // The number of stacking contexts whose lists, of the boxes that paint whole in them, painting and hit tests found
    // from the box tree rather than the cache since the last layout or paint began.
    uint32_t stackingListsFound;
} PrLayoutTreeStats;

// Returns the work counts of the last layout and paint. Each layout resets the counts.
PrLayoutTreeStats prLayoutTreeStats(const PrLayoutTree* tree);

// The first difference prLayoutTreeVerify found.
typedef struct PrLayoutTreeDifference {
    PrLayoutNode node;              // the node it concerns, or kPrLayoutNodeNone for the tree as a whole
    PrRawString what;               // a description; the caller releases it with prRawStringReset
} PrLayoutTreeDifference;

// Returns true if the tree's incremental work was correct and bounded, and its pages break no line. Correct: the cached
// layout matches a full layout with no reuse, each cached recording matches a fresh recording, and geometry queries
// match placing every box. Bounded: the last layout did no work unless an input that layout reads had changed, and the
// last paint recorded nothing unless an input that recordings read had changed. On failure, writes the first difference
// to `out` if it is not null. Expensive; for tests and for debugging invalidation.
bool prLayoutTreeVerify(PrLayoutTree* tree, PrLayoutTreeDifference* PR_NULLABLE out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
