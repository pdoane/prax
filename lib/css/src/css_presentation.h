// Rendering documents: the computed style of each element, projected onto a layout tree.
//
// cssom-1 - https://drafts.csswg.org/cssom-1/
//
// A presentation keeps an entry for each node of its document that it styled or presents. The entry holds an element's
// computed style, and the layout node of a node that generates a box. The document marks its nodes (DomNode::style) as
// they change, and an update visits only the marked nodes. It restyles an element that changed, the descendants that a
// change reaches, and the children of an element whose inherited values changed. It changes the layout tree only as
// much as those restyles require.

#pragma once

#include "pr/css_presentation.h"
#include "pr/css_view.h"
#include "pr/dom.h"
#include "pr/hash_index.h"
#include "pr/layout_page.h"
#include "pr/layout_scroller.h"
#include "pr/mutex.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/string_view.h"
#include "pr/task.h"
#include "pr/text_buffer.h"

#include "css/src/css_animate.h"
#include "css/src/css_cascade.h"
#include "css/src/css_palette.h"
#include "css/src/css_presentation_svg.h"
#include "dom/src/dom_agent.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

struct DomNode;

// What applying the box operations that a restyle queued does to an entry's box, besides making or erasing it.
enum {
    CssPresentationBoxOp_Style = 1u << 0,    // sets the box's record from the entry's style
    CssPresentationBoxOp_Text = 1u << 1,     // sets the box's text from the node's data
    CssPresentationBoxOp_Children = 1u << 2, // puts the boxes of the children under the box, in order
    CssPresentationBoxOp_Queued = 1u << 3,   // the entry's node is in the queue
    CssPresentationBoxOp_Content = 1u << 4,  // sets a replaced box's natural size and content from its element

    // Erases the box and makes it again, because the kind of box that the node generates has changed.
    CssPresentationBoxOp_Remake = 1u << 5,
};
typedef uint8_t CssPresentationBoxOps;

// The directionality that an element was last styled with (html/#the-directionality).
enum {
    CssPresentationDirection_Unknown,
    CssPresentationDirection_Ltr,
    CssPresentationDirection_Rtl,
};
typedef uint8_t CssPresentationDirection;

// The state of an image that a style names.
enum {
    CssPresentationImageState_Loading,
    CssPresentationImageState_Loaded,

    // The fetch failed, or the bytes are not an image that the browsing context decodes.
    CssPresentationImageState_Broken,
};
typedef uint8_t CssPresentationImageState;

// Where the gradient stops, filter items and cross-fade items of a projected image start in the presentation's scratch
// arrays. The arrays move as they grow, so an image's pointers into them are set once every image of a value is
// resolved.
struct CssPresentationImageSpans {
    uint32_t stops;
    uint32_t filters;
    uint32_t items;
};

// An image that a style names by URL (css-images-3/#url-notation), which paints once it has loaded.
struct CssPresentationImage {
    PrRawString url;                               // absolute
    CssPresentationImageState state;

    // The nodes whose records named it while it loaded.
    RawArray<const PrDomNode*> waiting;

    // The decoded image, in its stored orientation. An element applies the orientation that displays the image
    // (PrTextureDesc::orientation) according to its image-orientation property. The presentation holds a reference.
    const PrTextureSource* PR_NULLABLE image;

    DomImageVariants variants;                  // an SVG image, whose variants the presentation holds a reference to
    PrLayoutNaturalSize natural;                // as the image's orientation displays it
};

// How an element draws the images that it shows.
struct CssPresentationImageDrawing {
    float limit;                                // the cap under its dynamic-range-limit, or zero for none
    PrLayoutImageRendering rendering;           // the resampling that its image-rendering asks for
    bool oriented;                              // true if its image-orientation applies each image's orientation
    bool dark;                                  // its used color scheme is dark, which an SVG image's document prefers

    bool operator==(const CssPresentationImageDrawing&) const = default;
};

// A fetch of an image for a presentation. The presentation is null once it is destroyed.
struct CssPresentationImageFetch {
    PrCssPresentation* PR_NULLABLE presentation;
    uint32_t image;                             // index into PrCssPresentation::images
};

// The texts that counters give the content of a pseudo-element: the text of each counter() and counters() of its
// content, in order. For a marker whose content is normal, the only text is its marker string.
struct CssCountingTexts {
    RawArray<char> text;
    RawArray<uint32_t> ends;           // the end of each text in `text`
};

// A pseudo-element whose box the presentation generates (css-pseudo-4/#generated-content), as a node that the
// presentation owns. Its parent is its originating element, or the ::before or ::after whose marker it is, and no
// children list it, so neither the document nor a script reaches it. The presentation keys its entry and its box by it,
// as it does an element's, so that a point on its box or on the anonymous boxes of its content hits the originating
// element.
struct CssPresentationPseudo : PrDomNode {
    CssPseudo pseudo;
    CssCountingTexts counters;    // as the last counter pass set them

    // For a marker that shows its marker string: true if the pass made the string from `markerValue`, the list-item
    // value, so that a pass that finds the same value keeps the string. A restyle of the marker clears the flag, since
    // the marker's list style may have changed.
    bool markerKept;
    int32_t markerValue;

    bool outside;                   // for a marker: whether its record was last projected as an outside marker's
};

// The depth of a node among the boxes that the counter pass walks: 0 for the root, and one more for each element around
// it that has a box of its own.
typedef uint32_t CssCountingDepth;

// A counter in the scope of the node that the counter pass is at (css-lists-3/#css-counters-set). Its name is a view of
// the computed value that instantiated it, which outlives the pass.
struct CssCounting {
    PrStringView name;
    bool reversed;
    int32_t value;

    // The depth of the node that instantiated the counter. Its scope ends where the pass leaves that node's parent, or
    // that node itself if `narrow` is set.
    CssCountingDepth depth;
    bool narrow;
};

// A step of the counter pass, in tree order: a node that may change or read counters, or the end of an element's
// subtree.
struct CssCountingStep {
    const PrDomNode* PR_NULLABLE node;          // an element or a pseudo-element, or null for the end of a subtree
    const CssComputedStyle* PR_NULLABLE style;  // the node's style
    CssCountingDepth depth;                     // the node's depth, or the depth of the element whose subtree ends
    bool listItem;                              // the node is a list item (CssPresentationEntry::listItem)
};

// The subtree of an element with style containment, inside which counter-increment and counter-set do not reach the
// counters from outside (css-contain-2/#containment-style).
struct CssCountingBoundary {
    CssCountingDepth depth;       // the element's depth

    // The number of counters in scope after the element's own counter properties applied. The counters from this index
    // on were instantiated inside the subtree.
    uint32_t counters;
};

// What the counter pass reuses from one run to the next.
struct CssCountingScratch {
    RawArray<CssCountingStep> steps;
    RawArray<CssCounting> counters;           // innermost last
    RawArray<CssCountingBoundary> boundaries; // innermost last
    CssCountingTexts texts;
    PrTextBuffer text = {};
    RawArray<char> names;              // the names of the counters that a run took from a point (CssCountingPoint)
    RawArray<uint32_t> points;         // by CssCountingDepth: the step of each point that a run keeps
};

// The counters and containment boundaries in scope at a point of the counter pass, and the quote depth there.
struct CssCountingPoint {
    RawArray<CssCounting> counters;
    RawArray<CssCountingBoundary> boundaries;
    RawArray<char> names;              // the text that the counters' names view
    uint32_t quoteDepth;
};

// Where the next run of the counter pass may start other than at the root: the last element that the last run walked
// and its ancestors, and the state of the pass where each of them closes, after its content that the run walked and
// before its ::after.
struct CssCountingResume {
    RawArray<const PrDomElement*> chain; // by CssCountingDepth; empty if the next run starts at the root
    RawArray<CssCountingPoint> points;   // by CssCountingDepth
};

// The pseudo-elements whose boxes the presentation generates, by index of CssPresentationEntry::pseudos, which is the
// pseudo-element's CssPseudo less CssPseudo_Before.
constexpr uint32_t kCssPresentationPseudos = 5;
constexpr uint32_t kBeforePseudo = CssPseudo_Before - CssPseudo_Before;
constexpr uint32_t kAfterPseudo = CssPseudo_After - CssPseudo_Before;
constexpr uint32_t kMarkerPseudo = CssPseudo_Marker - CssPseudo_Before;
constexpr uint32_t kFieldContentPseudo = CssPseudo_FieldContent - CssPseudo_Before;
constexpr uint32_t kBackdropPseudo = CssPseudo_Backdrop - CssPseudo_Before;

// What a typography group asks of shaping, or null for the shaper's defaults (CssPresentation::featureSets).
struct CssPresentationFeatures {
    const CssStyleValues* group;
    PrTextFeatureSet* PR_NULLABLE set;
};

// The styles of an element's ::first-line and ::first-letter (css-pseudo-4/#first-line-pseudo,
// css-pseudo-4/#first-letter-pseudo), each null if no rule styles it, and what they give its boxes. The first line
// inherits from the element, and the first letter from the first line, as text directly in the element finds them. The
// presentation holds a reference to each style.
struct CssPresentationFirsts {
    const PrDomElement* element;
    const CssComputedStyle* PR_NULLABLE line;
    const CssComputedStyle* PR_NULLABLE letter;

    // True if the element's styles or something in its subtree changed since its boxes last took them (applyFirsts).
    bool stale;

    // The boxes that hold a record for the first formatted line (prLayoutNodeSetFirstLineStyle).
    RawArray<PrLayoutNode> lined;

    // The box of the first letter, an inline box or a float around the first-letter text, or none. It sits before
    // `letterSource`, the text box that the letter was taken from. `letterFull` is the text that box held before the
    // letter was taken. The letter's text is its part from `letterStart` to `letterEnd`, and the box keeps the part
    // after `letterEnd`. No box shows the part before `letterStart`.
    PrLayoutNode letterBox;
    PrLayoutNode letterSource;
    RawArray<char> letterFull;
    uint32_t letterStart;
    uint32_t letterEnd;
};

// A condition of an @container rule that the styles of a size query container's content evaluated against it
// (CssContainerRead), with the truth that it gave at the container's size (CssPresentationEntry::querySize).
struct CssPresentationQueryRead {
    uint32_t condition;             // its index among the rule set's (CssRuleSet::containerConditions)
    CssTruth truth;
};

// The styles before an update of a target that layout may restyle again in the update: an element in the flat subtree
// of a size query container, or a pseudo-element of such a container. A change that a container query makes during
// layout is part of the update's style change event (css-conditional-5/#animated-containers). So the styles before the
// update are the before-change styles of each of the target's restyles in it (css-transitions-1/#before-change-style),
// and its transitions and CSS animations are decided once, from them, as the update's layout settles. An interim style
// starts, cancels and shows nothing.
struct CssPresentationDeferredAnimation {
    const PrDomNode* PR_NULLABLE target;       // an element or a pseudo-element; null once its entry is gone
    const PrDomElement* PR_NULLABLE element;   // the target or the element that originates it, held (domNodeRetain)

    // The target's base style and presented style before the update, null for a target that the update styled first.
    const CssComputedStyle* PR_NULLABLE oldBase;
    const CssComputedStyle* PR_NULLABLE old;

    // The target's latest base style, and what its keyframes compute against, once a restyle in the update gave its
    // animations a base style to restyle for; null before. Each style holds a reference.
    const CssComputedStyle* PR_NULLABLE base;
    const CssComputedStyle* PR_NULLABLE parent;
    CssFontBases rootFont;
    CssColorEnvironment environment;
};

// A node of the document that the presentation styled or generated a box for.
struct CssPresentationEntry {
    const PrDomNode* PR_NULLABLE node;         // null for an entry that is free
    PrLayoutNode layoutNode;                   // kPrLayoutNodeNone if the node has no box in the tree

    // An element's computed style, with its animations. The presentation holds a reference.
    const CssComputedStyle* PR_NULLABLE style;

    const CssComputedStyle* PR_NULLABLE base;  // style without animations if they change it, else null
    bool animated;                             // the element has a transition or a CSS animation
    uint32_t deferredAnimation;                // 1 + its index among deferredAnimations, or 0 for none
    CssAnimateSideEffects sideEffects;         // what the element's animations require of its box
    bool boxed;                                // the node generates a box, as the last restyle said, and the tree has
                                               // the box once the box operations apply

    // True if the node is an element of display contents whose parent's box holds its children's boxes in its place, as
    // the last restyle said.
    bool contents;

    CssPresentationBoxOps ops;                 // what applying the queued box operations does to the box
    bool replaced;                             // the box is a replaced element's, as the last restyle said
    bool semiReplaced;                         // the box is a semi-replaced element's, as the last restyle said

    // The box's record read state outside its style: a color resolved for the display's headroom or the user's
    // preferred scheme. A change to that state projects the record again.
    bool readsOutside;
    bool reprojectPending;                     // the record projects again at the next restyle, its style unchanged
    bool animationReadsOutside;                // the element's animated colors resolved for the display's headroom

    // The pseudo-element's content read the display's headroom or the user's preferred scheme: the colors of an image
    // of its content, or the scheme that picks its marker image. A change to that state makes the content again.
    bool contentReadsOutside;

    // The element's place in the presentation's `remembering`, plus one, or zero if it is not there, and the logical
    // axes in which the style of its box asks for its last remembered size, as its record was last projected.
    uint32_t rememberAt;
    bool asksInline;
    bool asksBlock;

    CssPresentationImageDrawing imageDrawing;           // how the replaced box's image content was last drawn

    // What the styles that the presentation computed have read about the node's children since the entry was made. A
    // read is never cleared.
    DomStructureFlags structure;

    // For an element whose direction is auto, if a style reads :dir(): the directionality that the element was last
    // styled with, which the next restyle compares with after a change to the text under it, or
    // CssPresentationDirection_Unknown if it was not noted. Also records whether such a change is queued
    // (PrCssPresentation::directionQueue).
    CssPresentationDirection direction;
    bool directionQueued;

    // The entries of the rule set at `matchedGeneration` that an element's style was computed from. A restyle that
    // cannot change what the element matches uses them instead of matching (CssCascadeInput::matched). The generation
    // is 0 if there are none.
    RawArray<uint32_t> matched;
    uint32_t matchedGeneration;

    // With `matched`: the element's pseudo-elements that may generate a box (cssCascadeGenerating), which a restyle
    // that takes what the element matched last takes too, or UINT32_MAX until a restyle finds them.
    uint32_t generating;

    // What the element's base style was last computed from on the presentation's own thread, which a restyle that finds
    // the same reuses (CssCascadeMemo).
    CssCascadeMemo memo;

    // An element's ::before, ::after and ::marker, once each has generated a box, or the ::marker of a ::before or an
    // ::after that is a list item. Each has an entry of its own.
    CssPresentationPseudo* PR_NULLABLE pseudos[kCssPresentationPseudos];

    // Whether the node takes part in the counter pass, and whether an element's pseudo-elements or descendants may
    // (dom_counter.h). A pass clears `countsBelow` of the subtrees that it finds hold no participant. `counterChanged`
    // says that the element is listed among the places where participants changed since the last pass
    // (PrCssPresentation::counterChanges).
    bool counts;
    bool countsBelow;
    bool counterChanged;

    // The display of the element, or of the ::before or ::after, makes a list item, as the last restyle said.
    bool listItem;

    bool originates;                // the element has a ::first-line or ::first-letter style (CssPresentation::firsts)

    // For a size query container: the size in px of its content box that layout last styled its content for, in the
    // physical axes of `querySized` (CssContainerAncestor); the conditions that the styles of its content evaluated
    // against it, since the rule set was built; and the physical axes whose size, or whether layout gives one, the
    // container-relative lengths of its content read (CssContainerRead). A new size that changes none of the truths of
    // those conditions and none of those axes restyles nothing.
    PrVec2 querySize;
    CssContainerAxisFlags querySized;
    RawArray<CssPresentationQueryRead> queryReads;
    CssContainerAxisFlags lengthAxes;
    bool queriesSelf;               // a style of one of its pseudo-elements read its size

    // For a size query container: a restyle that would have restyled every element of its flat subtree left them to
    // layout, which gives the container its size first if it lays the container out (restyleContents), so that they are
    // styled once, at that size. `contentsRematch` says that they also match again, and `contentsMade` that the restyle
    // made the container's box, whose children's boxes are then all to be found.
    bool contentsDeferred;
    bool contentsRematch;
    bool contentsMade;

    // The element's style, or one of its pseudo-elements', evaluated a container query or a container-relative length,
    // so a new size of a query container, or a change to which ancestors are query containers, may restyle it. It stays
    // set for as long as the entry lives, which costs at most a restyle or a layout that changes nothing.
    bool queries;
};

// A feature by which the descendants of an element that carry it are restyled at the next update. The features of one
// element form a chain. The element is named by its serial (DomNode::serial), which an element that takes its address
// once it is gone does not have.
struct CssPresentationInvalidation {
    uint64_t element;
    uint32_t feature;               // a cssFeatureHash
    uint32_t next;                  // next feature of the element, or kHashMissing
};

// The state with which one thread of a restyle computes styles. The presentation's own thread is the first.
struct CssPresentationThread {
    CssStyleBuilder builder;
    CssCascadeScratch scratch;
};

// A page-margin box that the presentation gave a page (css-page-3/#margin-boxes): its box, its record, and what its
// content was made from. A later pass that would make the same content keeps the box.
struct CssPageMarginSlot {
    PrLayoutNode node;              // kPrLayoutNodeNone if the page generates no such box
    PrLayoutStyleIndex record;
    PrRawString made;
};

// A box of a link's content in a copy of a running element (css-gcpm-3/#running-elements): the link, the copy, and the
// key that the presentation gave the copied box, whose marks the document's structure makes a link of.
struct CssPageMarginLink {
    const PrDomElement* link;
    uint32_t copy;
    uint64_t key;
};

// The page-margin boxes that a paged presentation gives the pages of its tree's last layout.
struct CssPageMargins {
    RawArray<CssPageMarginSlot> slots;      // PrLayoutMarginBox_Count for each page, from the first
    RawArray<PrLayoutNode> nodes;           // the boxes of `slots` in order, the last children of the root's box
    RawArray<CssPageMarginLink> links;      // in the order of the copies
    uint32_t copies;                        // the number of copies of running elements made, which numbers them
    uint64_t keys;                          // the number of keys given to copied boxes

    // The user agent's declarations of each margin box, by PrLayoutMarginBox, parsed on first use.
    CssDeclarationBlock* PR_NULLABLE defaults[PrLayoutMarginBox_Count];

    // What the last pass was made for: the presentation's version (CssPresentation::version) and the number of pages,
    // if `made` is set. A pass for the same, with the same page boxes, would make the same boxes, and is skipped.
    uint64_t version;
    uint32_t pages;
    bool made;
};

// An element of a subtree whose styles a restyle computes ahead, on several threads, before it walks the subtree.
struct CssPresentationPrefetch {
    PrDomElement* element;
    uint32_t parent;                           // index of the parent element, or kHashMissing for the subtree root
    uint32_t end;                              // index past the element's descendants
    const CssComputedStyle* PR_NULLABLE style; // computed style, referenced by the prefetch until the walk takes it

    // The parent style that `style` was computed under. This is the style of the subtree root, or the prefetched style
    // of the parent. It is the style that the cascade gives, not what a running animation presents. A parent's style
    // that the walk dropped may be freed, and its address taken by another style.
    const CssComputedStyle* PR_NULLABLE parentStyle;

    uint32_t entry;                                // the element's entry, or kHashMissing for an element that is new
    const RawArray<uint32_t>* PR_NULLABLE matched; // what the element matched last, if that still holds
    bool rematch;                                  // true if what the descendants match may have changed
    bool taken;                                    // true once the walk took `style`

    // The element's pseudo-elements that may generate a box (cssCascadeGenerating), found with its style.
    uint32_t generating;
};

// A text font that the presentation's projections made, keyed by its families, style and locale. The key is spelled as
// the bytes at `keyStart` of CssPresentation::textFontKeys.
struct CssPresentationTextFont {
    uint32_t keyStart;
    uint32_t keyLength;
    PrTextFont* font;               // the presentation holds a reference
};

// Text fonts, each made once for its families, style and locale, so that equal fonts are one text font.
struct CssPresentationTextFonts {
    RawArray<CssPresentationTextFont> fonts;
    RawArray<char> keys;
    HashIndex index;
    RawArray<char> key;             // scratch: a key being looked up
    PrTextBuffer families = {};     // scratch: names of a font's families
    RawArray<PrFontFamily> familyViews;
    RawArray<PrFontVariation> variations;   // scratch: a font's font-variation-settings
    CssPaletteChoice palette;               // scratch: a font's palette
};

// A face of the document's fonts that the presentation's font set holds, with a key that the presentation issues and
// the status that the set has for the face.
struct CssPresentationFontFace {
    PrCssFontFace* face;            // the entry holds a reference

    // The root of the shadow tree whose sheets hold the face, whose family the set holds it in by the tree's name for
    // the family (cssAppendTreeFamilyScope), or null for a face of the document's. A face of a sheet that several trees
    // share has an entry in each.
    const PrDomNode* PR_NULLABLE tree;
    uint64_t key;                   // the set's key for the face, unique for the life of the presentation
    PrCssFontFaceStatus status;
    bool described;                 // true if the set holds the face, because it names a family
};

// The rendering of a document through layout.
struct CssPresentation {
    PrDomDocument* document;
    PrFontSet* fonts;               // the document's fonts, layered over the set of the tree's default font

    // The text fonts the projections made, so that equal fonts project to one font group.
    CssPresentationTextFonts textFonts;

    // How the cascade measures fonts for ex, cap, ch and ic (CssFontMeasure), on any restyle thread, in text fonts of
    // its own that `measuring` guards. `readsMetrics` is set once a style has read a metric. From then on, a change of
    // the fonts restyles the elements whose styles read one.
    CssFontMeasure fontMeasure;
    CssPresentationTextFonts measured;
    PrMutex measuring;
    bool readsMetrics;

    RawArray<CssPresentationFontFace> fontFaces;
    KeyIndex fontFaceKeys;          // `fontFaces` by their keys
    HashIndex fontFaceSources;      // `fontFaces` by their faces and trees
    uint64_t nextFontFaceKey;       // key for the next face, starting from 1
    uint64_t fontsVersion;          // the document's fonts version when the set was last brought up to date

    // The number of the faces, the document's and its shadow trees', that had not started loading at the last sync, and
    // the document's fontSetVersion at that time. A face that has started loading since then leaves the count too high,
    // which delays nothing past the next sync.
    uint32_t unloadedFaces;
    uint64_t unloadedFacesVersion;

    PrLayoutTree* tree;

    // What scrolls the tree's containers for the document (pr/layout_scroller.h), and the time of the window's clock at
    // the last step of its smooth scrolls, at which a smooth scroll starts, or absent before the first.
    PrLayoutScroller* scroller;
    PrClockTime scrollTime;

    PrLayoutNode root;                            // the box of the document's root, which the viewport lays out, or
                                                  // none
    PrTextShaper* shaper;                         // the shaper for the tree's text and for the content of svg elements
    PrTextureCache* PR_NULLABLE textures;         // the cache that realizes the tree's images and the rasters of svg
                                                  // content
    RawArray<CssParsedUserAgentSheet> userAgent;
    PrCssSheetConditions conditions; // the document's conditions when the rule set was last built
    CssRuleSet userAgentRules;       // the rules of the user agent's sheets that apply, which `rules` builds on
    CssRuleSet rules;
    CssStyleTable styles;                         // style groups of every thread
    PrDomAgent* agent;                            // agent whose threads the presentation's work runs on
    RawArray<CssPresentationThread> threads;      // one for each of the agent's restyle threads, made by the first
                                                  // restyle
    RawArray<CssPresentationPrefetch> prefetched; // in tree order
    uint32_t prefetchNext;                        // first prefetched element that the walk has not taken
    RawArray<uint32_t> tasks;                     // scratch: roots of the subtrees that the pool computes
    RawArray<CssPresentationEntry> entries;
    RawArray<uint32_t> free;           // free entries
    KeyIndex entrySerials;             // `entries` by their nodes' serials (DomNode::serial), as their boxes' keys
    RawArray<PrLayoutCalcNode> calc;   // scratch: a length's calculation

    // Scratch: a track list's tracks, the names of its lines and of the lines of its automatic repetition, and a grid
    // template's areas.
    RawArray<PrLayoutGridTrack> gridTracks;
    RawArray<PrLayoutGridLineName> gridNames;
    RawArray<PrLayoutGridLineName> gridRepeatNames;
    RawArray<PrLayoutGridArea> gridAreas;

    // The images that styles name by URL, fetched once each and kept for the presentation's life.
    RawArray<CssPresentationImage> images;
    HashIndex imageIndex;                              // `images` by hash of the URL
    RawArray<CssPresentationImageFetch*> imageFetches; // fetches in flight, whose presentation its destruction clears

    // Scratch: an element's background layers, their images' gradient stops, filter items and cross-fade items, the
    // sources that the filter items name, which the presentation holds a reference to until the tree holds its own,
    // where each cross-fade item's stops and items start, and where each layer's start.
    RawArray<PrLayoutBackgroundLayer> backgroundLayers;
    RawArray<PrLayoutColorStop> backgroundStops;
    RawArray<PrLayoutFilter> imageFilters;
    RawArray<PrLayoutSource> imageSources;
    RawArray<PrLayoutCrossFadeItem> crossFadeItems;
    RawArray<CssPresentationImageSpans> crossFadeSpans;  // by index of the item
    RawArray<CssPresentationImageSpans> backgroundSpans; // by index of the layer

    // Scratch: an element's mask layers, where each layer's stops and filter items start, a basic shape's points, and a
    // filter list.
    RawArray<PrLayoutMaskLayer> maskLayers;
    RawArray<CssPresentationImageSpans> maskSpans;       // by index of the layer
    RawArray<PrLayoutLength> shapePoints;
    RawArray<PrLayoutFilter> filters;
    RawArray<PrLayoutShadow> shadows;

    PrLayoutVec extent;                   // viewport of the last update

    // The room in px, across and down, that the root's scrollbars take whatever its content, which viewport-relative
    // lengths leave out of the extent (viewportOf).
    PrVec2 unitGutters;
    PrLayoutNode canvasRoot;              // boxes of the root and the body when the canvas was last projected
    PrLayoutNode canvasBody;
    CssFontBases rootFont;                   // font bases of the root at the last restyle, for root-relative lengths

    // A number that no other presentation has had, nor this one at another time: each update that changes something
    // takes a new one. What was made from the presentation at a version is current while it holds that version.
    uint64_t version;

    bool changed;                            // a node is marked, or the document changed, since the last update
    bool restyleAll;                         // the rule set is out of date, or what every style is relative to changed
    bool rulesStale;                         // the rule set is out of date, except for the rules a change restyles by
                                             // feature
    bool layoutStale;                        // an update changed styles or boxes that no layout has laid out since

    // A layout's restyle of a size query container's content left an element of the top layer, or a ::backdrop, to the
    // restyle after the layout. Their boxes are roots that the layout lays out apart from the container's, which the
    // restyle may not make or erase while the layout runs (deferLayered).
    bool layeredStale;
    PrLayoutVec laidOutIn;                   // the viewport that the last layout laid the tree out in
    bool paintersStale;                      // a painter of the tree may have a new revision (PrLayoutPainter)
    bool settling;                           // a rendering update settles the presentation (prCssPresentationSettle)

    // A compositor shows the composited effects of the animations, which the styles leave out. A presentation that lays
    // its tree out in pages composites none, as its pages come from its layout alone (cssPresentationSetPagination).
    bool compositing;

    bool readsViewport;                      // a computed style resolved a length relative to the viewport's extent

    // The ancestors that container queries select from, which the entries describe (nextAncestor), and whether a style
    // has read the size of a query container (CssPresentationEntry::queries), without which no container's size or
    // change restyles anything.
    CssContainerSource containers;
    bool queried;
    bool countsSiblings;                     // a tree-counting function read the structure (css-values-5)

    // Counts the siblings of the targets of keyframes whose values hold tree-counting functions, as the cascade's
    // scratches count those of the elements that they style. It forgets when they do.
    CssSiblingCounter keyframeSiblings;
    CssMediaReads mediaReads;                // the media features that the media() tests of an if() read
    CssMediaEnvironment mediaRead;           // the environment that they read, if any were read
    bool readsOutside;                       // an entry's readsOutside is set
    const PrDomNode* PR_NULLABLE projecting; // the node whose record is being projected, which an image waits on

    // The logical axes in which the style of the last record projected asks for the last remembered size
    // (css-sizing-4/#last-remembered), which the projection of an element's box reads as it ends.
    bool asksInline;
    bool asksBlock;
    bool contentBoxed; // the box of the last record projected has a content box of its own: it is not an inline box
                       // that is not atomic

    // True once a provider has refined the record of an element (CssBoxProvider::record). Until then, no change to the
    // document reaches a record beyond those that it restyles, so no provider is asked what a change reaches.
    bool refined;
    float headroom;                          // the display's headroom in stops that styles were last projected for

    // The user's preferred scheme and the page's supported schemes that styles were last projected for.
    bool prefersDark;
    CssColorSchemeFlags pageSchemes;
    bool schemesStale;                       // the document's meta elements changed since pageSchemes was read

    PrCssPresentationEmbedding embedding;

    bool mediaStale;                         // the media environment changed since the rule set's media queries were
                                             // answered
    PrCssPresentationStats stats;            // stats of the last update
    PrCssPresentationStats sinceTaken;       // stats of the updates since cssPresentationTakeFrameStats last took them
    PrCssPresentationStats accrued;          // stats of the work done since the last update
    RawArray<PrLayoutNode> erasing;          // layout nodes whose nodes left the document, which the next update erases

    // The nodes whose boxes changed in the restyles since the tree was last brought up to date, which the next update
    // applies before it lays out. A listed node may have left the document since, and the entry's own state says what
    // applying it does.
    RawArray<const PrDomNode*> boxQueue;

    // The queued nodes whose entries were dropped, each with a reference, so that the queue's pointers stay valid until
    // it is applied.
    RawArray<const PrDomNode*> boxQueueDropped;

    // A participant of the counter pass was added, removed or restyled since the last pass, which the next update runs.
    // The elements where the participants changed are listed, each with CssPresentationEntry::counterChanged set,
    // unless a change has no such element, such as a removal, which `countersFromRoot` notes. The next pass then starts
    // at the root.
    bool countersStale;
    RawArray<const PrDomNode*> counterChanges;
    bool countersFromRoot;

    CssCountingScratch counterScratch;
    CssCountingResume counterResume;

    // Pseudo-elements whose entries were dropped. Each is freed once no queue or box refers to it: when the tree is
    // next brought up to date.
    RawArray<CssPresentationPseudo*> retired;

    // The records of the outermost svg elements that the presentation has given boxes (css_presentation_svg.h). A
    // record that its element's entry left is retired, and freed with its content once the tree has erased the box
    // whose painter reads it.
    RawArray<CssPresentationSvg*> svgs;
    RawArray<CssPresentationSvg*> retiredSvgs;

    // What lib/svg keeps for the presentation, what brings the svg content up to date with the notes
    // (cssPresentationSetSvgState), and what the presentation notes for it while it does.
    void* PR_NULLABLE svgState;
    bool (*PR_NULLABLE svgUpdate)(PrCssPresentation* presentation);
    RawArray<CssPresentationSvgNote> svgNotes;
    bool svgInvalid;
    bool svgStale;                  // a record is new or stale since lib/svg last brought the records up to date

    // What resolves the clipPaths, masks and filters that the boxes' effects name by URL, and the nodes whose records
    // name one of them. Those nodes take their sources again when what the sources draw may have changed.
    const CssPresentationReferences* PR_NULLABLE references;
    RawArray<const PrDomNode*> referencing;

    // The elements whose sizes the rendering update records (cssPresentationRememberSizes), in no order: those whose
    // box was last projected with a style that asks for the last remembered size (css-sizing-4/#last-remembered). A
    // dropped entry leaves the list. The elements dropped with a last remembered size since the last rendering update,
    // each holding a reference, which forgets the size of those it finds disconnected.
    RawArray<const PrDomNode*> remembering;
    RawArray<PrDomElement* PR_NONNULL> dropRemembered;

    // What the font properties of each typography group (CssStyleGroup_Typography) other than the initial one ask of
    // shaping, made when a projection first reads the group (cssFontFeatureSet), so that equal groups give one set.
    // Holds a reference to each group and set.
    RawArray<CssPresentationFeatures> featureSets;
    HashIndex featureSetIndex;      // `featureSets` by group

    // The selectable text boxes that the range of the document's selection reached when its highlights were last marked
    // (css_selection.h), in order, and whether the selection or its range changed since.
    RawArray<PrLayoutNode> selected;
    bool selectionStale;

    // The styles of the ::first-line and ::first-letter of each element that originates either, which few do.
    RawArray<CssPresentationFirsts> firsts;
    HashIndex firstsIndex;          // `firsts` by element
    uint32_t foreignBoxes;          // the boxes of foreignObject elements, each a root of the layout tree

    RawArray<CssPresentationInvalidation> invalidations; // invalidations of the elements marked DomStyleFlag_Features
    KeyIndex invalidationIndex;                          // first of each element's `invalidations`, by its serial
    RawArray<uint32_t> features;                         // scratch: features by which an update restyles the
                                                         // descendants of an element
    RawArray<uint32_t> directionQueue;                   // entries whose directionality a change to the text under them
                                                         // may have changed

    // The nodes at which scroll and scrollend events are due at the next run of the scroll steps: elements, or the
    // document for the viewport. Each entry holds its node (domNodeHold).
    RawArray<PrDomNode*> scrolled;

    // What scroll anchoring moved each container by since the last run of the scroll steps, summed over the layouts in
    // between. A container that layouts moved and moved back has not scrolled, and gets no scroll event.
    RawArray<PrLayoutScrollAdjustment> anchorMoves;

    // The restyles of this update whose animations wait for its layout to settle (CssPresentationDeferredAnimation).
    RawArray<CssPresentationDeferredAnimation> deferredAnimations;

    // The size query containers whose content a restyle left to layout (CssPresentationEntry::contentsDeferred), each
    // retained. The update restyles after layout the content of those that layout did not lay out.
    RawArray<PrDomElement* PR_NONNULL> deferredContents;

    // The boxes in the margins of a paged presentation's pages (css_presentation_page.h).
    CssPageMargins pageMargins;
};

// Returns the entry of `node`, or kHashMissing if the presentation has none.
inline uint32_t cssPresentationNodeEntry(const CssPresentation* presentation, const PrDomNode* node) {
    uint32_t at = node->presentationEntry - 1;
    bool own = node->presentationEntry != 0 && at < presentation->entries.count && presentation->entries.data[at].node == node;
    return own ? at : kHashMissing;
}

// Returns the computed style of `node`, or null if the presentation has not styled it.
inline const CssComputedStyle* PR_NULLABLE cssPresentationNodeStyle(const CssPresentation* presentation,
        const PrDomNode* node) {
    uint32_t at = cssPresentationNodeEntry(presentation, node);
    return at != kHashMissing ? presentation->entries.data[at].style : nullptr;
}

// Returns the style of `node` without its animations, or null if the presentation has not styled it.
inline const CssComputedStyle* PR_NULLABLE cssPresentationBaseStyle(const CssPresentation* presentation,
        const PrDomNode* node) {
    uint32_t at = cssPresentationNodeEntry(presentation, node);
    if (at == kHashMissing)
        return nullptr;
    const CssPresentationEntry& entry = presentation->entries.data[at];
    return entry.base != nullptr ? entry.base : entry.style;
}

// Records that the document changed in a way that can change any element's style, such as its sheets or its media
// environment.
inline void cssPresentationChanged(CssPresentation* presentation) {
    presentation->changed = true;
    presentation->restyleAll = true;
}

// Records that the content of a painter in the presentation's tree may have changed, as an animated image's does. The
// next update redraws the content of each painter whose revision changed (prLayoutTreeRepaintPainters).
inline void cssPresentationPaintersChanged(CssPresentation* presentation) {
    presentation->paintersStale = true;
}

// Records that the document's meta elements changed, which can change the page's supported color schemes.
inline void cssPresentationMetaChanged(CssPresentation* presentation) {
    presentation->changed = true;
    presentation->schemesStale = true;
}

// Records that the document's media environment changed. This restyles every element if a media query of the document's
// sheets now gives a different answer.
inline void cssPresentationMediaChanged(CssPresentation* presentation) {
    presentation->changed = true;
    presentation->mediaStale = true;
}

// Records that a rule of one of the document's sheets was inserted, removed, or had its declarations changed. The rule
// set is out of date. The elements that carry a feature that the rule's selectors are filed under are restyled. If some
// selector of the rule can style any element, every element is restyled.
void cssPresentationRuleChanged(PrCssPresentation* presentation, const CssRuleData* rule);

// Records that the styles of the presentation's restyle read the structure of `reads`, whose change then restyles what
// read it (CssPresentationEntry::structure).
void cssPresentationReadStructure(PrCssPresentation* presentation, Span<const CssStructureRead> reads);

// Records that a resource document that the document's references name has loaded (dom_resource.h). What the IDs of the
// references name may have changed, and the uses that reference it are synchronized at the next restyle.
void cssPresentationResourceLoaded(PrCssPresentation* presentation);

// Notify the presentation of changes to its document. Each function is called for a node that is connected. An
// attribute change is reported with the old value and the new value, each the null view for none, and so is a change to
// an element's classes that no attribute made (domElementSetClasses). A state change names the pseudo-classes whose
// state changed.
void cssPresentationInserted(PrCssPresentation* presentation, PrDomNode* node);
void cssPresentationRemoving(PrCssPresentation* presentation, PrDomNode* node);
void cssPresentationClassesChanged(PrCssPresentation* presentation, PrDomElement* element, PrStringView oldValue,
    PrStringView value);
void cssPresentationAttributeChanged(PrCssPresentation* presentation, PrDomElement* element, DomNamespaceId space,
    PrStringView name, PrStringView oldValue, PrStringView value);
void cssPresentationDataChanged(PrCssPresentation* presentation, PrDomNode* node);
void cssPresentationContentChanged(PrCssPresentation* presentation, PrDomElement* element);
void cssPresentationStateChanged(PrCssPresentation* presentation, PrDomElement* element, const CssPseudoClass* states,
    uint32_t count);

// Notify the presentation of changes to the flat tree (css-shadow-1/#flattening), each of a node that is connected. A
// slot's assigned nodes changed from `before`: the nodes that it lost leave the flat tree unless another slot took
// them, and its fallback content leaves or returns. An element became a shadow host, and its children left the flat
// tree.
void cssPresentationSlotChanged(PrCssPresentation* presentation, PrDomElement* slot,
    PrDomNode* const PR_NONNULL* PR_NULLABLE before, uint32_t beforeCount);
void cssPresentationShadowAttached(PrCssPresentation* presentation, PrDomElement* host);

// Projects the record of the element's box again, because the element gained or lost a wheel listener that is not
// passive (PrLayoutWheelEvents).
void cssPresentationWheelListenersChanged(PrCssPresentation* presentation, PrDomElement* element);

// Restyles the element, whose place in its document's top layer changed: it was added, it was moved to the top, its
// removal was requested, or it was removed (dom_top_layer.h). Its style follows whether it is in the top layer, and the
// boxes of the top layer are laid out in its order.
void cssPresentationTopLayerChanged(PrCssPresentation* presentation, PrDomElement* element);

// Removes from the top layer each element pending removal whose presented overlay is none, or that is not rendered
// (css-position-4/#process-top-layer-removals). An element whose overlay a transition keeps auto stays until it ends.
void cssPresentationProcessTopLayerRemovals(PrCssPresentation* presentation);

// Restyles the elements that a change to the element's states that no attribute decides can reach. Those states are
// whether the element is defined as a custom element (:defined), and its custom states (:state()).
void cssPresentationStatesChanged(PrCssPresentation* presentation, PrDomElement* element);

// Tells the presentation that the value of the text control `element` changed, so that its ::field-content shows it.
void cssPresentationFieldChanged(PrCssPresentation* presentation, PrDomElement* element);

// Restyles the elements that a change to the host's answers for `states` can reach (DomDocumentHost::elementState).
// Links are invalidated as a change of their href is, because their :link and :visited depend on it.
void cssPresentationHostStatesChanged(PrCssPresentation* presentation, PrDomHostState states);

// Brings the presentation's styles, its tree and the tree's layout up to date with the document, on the caller's
// thread, as a synchronous query needs. The document's host does it if it brings up to date what it draws in the boxes
// (DomDocumentHost::updatePresentation). Otherwise the presentation is updated alone, at the extent of the host's
// viewport or of its last update.
void cssPresentationFlush(PrCssPresentation* presentation);

// Brings the layout up to date, then records the last remembered size of each element in the presentation's
// `remembering` whose box does not skip its contents, in each axis in which its style asks for it, and forgets that of
// each element dropped since the last call that is no longer connected (css-sizing-4/#last-remembered), as the
// rendering update does when it gathers resize observations. The size is the element's state, which outlasts its box. A
// box's projection forgets the size in each axis in which the box's style does not ask for it.
void cssPresentationRememberSizes(PrCssPresentation* presentation);

// The two steps of prCssPresentationUpdate, between which the browsing context brings up to date what it draws in the
// boxes, such as the content of svg elements (css_presentation_svg.h). The first brings the styles and the boxes up to
// date. The second lays the boxes out if anything changed or the viewport's extent is not the one that they were last
// laid out in, and returns true if it did.
void cssPresentationUpdateBoxes(PrCssPresentation* presentation, PrLayoutVec extent);
bool cssPresentationUpdateLayout(PrCssPresentation* presentation, PrLayoutVec extent);

// Writes what the last layout gives a progress-based timeline: where it put the scroll of the scroll container that the
// timeline follows, and the subject, and that container's element to `scroller`. Returns false if the timeline's
// element has no box, or finds no scroll container, which makes the timeline inactive.
bool cssPresentationMeasureTimeline(PrCssPresentation* presentation, const PrCssTimeline* timeline,
    CssTimelineGeometry* out, PrDomElement* PR_NULLABLE* PR_NONNULL scroller);

// Writes the scroll container that a progress-based timeline follows in the last layout, the layout node of its element
// or kPrLayoutNodeNone for the viewport, and returns true, or returns false if it finds none (timelineGeometry).
bool cssPresentationTimelineContainer(PrCssPresentation* presentation, const PrCssTimeline* timeline, PrLayoutNode* out);

// Writes the scroll that a compositor follows for a progress-based timeline, from what the last layout gives it, and
// returns true, or returns false if the timeline is inactive.
bool cssPresentationTrackScroll(PrCssPresentation* presentation, const PrCssTimeline* timeline, PrLayoutTrackScroll* out);

// Sets a progress-based timeline to what the last layout gives it (cssTimelineSample).
void cssPresentationSampleTimeline(PrCssPresentation* presentation, PrCssTimeline* timeline);

// Returns true if the content of an svg element is stale for its box's new extent, as of the last layout, which the
// next update brings in.
bool cssPresentationSvgsResized(PrCssPresentation* presentation);

// Returns true if lib/svg has nothing to bring up to date in the presentation: it keeps no state for it, or the
// presentation has no record of an outermost svg element that is new or stale, no notes, and nothing invalidated.
inline bool cssPresentationSvgIdle(const CssPresentation* presentation) {
    return presentation->svgState == nullptr ||
        (!presentation->svgStale && presentation->svgNotes.count == 0 && !presentation->svgInvalid);
}

// Returns the layout node that presents `node`, which is an element or a text node, as of the last update, or
// kPrLayoutNodeNone.
PrLayoutNode cssPresentationBox(const PrCssPresentation* presentation, const PrDomNode* node);

// Returns the box that scrolls for `element`: its own, or the field of a one-line text control, which is what scrolls
// there (lib/html's sheet). Returns kPrLayoutNodeNone if the element has no box.
PrLayoutNode cssPresentationScrollBox(PrCssPresentation* presentation, const PrDomElement* element);

// Returns the node of the document that a layout node presents, or null.
PrDomNode* PR_NULLABLE cssPresentationNodeFromLayout(const PrCssPresentation* presentation, PrLayoutNode node);

// Appends the topmost `limit` nodes under `point`, in viewport coordinates as of the last layout, to `out`, topmost
// first and each once. These are the nodes whose boxes are hit (prCssPresentationHitTest). A hit box may contribute no
// node: a replaced element whose pointer-events is none contributes only the nodes of its content, and a node that a
// modal dialog makes inert contributes none (html/#blocked-by-a-modal-dialog). The elements of an outermost svg
// element's content that are hit come before the svg element, and the nodes of a foreignObject's content come before
// the foreignObject. An element of a use element's shadow tree stands for itself. The hit test stops once it has found
// `limit` nodes.
void cssPresentationHits(PrCssPresentation* presentation, PrLayoutVec point, uint32_t limit, RawArray<PrDomNode*>* out);

// Returns the element's computed style as of the last update, or null if the presentation did not style it.
const CssComputedStyle* PR_NULLABLE cssPresentationStyle(const PrCssPresentation* presentation, const PrDomElement* element);

// Returns true if the element is being rendered (html/#being-rendered) and the user can interact with it: it generates
// a box, is an element of display contents, or is SVG content or a canvas's fallback content that is displayed, its
// visibility is visible, and it is not inert (css-ui-4/#inertness). The presentation first styles the document, every
// new element included, as a synchronous query does.
bool cssPresentationIsInteractive(PrCssPresentation* presentation, const PrDomElement* element);

// Returns true if the element is inert (html/#inert, css-ui-4/#inertness): a modal dialog blocks it, or its
// interactivity computes to inert. The presentation first styles the document, as cssPresentationIsInteractive does.
bool cssPresentationIsInert(PrCssPresentation* presentation, const PrDomElement* element);

// Returns the node of the document that the box `box` presents, or null for an anonymous box.
const PrDomNode* PR_NULLABLE cssPresentationBoxNode(const PrCssPresentation* presentation, PrLayoutNode box);

// Returns the Text node whose data the text box `text` shows part of, and writes to `start` the byte of the data that
// the box's text starts at, or returns null for a box that shows no node's data, as generated content's does. The boxes
// of a Text node show its data from its first byte, except where a ::first-letter takes the letter into a box of its
// own, which shows the letter, and the node's box the rest.
const PrDomNode* PR_NULLABLE cssPresentationTextSource(const PrCssPresentation* presentation, PrLayoutNode text,
    uint32_t* start);

// Writes to `out` the position in a text box that shows byte `offset` of the data of the Text node `text`, and returns
// false if no box shows the node. Where the letter's box and the node's box meet, `upstream` chooses the letter's. A
// byte that no box shows, before the letter, is at the start of the letter.
bool cssPresentationTextBox(const PrCssPresentation* presentation, const PrDomNode* text, uint32_t offset, bool upstream,
    PrLayoutTextPosition* out);

// Returns the style of `element` matched where it is, but inheriting from `parent`, as an element of a use element's
// shadow tree inherits (SVG2/struct.html#UseElement). `element` may be outside the document, as such a tree's elements
// are. The caller holds one reference. Called on the presentation's thread, outside a restyle.
const CssComputedStyle* cssPresentationStyleUnder(PrCssPresentation* presentation, const PrDomElement* element,
    const CssComputedStyle* PR_NULLABLE parent);

// Returns the style of the ::first-line or ::first-letter `pseudo` of `element`, inheriting from `parent`, or null if
// no rule styles it. The caller owns a reference to the style. Called on the presentation's thread, outside a restyle.
const CssComputedStyle* PR_NULLABLE cssPresentationPseudoStyleUnder(PrCssPresentation* presentation,
    const PrDomElement* element, CssPseudo pseudo, const CssComputedStyle* PR_NULLABLE parent);

// Returns the style that the declaration blocks `blocks` give a box that no element generates, in the order of the
// cascade, inheriting from `parent`: a page context's or a page-margin box's (cssCascadeBlocks). The box computes its
// content as `pseudo` does. The caller holds one reference. Called on the presentation's thread, outside a restyle.
const CssComputedStyle* cssPresentationStyleOfBlocks(PrCssPresentation* presentation,
    const CssComputedStyle* PR_NULLABLE parent, CssPseudo pseudo,
    const CssDeclarationBlock* PR_NONNULL const* PR_NONNULL blocks, uint32_t count);

// Returns the layout record that the computed style `style` projects onto, as an element's does.
PrLayoutStyleIndex cssPresentationRecord(PrCssPresentation* presentation, const CssComputedStyle* style);

// Returns the record of an anonymous box in a box styled by `parent`, which inherits what inherits from it and takes
// the initial values of the rest, as the boxes of generated content do.
PrLayoutStyleIndex cssPresentationAnonymousRecord(PrCssPresentation* presentation, const CssComputedStyle* parent);

// Returns true if the image that the url `value` names has loaded. Starts fetching the image if no style has named it
// before.
bool cssPresentationImageReady(PrCssPresentation* presentation, CssValueRun value);

// Creates a replaced box as the last child of `box` that shows the image that the url `value` names, in a box styled by
// `style`, and returns true. Starts fetching the image if no style has named it before. Returns false, and creates
// nothing, while the image loads, and if it failed to.
bool cssPresentationCreateImage(PrCssPresentation* presentation, PrLayoutNode box, const CssComputedStyle* style,
    CssValueRun value);

// Puts the children of the root's box in order, the page-margin boxes last (CssPageMargins::nodes), and removes the
// children that belong to nothing.
void cssPresentationReconcileRoot(PrCssPresentation* presentation);

// Projects again, at the next update, the boxes that name a source of the references (CssPresentationReferences),
// because what a source draws may have changed.
void cssPresentationReprojectReferencing(PrCssPresentation* presentation);

// Returns what the presentation's colors resolve for: the display's headroom, the user's preferred scheme and the
// page's supported schemes, as of the last update.
CssColorEnvironment cssPresentationColorEnvironment(const PrCssPresentation* presentation);

// Returns the context that colors on `element` resolve in once the presentation's styles are brought up to date, as a
// query of computed values brings them: the element's color and its computed style, or the initial values for an
// element that the presentation does not style. The style that the context names is valid until the presentation next
// restyles. Called on the presentation's thread, outside a restyle.
CssColorContext cssPresentationColorContext(PrCssPresentation* presentation, const PrDomElement* element);

// Returns the element's computed style once the presentation's styles are brought up to date, as a query of computed
// values brings them, or null for an element that the presentation does not style. The style is valid until the
// presentation next restyles. Called on the presentation's thread, outside a restyle.
const CssComputedStyle* PR_NULLABLE cssPresentationStyleCurrent(PrCssPresentation* presentation, const PrDomElement* element);

// Restyles the content that the last restyle left to layout (CssPresentationEntry::contentsDeferred), at the sizes that
// layout gave the containers last, for a reader of the styles before the layout. Called after
// cssPresentationUpdateBoxes, outside a restyle.
void cssPresentationRestyleDeferredContents(PrCssPresentation* presentation);

// Styles the element again at the next update, with its pseudo-elements, because an effect that targets one of them
// changed (CssPresentationHooks::effectChanged).
void cssPresentationEffectChanged(PrCssPresentation* presentation, const PrDomElement* element);

// Restyles the element, whose animated attributes changed, and projects its box again (cssElementAnimated).
void cssPresentationAttributesAnimated(PrCssPresentation* presentation, PrDomElement* element);

// Samples the effects of the element, or of its pseudo-element `pseudo`, again at the next update.
void cssPresentationAnimateTarget(PrCssPresentation* presentation, const PrDomElement* element, CssPseudo pseudo);

// Maps `count` points in place from the content box of the box of the replaced element `element`, from its top left, to
// viewport coordinates as of the last layout, through every transform and scroll offset around the box. Points are in
// CSS pixels. Returns false if the element has no box, or a projection puts a point behind the eye.
bool cssPresentationMapFromContent(PrCssPresentation* presentation, const PrDomElement* element, PrDVec2* points,
    uint32_t count);

// Scrolls the scroll container `node`, or the viewport for kPrLayoutNodeNone, to `offset` within its range as the last
// layout left it (cssom-view-1/#perform-a-scroll), at once, or smoothly if `smooth` is set and the user does not prefer
// reduced motion. A scroll stops a smooth scroll of the container that runs. If the offset changes, a scroll event is
// due at each run of the scroll steps that moves it, and scrollend at the run that ends it, at the element or, for the
// viewport, at the document. Does nothing for a node that is not a scroll container.
void cssPresentationScrollTo(PrCssPresentation* presentation, PrLayoutNode node, PrLayoutScrollVec offset, bool smooth);

// Returns true if a scroll of `node`, or of the viewport for kPrLayoutNodeNone, that `behavior` asks for moves
// smoothly: smooth, or auto where the box's element, or the root element for the viewport, has a scroll-behavior of
// smooth.
bool cssPresentationScrollsSmoothly(PrCssPresentation* presentation, PrLayoutNode node, PrCssScrollBehavior behavior);

// Moves the scroll container `node` to `offset` within its range, and returns where it went, without anything that a
// scroll does besides: no events, no smooth scroll. A scroll that is worked out from where earlier ones leave the
// boxes, as scrolling into view is, tries each this way, and then puts it back and scrolls it.
PrLayoutScrollVec cssPresentationScrollTrial(PrCssPresentation* presentation, PrLayoutNode node, PrLayoutScrollVec offset);

// Moves each smooth scroll to where it is at `time`, the time of the window's frame on its clock, which queues its
// scroll events.
void cssPresentationStepSmoothScrolls(PrCssPresentation* presentation, PrClockTime time);

// Fires the scroll events, then the scrollend events, that are due (cssom-view-1/#document-run-the-scroll-steps). An
// event at the document bubbles.
void cssPresentationRunScrollSteps(PrCssPresentation* presentation);

// Dispatches the events of the document's animations that wait in its queue: the events of transitions and CSS
// animations at their elements, and the playback events of animations at the animations, in the order in which they
// happened (web-animations-1/#update-animations-and-send-events).
void cssPresentationSendAnimationEvents(PrCssPresentation* presentation);

// Returns the pseudo-element `pseudo` of the element that the presentation generates, or null if it generates none.
const PrDomNode* PR_NULLABLE cssPresentationPseudoNode(const PrCssPresentation* presentation,
    const PrDomElement* element, CssPseudo pseudo);

// Returns true if the presentation's last rendering update recorded its document as it now is: no change of the
// document waits for its styles, no animation's play or pause waits for a frame, and nothing that the scene draws, its
// painters, textures and fonts, changed since or waits for a layout that may request fonts
// (cssPresentationAwaitsFontRequests). What changes with time, as running animations and smooth scrolls do, leaves it
// current.
bool cssPresentationIsCurrent(const PrCssPresentation* presentation);

// Returns true if the presentation has work for the next rendering update: what makes it not current
// (cssPresentationIsCurrent), events of scrolls or of animations to fire, a smooth scroll that runs, or a scene to
// record again for the listeners that make the wheel wait over the viewport.
bool cssPresentationHasWork(const PrCssPresentation* presentation);

// Returns true if a layout of the presentation may request fonts that are not loaded. This is the case if the document
// has a face that has not started loading, and the presentation's text has not been laid out since the document or its
// fonts changed. Until that layout, the document's FontFaceSet is pending on the environment
// (css-font-loading-3/#fontfaceset-pending-on-the-environment), and a rendering update lays the document out.
bool cssPresentationAwaitsFontRequests(const PrCssPresentation* presentation);

// Returns true if a face of a shadow tree's sheets is loading. The document's FontFaceSet holds no such face, and its
// text's layout depends on the font, so the set is pending on the environment until the face settles
// (css-font-loading-3/#fontfaceset-pending-on-the-environment).
bool cssPresentationLoadsTreeFaces(const PrCssPresentation* presentation);

// Brings the presentation's styles up to date with the document, for a query that reads styles and no layout, in the
// extent that they were last computed for. Style changes start their transitions here. The tree takes the box changes
// at the next update. Then the document's FontFaceSet switches to loaded if it was waiting only for this update
// (cssFontsReadinessChanged).
void cssPresentationUpdateStyle(PrCssPresentation* presentation);

// Fills `out` with the computed style of the element, or of its pseudo-element `pseudo`, as declarations of the
// resolved value of each property that the engine renders (cssom-1/#resolved-values), in the order of their names,
// followed by its custom properties, after updating the presentation. Leaves `out` unchanged if `*version` is the
// presentation's current version (CssPresentation::version), with which it was filled. Otherwise records it.
void cssPresentationComputedBlock(PrCssPresentation* presentation, const PrDomElement* element, CssPseudo pseudo,
    CssDeclarationBlock* out, uint64_t* version);

// Serializes the resolved value of the longhand `property` of the computed style of the element, or of its
// pseudo-element `pseudo`, to `out`, after updating the presentation's styles, and also its layout if the value is a
// used value. The result matches the declaration of the property in cssPresentationComputedBlock. Writes nothing for a
// property that the engine does not render, or an element that it did not style.
bool cssPresentationComputedValue(PrCssPresentation* presentation, const PrDomElement* element, CssPseudo pseudo,
    PrCssProperty property, PrTextBuffer* out);

// Writes the size in px of one `unit`, a length unit, for `element` to `out`. A font-relative unit resolves against the
// element's font or the root's, and a viewport unit against the presentation's viewport. Returns false if the
// presentation has not styled the element, or if an element's style cannot resolve the unit, such as a container unit.
bool cssPresentationUnitPx(PrCssPresentation* presentation, const PrDomElement* element, PrCssUnit unit, double* out);

// Serializes the resolved value of the longhand `property` of the element as the presentation last styled it, without
// updating it, for a reader inside the presentation's update. A used value that the layout gives is the computed value.
// Returns false, writing nothing, for an element that the presentation did not style.
bool cssPresentationStyledValue(PrCssPresentation* presentation, const PrDomElement* element, PrCssProperty property,
    PrTextBuffer* out);

// Serializes the computed value of the custom property `name` of the element, or of its pseudo-element `pseudo`, to
// `out`, after updating the presentation's styles. The result matches the declaration of the property in
// cssPresentationComputedBlock. Writes nothing for a property without a valid value, or an element that it did not
// style.
bool cssPresentationComputedCustomValue(PrCssPresentation* presentation, const PrDomElement* element, CssPseudo pseudo,
    PrStringView name, PrTextBuffer* out);

// Adds the work counts of `add` to `sum`.
void cssPresentationStatsAdd(PrCssPresentationStats* sum, const PrCssPresentationStats* add);

// Returns the work counts of the updates since the last call, summed, for a host that reports what each frame cost.
PrCssPresentationStats cssPresentationTakeFrameStats(PrCssPresentation* presentation);

// Returns true if the element's used color scheme is dark (css-color-adjust-1/#color-scheme-prop), as of the
// presentation's last update. An element that the presentation has not styled uses the page's scheme.
bool cssPresentationUsesDarkScheme(const PrCssPresentation* presentation, const PrDomElement* element);

} // namespace pr_impl

// C opaque types
struct PrCssPresentation : pr_impl::CssPresentation {};

PR_ASSUME_NONNULL_END
