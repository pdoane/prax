// Elements: nodes of the layout tree that a builder creates in immediate mode, each styled by a list of ops. The C++
// layer (pr/ui_element.h) wraps a builder in chained calls and adds no state of its own.
//
// A builder's setters apply to its open element: the element that it created last, or opened again, until it creates
// the next one or the build returns. The element's style is complete when it closes, before its children are created,
// so its children inherit its text properties, as CSS's do. An element opened again costs the search for its record
// once more, and text properties that it sets then do not reach the children that it already has.
//
// Each setter is an inline function that makes one op and appends it (prUiBuilderOp), so a call from C costs what a
// chained call from C++ costs. A list of ops is a style kept as data, which prUiBuilderOps appends at once.
//
// The builder finds an element's record through the context's record cache (pr/ui.h, Records), so an element whose
// style is the same as at its place in the last frame costs one comparison of its ops' bytes.
//
// A builder is used from its context's thread, during builds.

#pragma once

#include "pr/app.h"
#include "pr/base.h"
#include "pr/color.h"
#include "pr/draw_list.h"
#include "pr/font_set.h"
#include "pr/geom.h"
#include "pr/layout_animation.h"
#include "pr/layout_frame.h"
#include "pr/layout_style.h"
#include "pr/layout_value.h"
#include "pr/locale.h"
#include "pr/mem.h"
#include "pr/path.h"
#include "pr/path_data.h"
#include "pr/text.h"
#include "pr/text_itemize.h"
#include "pr/texture.h"
#include "pr/texture_cache.h"
#include "pr/ui.h"
#include "pr/ui_text_edit.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Resources

// What builders draw with, which outlives them and the contexts that they build on: a font set, the families that text
// is set in, the fonts made of them at each size, weight and slant that an element's style asks for, and a cache of
// parsed paths. A builder made again for a new context, as a window's is when its device is lost, draws with the fonts
// and paths of the last one, whose glyphs and rasters are cached already. Resources are used from one thread.
//
// The cache keeps a path while a layout tree's content holds it. As each round that builds a path element ends, the
// resources collect the cache (prPathCacheCollect), which frees the paths that no content holds any longer, so path
// data that changes in every frame does not grow it.
typedef struct PrUiResources PrUiResources;

// What resources draw with: a font set, which outlives the resources, or none for the tree's default font; a cache of
// paths that the caller keeps, or none for the resources' own; and the families that text is set in by default, in a
// serif style and in a monospaced style. The resources collect a cache that the caller keeps as they do their own, so
// its other users clone the paths that they keep.
typedef struct PrUiResourcesDesc {
    PrFontSet* PR_NULLABLE fonts;
    PrPathCache* PR_NULLABLE paths;
    PrFontFamily sans;
    PrFontFamily serif;
    PrFontFamily mono;
} PrUiResourcesDesc;

// Resources over `fonts`, with a cache of their own, in the system-ui, serif and monospace families.
PrUiResourcesDesc prUiResourcesDescDefault(PrFontSet* PR_NULLABLE fonts);

// Creates resources, or frees them.
PrUiResources* prUiResourcesCreate(const PrUiResourcesDesc* desc);
void prUiResourcesDestroy(PrUiResources* PR_NULLABLE resources);

// The path that `data`, SVG path data, describes, parsed on its first use and kept (prPathCacheFind), so that the same
// data gives the same path in every round while content holds it. The path stays valid until the resources next collect
// their cache; a caller that keeps it longer keeps a clone.
const PrPath* prUiResourcesPath(PrUiResources* resources, PrStringView data);

// The families that text is set in by default, in a serif style and in a monospaced style. Their names stay valid until
// the resources are destroyed.
PrFontFamily prUiResourcesSans(const PrUiResources* resources);
PrFontFamily prUiResourcesSerif(const PrUiResources* resources);
PrFontFamily prUiResourcesMono(const PrUiResources* resources);

// ---------------------------------------------------------------------------------------------------------------------
// Builders

// Creates elements on one context, and the fonts of their text.
typedef struct PrUiBuilder PrUiBuilder;

// The context that a builder creates elements on, what it draws with, and the text of an element where nothing above it
// sets text: its size, weight and color, in the resources' default family. The resources outlive the builder. With
// none, text is set in the tree's default font.
typedef struct PrUiBuilderDesc {
    PrUi* ui;
    PrUiResources* PR_NULLABLE resources;
    float textSize;
    float fontWeight;
    PrColor textColor;
} PrUiBuilderDesc;

// A builder on `ui`, with no resources, at 16 px and weight 400, in black.
PrUiBuilderDesc prUiBuilderDescDefault(PrUi* ui);

// Creates a builder, or frees one. A builder is created and destroyed between rounds, and outlives no context that it
// creates elements on. A context keeps the subtrees of a builder's memos while the builder lives.
PrUiBuilder* prUiBuilderCreate(const PrUiBuilderDesc* desc);
void prUiBuilderDestroy(PrUiBuilder* PR_NULLABLE builder);

// The context that the builder creates elements on, its tree, and what it draws with.
PrUi* prUiBuilderUi(const PrUiBuilder* builder);
PrLayoutTree* prUiBuilderTree(const PrUiBuilder* builder);
PrUiResources* PR_NULLABLE prUiBuilderResources(const PrUiBuilder* builder);

// ---------------------------------------------------------------------------------------------------------------------
// Elements
//
// Each creates an element under `parent`, keyed by `key` among the parent's children if it is not zero, opens it, and
// returns its node.

// A block element, which its style may make a flex or grid container, and an inline element.
PrLayoutNode prUiBuilderDiv(PrUiBuilder* builder, PrLayoutNode parent, PrUiKey key);
PrLayoutNode prUiBuilderSpan(PrUiBuilder* builder, PrLayoutNode parent, PrUiKey key);

// The root of a window's tree, which the round creates first: a block element that fills the viewport and pads its
// content to the window's safe area (prUiSafeArea), clipping what overflows. It lies on `background`, which reaches
// under the system's bars, unless the window's backdrop is other than Opaque, which then shows (prUiBackdrop).
PrLayoutNode prUiBuilderWindow(PrUiBuilder* builder, PrColor background);

// A block element keyed by `key` across the whole tree, which keeps its identity and its descendants' as it moves to
// another parent (prUiMovableElement).
PrLayoutNode prUiBuilderMovable(PrUiBuilder* builder, PrLayoutNode parent, PrUiKey key);

// A replaced element, a block box whose content the caller sets (prLayoutTreeFrameSetContent). It clips what it draws
// at its content box unless its style sets another overflow or clip edge (prUiOpOverflowX, prUiOpOverflowClipMargin).
PrLayoutNode prUiBuilderReplaced(PrUiBuilder* builder, PrLayoutNode parent, PrUiKey key);

// One part of a path element: path data in the syntax of an SVG path's `d` attribute, and its stroke width in the view
// box's units, or zero to fill it.
typedef struct PrUiPathPart {
    PrStringView data;
    float strokeWidth;
} PrUiPathPart;

// The parts that a path element draws in order, in one color, in the space of the view box: `color`, or the element's
// text color if `currentColor` is set, so that an icon takes the color of the text around it. The joins and caps apply
// to the parts that stroke, and the fill rule to the parts that fill (PrLayoutPath).
typedef struct PrUiPath {
    const PrUiPathPart* parts;
    uint32_t partCount;
    PrVec2 viewBox;
    PrColor color;
    bool currentColor;
    PrPathJoin join;
    PrPathCap cap;
    PrPathFillRule rule;
} PrUiPath;

// A replaced element that draws `path`. Its natural size is the view box in px, and its style sizes it as it sizes any
// element. The builder must have resources, which parse each part's data once.
PrLayoutNode prUiBuilderPath(PrUiBuilder* builder, PrLayoutNode parent, PrUiPath path, PrUiKey key);

// An image that an element draws (PrLayoutContent): how the picture is sampled when it is scaled, the brightest color
// that it paints as a multiple of SDR white or zero for no limit, how soon its texture is needed, whether it shows as
// its orientation says instead of as its texels are stored, whether an image that changes over time shows its first
// picture and does not play, and the timeline that such an image plays on, or a zero id for the texture cache's own. An
// element that shows fewer texels than the picture has draws a preview of it, as it does while the picture loads.
typedef struct PrUiImage {
    const PrTextureSource* source;
    PrLayoutImageRendering rendering;
    float limit;
    PrTextureCachePriority priority;
    bool upright;
    bool still;
    PrTextureTimeline timeline;
} PrUiImage;

// The image `source`, shown upright and playing, at normal priority, with no limit.
PrUiImage prUiImageDefault(const PrTextureSource* source);

// A replaced element that draws `image`. Its natural size is the displayed image's in px, and its style sizes and fits
// it as it does any element. The element retains the image while it shows it.
PrLayoutNode prUiBuilderImage(PrUiBuilder* builder, PrLayoutNode parent, PrUiImage image, PrUiKey key);

// What a drawing element draws. `record` records it into `list`, in px from the top left of the element's content box,
// as a canvas draws. `revision` is the identity of what it draws, which the caller changes whenever the drawing would
// draw something else, or 0 for a drawing that records in every round.
typedef struct PrUiDrawing {
    uint64_t revision;
    void (*record)(void* PR_NULLABLE context, PrDrawList* list);
    void* PR_NULLABLE context;
} PrUiDrawing;

// A replaced element that draws `drawing`. It has no natural size. The element records the drawing only if it does not
// hold it at its revision already, and keeps what it holds otherwise, so a drawing that holds still costs neither a
// recording nor a paint. `record` runs within the call.
PrLayoutNode prUiBuilderDrawing(PrUiBuilder* builder, PrLayoutNode parent, PrUiDrawing drawing, PrUiKey key);

// The rows of a list that a scroll container shows: `count` rows from `first`, which the caller creates in order under
// `content`.
typedef struct PrUiRows {
    PrLayoutNode content;
    uint32_t first;
    uint32_t count;
} PrUiRows;

// Creates a list of `count` rows of `rowHeight` px each in `scroll`, a scroll container that the caller styled, and
// returns the rows that its scrollport shows, with `overscan` rows on either side. The content stands for every row:
// the rows outside those it holds take its padding, so the container scrolls over all of them. A row's key is its index
// or the caller's item, so that scrolling keeps its node. Before the container's first layout the rows are a guess, and
// the round requests the frame that corrects them. The rows depend on the scroll offset and the scrollport's height, so
// a memo around them builds again when either changes.
PrUiRows prUiBuilderVisibleRows(PrUiBuilder* builder, PrLayoutNode scroll, uint32_t count, float rowHeight, uint32_t overscan);

// A popup of a round: the element that it floats from, its key among the context's portals, the node that it floats
// against, as the round's layout places the node, or none to float against `placement`'s anchor rect, where it floats,
// in px of the viewport of `from`, its portal's input (prUiPortal), and whether focus stays where it is as it opens, as
// a combo box's list leaves it in the field that the keys type into.
typedef struct PrUiBuilderPopupDesc {
    PrLayoutNode from;
    PrUiKey key;
    PrLayoutNode anchor;
    PrAppPopupPlacement placement;
    PrUiFlags flags;
    bool keepFocus;
} PrUiBuilderPopupDesc;

// Creates the round's popup, a menu or a popover, and returns the element that holds its content, as large as its
// content. The content takes focus when the popup opens unless the popup keeps it, and a press inside it keeps focus
// there. A popup lasts while every round creates it. The caller keeps whether it is open, and closes it when a round
// dismisses it (prUiDismissed).
PrLayoutNode prUiBuilderPopup(PrUiBuilder* builder, PrUiBuilderPopupDesc desc);

// A modal dialog of a round: the element whose viewport it shows in, its key among the context's portals, the color of
// the scrim that takes the pointer from what is beneath it, where it goes on the viewport, and its portal's input.
typedef struct PrUiBuilderDialogDesc {
    PrLayoutNode from;
    PrUiKey key;
    PrColor scrim;
    PrUiDialogPlacement placement;
    PrUiFlags flags;
} PrUiBuilderDialogDesc;

// Creates the round's modal dialog, as prUiBuilderPopup creates a popup, and returns the element that holds its
// content. The dialog takes the input of its viewport while it shows, and its content takes focus when it opens.
// Escape, the system's back key and a press on the scrim dismiss it (prUiDismissed, with no `from`).
PrLayoutNode prUiBuilderDialog(PrUiBuilder* builder, PrUiBuilderDialogDesc desc);

// Creates the round's tooltip, keyed by `key` among the context's portals, and returns the element that holds its
// content. It floats against `anchor`, as the round's layout places it, where `placement` says, its anchor rect aside,
// or with none below it, centered on it, flipping above it or sliding along it where the display ends. The pointer
// passes through it, and it never takes focus. A tooltip lasts while every round creates it, as a build does while
// prUiIsHoveredFor holds for its anchor.
PrLayoutNode prUiBuilderTooltip(PrUiBuilder* builder, PrLayoutNode anchor, PrUiKey key,
    const PrAppPopupPlacement* PR_NULLABLE placement);

// Opens `node` again, an element that the builder created in this round, so that the setters apply to it, as a widget's
// caller restyles the root that the widget returned.
void prUiBuilderOpen(PrUiBuilder* builder, PrLayoutNode node);

// The open element, or kPrLayoutNodeNone.
PrLayoutNode prUiBuilderOpenElement(const PrUiBuilder* builder);

// Returns the direction of `node`'s content, an element that the builder created in this round: its own, or the one it
// inherits. If `node` is open, the call closes it, as creating the next element would. A widget reads which way its
// arrow keys go this way, so that the key toward the inline end moves forward in either direction.
PrTextDirection prUiBuilderNodeDirection(PrUiBuilder* builder, PrLayoutNode node);

// Appends `text` to the content of `node`, after what it already holds, its children included.
void prUiBuilderText(PrUiBuilder* builder, PrLayoutNode node, PrStringView text);

// ---------------------------------------------------------------------------------------------------------------------
// Ops
//
// A style is a list of ops, each of which sets one property. The ops are grouped by the part of the box model that they
// style, and their constructors are named for the CSS properties that they write. A list of ops is a style kept as
// data; each setter appends one op to the open element's style.
//
// A later op of a code overrides an earlier one, and an op that names sides or corners overrides only those. The
// exceptions are gradient and mask stops, box shadows and text shadows, which accumulate. Values that CSS writes as one
// list, such as a transform's steps or a filter's functions, are each an op of their own, which compose in a fixed
// order whatever order the ops come in, so that a later op changes one step without restating the others.

// The property that an op sets.
enum {
    // Layout
    PrUiOpCode_Display,
    PrUiOpCode_Position,
    PrUiOpCode_Float,
    PrUiOpCode_Clear,
    PrUiOpCode_ColumnCount,
    PrUiOpCode_ColumnWidth,
    PrUiOpCode_ColumnFill,
    PrUiOpCode_ColumnSpan,
    PrUiOpCode_ColumnRuleWidth,
    PrUiOpCode_ColumnRuleColor,
    PrUiOpCode_ColumnRuleStyle,
    PrUiOpCode_BreakBefore,
    PrUiOpCode_BreakAfter,
    PrUiOpCode_BreakInside,
    PrUiOpCode_BoxDecorationBreak,
    PrUiOpCode_BoxSizing,
    PrUiOpCode_AspectRatio,
    PrUiOpCode_Contain,
    PrUiOpCode_ContainerType,
    PrUiOpCode_ContainIntrinsicSize,
    PrUiOpCode_Isolate,
    PrUiOpCode_ObjectFit,
    PrUiOpCode_ObjectPosition,
    PrUiOpCode_OverflowX,
    PrUiOpCode_OverflowY,
    PrUiOpCode_OverscrollX,
    PrUiOpCode_OverscrollY,
    PrUiOpCode_OverflowClipMargin,
    PrUiOpCode_ClipPath,
    PrUiOpCode_Inset,
    PrUiOpCode_Visibility,
    PrUiOpCode_ZIndex,

    // Flexbox and grid
    PrUiOpCode_FlexBasis,
    PrUiOpCode_FlexDirection,
    PrUiOpCode_FlexWrap,
    PrUiOpCode_FlexGrow,
    PrUiOpCode_FlexShrink,
    PrUiOpCode_Order,
    PrUiOpCode_GridColumns,
    PrUiOpCode_GridColumnTracks,
    PrUiOpCode_GridColumnStart,
    PrUiOpCode_GridColumnEnd,
    PrUiOpCode_GridRows,
    PrUiOpCode_GridRowTracks,
    PrUiOpCode_GridRowStart,
    PrUiOpCode_GridRowEnd,
    PrUiOpCode_GridAreas,
    PrUiOpCode_GridAutoFlow,
    PrUiOpCode_GridAutoColumns,
    PrUiOpCode_GridAutoColumnTracks,
    PrUiOpCode_GridAutoRows,
    PrUiOpCode_GridAutoRowTracks,
    PrUiOpCode_ColumnGap,
    PrUiOpCode_RowGap,
    PrUiOpCode_JustifyContent,
    PrUiOpCode_JustifyItems,
    PrUiOpCode_JustifySelf,
    PrUiOpCode_AlignContent,
    PrUiOpCode_AlignItems,
    PrUiOpCode_AlignSelf,

    // Spacing
    PrUiOpCode_Padding,
    PrUiOpCode_Margin,
    PrUiOpCode_SpaceX,
    PrUiOpCode_SpaceY,

    // Sizing
    PrUiOpCode_Width,
    PrUiOpCode_MinWidth,
    PrUiOpCode_MaxWidth,
    PrUiOpCode_Height,
    PrUiOpCode_MinHeight,
    PrUiOpCode_MaxHeight,
    PrUiOpCode_IntrinsicCharacters,

    // Typography
    PrUiOpCode_FontFamily,
    PrUiOpCode_FontSize,
    PrUiOpCode_FontWeight,
    PrUiOpCode_FontStretch,
    PrUiOpCode_FontItalic,
    PrUiOpCode_FontVariation,
    PrUiOpCode_Language,
    PrUiOpCode_FontFeature,
    PrUiOpCode_FontVariantCaps,
    PrUiOpCode_FontVariantPosition,
    PrUiOpCode_FontKerning,
    PrUiOpCode_FontSynthesis,
    PrUiOpCode_NumericOrdinal,
    PrUiOpCode_NumericSlashedZero,
    PrUiOpCode_NumericFigure,
    PrUiOpCode_NumericSpacing,
    PrUiOpCode_NumericFraction,
    PrUiOpCode_LetterSpacing,
    PrUiOpCode_WordSpacing,
    PrUiOpCode_LineClamp,
    PrUiOpCode_LineHeight,
    PrUiOpCode_TextAlign,
    PrUiOpCode_TextAlignLast,
    PrUiOpCode_TextJustify,
    PrUiOpCode_TextColor,
    PrUiOpCode_TextDecorationLine,
    PrUiOpCode_TextDecorationColor,
    PrUiOpCode_TextDecorationStyle,
    PrUiOpCode_TextDecorationThickness,
    PrUiOpCode_TextUnderlineOffset,
    PrUiOpCode_TextDecorationInset,
    PrUiOpCode_TextTransform,
    PrUiOpCode_TextOverflow,
    PrUiOpCode_TextWrapMode,
    PrUiOpCode_TextWrapStyle,
    PrUiOpCode_TextIndent,
    PrUiOpCode_AlignmentBaseline,
    PrUiOpCode_BaselineShift,
    PrUiOpCode_BaselineSource,
    PrUiOpCode_DominantBaseline,
    PrUiOpCode_WhiteSpaceCollapse,
    PrUiOpCode_WordBreak,
    PrUiOpCode_OverflowWrap,
    PrUiOpCode_Hyphens,
    PrUiOpCode_Orphans,
    PrUiOpCode_Widows,
    PrUiOpCode_Direction,
    PrUiOpCode_UnicodeBidi,
    PrUiOpCode_WritingMode,
    PrUiOpCode_TextOrientation,

    // Backgrounds
    PrUiOpCode_BackgroundColor,
    PrUiOpCode_BackgroundLayer,
    PrUiOpCode_BackgroundImage,
    PrUiOpCode_BackgroundGradient,
    PrUiOpCode_BackgroundAttachment,
    PrUiOpCode_BackgroundClip,
    PrUiOpCode_BackgroundOrigin,
    PrUiOpCode_BackgroundPosition,
    PrUiOpCode_BackgroundRepeat,
    PrUiOpCode_BackgroundSize,
    PrUiOpCode_BackgroundBlend,

    // Gradients
    PrUiOpCode_GradientStop,
    PrUiOpCode_GradientHint,
    PrUiOpCode_GradientInterpolation,
    PrUiOpCode_GradientShape,
    PrUiOpCode_GradientRadii,
    PrUiOpCode_GradientCenter,

    // Borders
    PrUiOpCode_BorderRadius,
    PrUiOpCode_CornerShape,
    PrUiOpCode_BorderWidth,
    PrUiOpCode_BorderColor,
    PrUiOpCode_BorderStyle,
    PrUiOpCode_DivideX,
    PrUiOpCode_DivideY,
    PrUiOpCode_DivideColor,
    PrUiOpCode_DivideStyle,
    PrUiOpCode_OutlineWidth,
    PrUiOpCode_OutlineColor,
    PrUiOpCode_OutlineStyle,

    // Effects
    PrUiOpCode_ShadowOffset,
    PrUiOpCode_ShadowBlur,
    PrUiOpCode_ShadowColor,
    PrUiOpCode_TextShadowOffset,
    PrUiOpCode_TextShadowBlur,
    PrUiOpCode_TextShadowColor,
    PrUiOpCode_Opacity,
    PrUiOpCode_MixBlend,
    PrUiOpCode_MaskLayer,
    PrUiOpCode_MaskImage,
    PrUiOpCode_MaskGradient,
    PrUiOpCode_MaskMode,
    PrUiOpCode_MaskComposite,
    PrUiOpCode_MaskClip,
    PrUiOpCode_MaskOrigin,
    PrUiOpCode_MaskPosition,
    PrUiOpCode_MaskRepeat,
    PrUiOpCode_MaskSize,

    // Filters
    PrUiOpCode_Blur,
    PrUiOpCode_Brightness,
    PrUiOpCode_Contrast,
    PrUiOpCode_DropShadowOffset,
    PrUiOpCode_DropShadowBlur,
    PrUiOpCode_DropShadowColor,
    PrUiOpCode_Grayscale,
    PrUiOpCode_HueRotate,
    PrUiOpCode_Invert,
    PrUiOpCode_Saturate,
    PrUiOpCode_Sepia,
    PrUiOpCode_BackdropBlur,
    PrUiOpCode_BackdropBrightness,
    PrUiOpCode_BackdropContrast,
    PrUiOpCode_BackdropGrayscale,
    PrUiOpCode_BackdropHueRotate,
    PrUiOpCode_BackdropInvert,
    PrUiOpCode_BackdropOpacity,
    PrUiOpCode_BackdropSaturate,
    PrUiOpCode_BackdropSepia,

    // Tables
    PrUiOpCode_BorderCollapse,
    PrUiOpCode_BorderSpacing,
    PrUiOpCode_TableLayout,
    PrUiOpCode_CaptionSide,
    PrUiOpCode_TableSpan,
    PrUiOpCode_EmptyCells,

    // Transitions
    PrUiOpCode_TransitionProperty,
    PrUiOpCode_TransitionDuration,
    PrUiOpCode_TransitionEase,
    PrUiOpCode_TransitionDelay,

    // Transforms
    PrUiOpCode_BackfaceHidden,
    PrUiOpCode_Perspective,
    PrUiOpCode_PerspectiveOrigin,
    PrUiOpCode_Rotate,
    PrUiOpCode_RotateX,
    PrUiOpCode_RotateY,
    PrUiOpCode_RotateZ,
    PrUiOpCode_ScaleX,
    PrUiOpCode_ScaleY,
    PrUiOpCode_ScaleZ,
    PrUiOpCode_SkewX,
    PrUiOpCode_SkewY,
    PrUiOpCode_TransformOrigin,
    PrUiOpCode_TransformBox,
    PrUiOpCode_TransformStyle,
    PrUiOpCode_TranslateX,
    PrUiOpCode_TranslateY,
    PrUiOpCode_TranslateZ,

    // Interactivity
    PrUiOpCode_PointerEvents,
    PrUiOpCode_ScrollMargin,
    PrUiOpCode_ScrollPadding,
    PrUiOpCode_ScrollSnapType,
    PrUiOpCode_ScrollSnapAlign,
    PrUiOpCode_ScrollSnapStop,
    PrUiOpCode_OverflowAnchor,
    PrUiOpCode_ScrollbarWidth,
    PrUiOpCode_ScrollbarGutter,
    PrUiOpCode_ScrollbarThumbColor,
    PrUiOpCode_ScrollbarTrackColor,
    PrUiOpCode_WillChange,
    PrUiOpCode_UserSelect,
    PrUiOpCode_Cursor,
    PrUiOpCode_CaretColor,
    PrUiOpCode_SelectionColor,

    PrUiOpCode_Count,
};
typedef uint8_t PrUiOpCode;

// Where an op of an element's style applies: to the element wherever it is, or only where it is first, not first, last,
// not last, odd or even among the elements that the builder created under its parent, as CSS's :first-child,
// :last-child and :nth-child(odd) select; the first is odd. With Children, the op applies to each child of the element
// instead, where the child is, after the child's own ops, which it overrides (prUiOpWhere).
//
// Which child is the last is known only at the build's end, so a child takes its place as the last if it was the last
// when the builder last created its parent's children. If another child is the last now, the build's end styles the two
// again where they are, with no transition. A memo's root that a round keeps is styled again where it is now. If either
// changes what the element's descendants inherit, its build runs again in another round of the frame
// (prUiRequestRound), so that they inherit from its place.
enum {
    PrUiWhere_Always,
    PrUiWhere_First,
    PrUiWhere_NotFirst,
    PrUiWhere_Last,
    PrUiWhere_NotLast,
    PrUiWhere_Odd,
    PrUiWhere_Even,
    PrUiWhere_Children = 0x80,      // a flag
};
typedef uint8_t PrUiWhere;

// One property of an element's style: its code, where it applies, a modifier such as the sides that it sets, and its
// value in up to 8 bytes. Code that builds elements reads none of the fields: the constructors below make ops, and ops
// compare as bytes.
PR_NO_PADDING_BEGIN
typedef struct PrUiOp {
    PrUiOpCode code;
    PrUiWhere where;
    uint16_t aux;
    uint32_t a;
    uint32_t b;
} PrUiOp;
PR_NO_PADDING_END

// Appends `op`, or `count` ops, to the open element's style.
void prUiBuilderOp(PrUiBuilder* builder, PrUiOp op);
void prUiBuilderOps(PrUiBuilder* builder, const PrUiOp* ops, uint32_t count);

// Appends `op` to the style of `node`, an element that the builder created in this round, opening it again if another
// element is open (prUiBuilderOpen).
void prUiBuilderStyle(PrUiBuilder* builder, PrLayoutNode node, PrUiOp op);

// Return an op of `code` that holds a word, two words, a number, two numbers, two lengths, a color, or a pointer, with
// the modifier `aux`.
static inline PrUiOp prUiOpFromWords(PrUiOpCode code, uint32_t a, uint32_t b, uint16_t aux) {
    PrUiOp op = {.code = code, .aux = aux, .a = a, .b = b};
    return op;
}
// Returns `op` where `where` says that it applies.
static inline PrUiOp prUiOpWhere(PrUiOp op, PrUiWhere where) {
    op.where = where;
    return op;
}
static inline PrUiOp prUiOpFromValue(PrUiOpCode code, uint32_t value, uint16_t aux) {
    return prUiOpFromWords(code, value, 0, aux);
}
static inline PrUiOp prUiOpFromFloat(PrUiOpCode code, float value, uint16_t aux) {
    uint32_t a = 0;
    prMemCopy(&a, &value, sizeof a);
    return prUiOpFromWords(code, a, 0, aux);
}
static inline PrUiOp prUiOpFromFloats(PrUiOpCode code, float first, float second, uint16_t aux) {
    uint32_t a = 0;
    uint32_t b = 0;
    prMemCopy(&a, &first, sizeof a);
    prMemCopy(&b, &second, sizeof b);
    return prUiOpFromWords(code, a, b, aux);
}
static inline PrUiOp prUiOpFromLengths(PrUiOpCode code, PrLayoutLength first, PrLayoutLength second, uint16_t aux) {
    return prUiOpFromWords(code, first.bits, second.bits, aux);
}
static inline PrUiOp prUiOpFromColor(PrUiOpCode code, PrColor color, uint16_t aux) {
    PrColor16 narrow = prColor16FromColor(color);
    uint32_t words[2] = {0, 0};
    prMemCopy(words, &narrow, sizeof words);
    return prUiOpFromWords(code, words[0], words[1], aux);
}
static inline PrUiOp prUiOpFromPointer(PrUiOpCode code, const void* PR_NULLABLE pointer, uint16_t aux) {
    uint64_t bits = (uint64_t)(uintptr_t)pointer;
    return prUiOpFromWords(code, (uint32_t)bits, (uint32_t)(bits >> 32), aux);
}

// The sides of a box that an op sets: physical sides, as bits of PrRectSide, and the start and end of the inline axis,
// which are the left and right in left-to-right text and the right and left in right-to-left text, by the element's
// direction.
enum {
    PrUiSideFlag_Top = 1u << PrRectSide_Top,
    PrUiSideFlag_Right = 1u << PrRectSide_Right,
    PrUiSideFlag_Bottom = 1u << PrRectSide_Bottom,
    PrUiSideFlag_Left = 1u << PrRectSide_Left,
    PrUiSideFlag_Start = 1u << 4,
    PrUiSideFlag_End = 1u << 5,
    PrUiSideFlag_X = PrUiSideFlag_Left | PrUiSideFlag_Right,
    PrUiSideFlag_Y = PrUiSideFlag_Top | PrUiSideFlag_Bottom,
    PrUiSideFlag_All = PrUiSideFlag_X | PrUiSideFlag_Y,
};
typedef uint16_t PrUiSideFlags;

// The corners of a box that an op sets: physical corners, as bits of PrRectCorner, and the corners named for the block
// and inline axes, start or end of the block axis first, by the element's direction, as CSS's border-start-end-radius
// names its corner.
enum {
    PrUiCornerFlag_TopLeft = 1u << PrRectCorner_TopLeft,
    PrUiCornerFlag_TopRight = 1u << PrRectCorner_TopRight,
    PrUiCornerFlag_BottomRight = 1u << PrRectCorner_BottomRight,
    PrUiCornerFlag_BottomLeft = 1u << PrRectCorner_BottomLeft,
    PrUiCornerFlag_StartStart = 1u << 4,
    PrUiCornerFlag_StartEnd = 1u << 5,
    PrUiCornerFlag_EndEnd = 1u << 6,
    PrUiCornerFlag_EndStart = 1u << 7,
    PrUiCornerFlag_Top = PrUiCornerFlag_TopLeft | PrUiCornerFlag_TopRight,
    PrUiCornerFlag_Bottom = PrUiCornerFlag_BottomLeft | PrUiCornerFlag_BottomRight,
    PrUiCornerFlag_Left = PrUiCornerFlag_TopLeft | PrUiCornerFlag_BottomLeft,
    PrUiCornerFlag_Right = PrUiCornerFlag_TopRight | PrUiCornerFlag_BottomRight,
    PrUiCornerFlag_Start = PrUiCornerFlag_StartStart | PrUiCornerFlag_EndStart,
    PrUiCornerFlag_End = PrUiCornerFlag_StartEnd | PrUiCornerFlag_EndEnd,
    PrUiCornerFlag_All = PrUiCornerFlag_Top | PrUiCornerFlag_Bottom,
};
typedef uint16_t PrUiCornerFlags;

// ---------------------------------------------------------------------------------------------------------------------
// Layout

// The box that the element makes, how it is positioned, whether it floats and on which side it clears floats. The
// display may be kPrUiDisplayContents, which makes no box of the element's own: its children are laid out as its
// parent's children are, and its style reaches them only by what they inherit (css-display-3/#valdef-display-contents).
enum { kPrUiDisplayContents = 0xff };
static inline PrUiOp prUiOpDisplay(PrLayoutDisplay display) {
    return prUiOpFromValue(PrUiOpCode_Display, display, 0);
}

// Makes the element a flex or grid container, PrLayoutDisplay_Flex or PrLayoutDisplay_Grid, as the inside of its
// display, while the outside stays as the display before it said (css-display-3/#the-display-properties): an
// inline-level element becomes an inline-level container, and an element that makes no box still makes none.
static inline PrUiOp prUiOpDisplayInside(PrLayoutDisplay inside) {
    return prUiOpFromValue(PrUiOpCode_Display, inside, 1);
}
static inline PrUiOp prUiOpPosition(PrLayoutPosition position) {
    return prUiOpFromValue(PrUiOpCode_Position, position, 0);
}
static inline PrUiOp prUiOpFloat(PrLayoutFloat side) {
    return prUiOpFromValue(PrUiOpCode_Float, side, 0);
}
static inline PrUiOp prUiOpClear(PrLayoutClear side) {
    return prUiOpFromValue(PrUiOpCode_Clear, side, 0);
}

// The columns that a block's content flows through: how many, or 0 for as many as fit, and how wide each is at least,
// or auto.
static inline PrUiOp prUiOpColumnCount(uint32_t count) {
    return prUiOpFromValue(PrUiOpCode_ColumnCount, count, 0);
}
static inline PrUiOp prUiOpColumnWidth(PrLayoutLength width) {
    return prUiOpFromValue(PrUiOpCode_ColumnWidth, width.bits, 0);
}

// How the content fills the columns, balanced or in turn, and whether the element spans every column of the block
// around it, which breaks the columns before and after it.
static inline PrUiOp prUiOpColumnFill(PrLayoutColumnFill fill) {
    return prUiOpFromValue(PrUiOpCode_ColumnFill, fill, 0);
}
static inline PrUiOp prUiOpColumnSpan(PrLayoutColumnSpan span) {
    return prUiOpFromValue(PrUiOpCode_ColumnSpan, span, 0);
}

// A rule between the columns, `width` px wide and solid unless its style says otherwise, in its color, or in the
// current text color without one.
static inline PrUiOp prUiOpColumnRuleWidth(float width) {
    return prUiOpFromFloat(PrUiOpCode_ColumnRuleWidth, width, 0);
}
static inline PrUiOp prUiOpColumnRuleColor(PrColor color) {
    return prUiOpFromColor(PrUiOpCode_ColumnRuleColor, color, 0);
}
static inline PrUiOp prUiOpColumnRuleStyle(PrDrawBorderStyle style) {
    return prUiOpFromValue(PrUiOpCode_ColumnRuleStyle, style, 0);
}

// Where the content may break into the next column or page, before, after and inside the element, and whether a box
// that breaks draws its decoration on each fragment whole or sliced.
static inline PrUiOp prUiOpBreakBefore(PrLayoutBreak value) {
    return prUiOpFromValue(PrUiOpCode_BreakBefore, value, 0);
}
static inline PrUiOp prUiOpBreakAfter(PrLayoutBreak value) {
    return prUiOpFromValue(PrUiOpCode_BreakAfter, value, 0);
}
static inline PrUiOp prUiOpBreakInside(PrLayoutBreakInside value) {
    return prUiOpFromValue(PrUiOpCode_BreakInside, value, 0);
}
static inline PrUiOp prUiOpBoxDecorationBreak(PrLayoutBoxDecorationBreak value) {
    return prUiOpFromValue(PrUiOpCode_BoxDecorationBreak, value, 0);
}

// Whether sizes include the padding and border, which they do for every element unless it sizes its content box; and
// the ratio of width to height, or 0 for none.
static inline PrUiOp prUiOpBoxSizing(PrLayoutBoxSizing sizing) {
    return prUiOpFromValue(PrUiOpCode_BoxSizing, sizing, 0);
}
static inline PrUiOp prUiOpAspectRatio(float ratio) {
    return prUiOpFromFloat(PrUiOpCode_AspectRatio, ratio, 0);
}

// What of the element is independent of the rest of the tree (css-contain-2): its size along each axis, which its
// content then does not set; its layout, which makes it a formatting context, a stacking context and the containing
// block of every box out of flow in it; and its paint, which clips its content to its overflow clip edge.
enum {
    PrUiContainFlag_InlineSize = 1u << 0,
    PrUiContainFlag_BlockSize = 1u << 1,
    PrUiContainFlag_Layout = 1u << 2,
    PrUiContainFlag_Paint = 1u << 3,
    PrUiContainFlag_Size = PrUiContainFlag_InlineSize | PrUiContainFlag_BlockSize,
    PrUiContainFlag_Content = PrUiContainFlag_Layout | PrUiContainFlag_Paint,
    PrUiContainFlag_Strict = PrUiContainFlag_Size | PrUiContainFlag_Content,
};
typedef uint8_t PrUiContainFlags;
static inline PrUiOp prUiOpContain(PrUiContainFlags flags) {
    return prUiOpFromValue(PrUiOpCode_Contain, flags, 0);
}

// Whether the element is a container that queries of its size read, along its inline axis or both, with the size
// containment that this takes (css-conditional-5/#container-type).
static inline PrUiOp prUiOpContainerType(PrLayoutContainerType type) {
    return prUiOpFromValue(PrUiOpCode_ContainerType, type, 0);
}

// The size that an element with size containment takes in place of its content's along each axis, px or none
// (css-sizing-4/#intrinsic-size-override).
static inline PrUiOp prUiOpContainIntrinsicSize(PrLayoutLength width, PrLayoutLength height) {
    return prUiOpFromLengths(PrUiOpCode_ContainIntrinsicSize, width, height, 0);
}

// Whether the element is a group that its descendants blend within, so that their blend modes do not reach what lies
// beneath it (compositing-1/#isolation).
static inline PrUiOp prUiOpIsolate(bool isolated) {
    return prUiOpFromValue(PrUiOpCode_Isolate, (uint32_t)isolated, 0);
}

// How the content of a replaced element fits its content box, and where the fitted content sits in the room that its
// fit leaves or crops, as CSS's object-fit and object-position do.
static inline PrUiOp prUiOpObjectFit(PrLayoutObjectFit fit) {
    return prUiOpFromValue(PrUiOpCode_ObjectFit, fit, 0);
}
static inline PrUiOp prUiOpObjectPosition(PrLayoutLength x, PrLayoutLength y) {
    return prUiOpFromLengths(PrUiOpCode_ObjectPosition, x, y, 0);
}

// Overflow along each axis, and what a scroll at its end does to the scroll containers around it. An element that
// scrolls along either axis takes the wheel (PrUiFlag_Scrollable).
static inline PrUiOp prUiOpOverflowX(PrLayoutOverflow overflow) {
    return prUiOpFromValue(PrUiOpCode_OverflowX, overflow, 0);
}
static inline PrUiOp prUiOpOverflowY(PrLayoutOverflow overflow) {
    return prUiOpFromValue(PrUiOpCode_OverflowY, overflow, 0);
}
static inline PrUiOp prUiOpOverscrollX(PrLayoutOverscroll overscroll) {
    return prUiOpFromValue(PrUiOpCode_OverscrollX, overscroll, 0);
}
static inline PrUiOp prUiOpOverscrollY(PrLayoutOverscroll overscroll) {
    return prUiOpFromValue(PrUiOpCode_OverscrollY, overscroll, 0);
}

// Where an element whose overflow clips cuts its content off on the sides of `sides`: `px` outside the edge of `box`
// (css-overflow-4/#overflow-clip-margin).
static inline PrUiOp prUiOpOverflowClipMargin(PrUiSideFlags sides, PrLayoutVisualBox box, float px) {
    uint32_t bits = 0;
    prMemCopy(&bits, &px, sizeof bits);
    return prUiOpFromWords(PrUiOpCode_OverflowClipMargin, box, bits, sides);
}

// What clips the element and what it holds (css-masking-1/#the-clip-path): nothing; a basic shape that the tree
// interned (prLayoutShapeIntern, or the setter below, which interns it), placed in `box`; or the edges of `box` with
// the element's corners.
static inline PrUiOp prUiOpClipPathNone(void) {
    return prUiOpFromWords(PrUiOpCode_ClipPath, 0, 0, PrLayoutClipKind_None);
}
static inline PrUiOp prUiOpClipPathShape(PrLayoutShapeIndex shape, PrLayoutGeometryBox box) {
    return prUiOpFromWords(PrUiOpCode_ClipPath, shape, box, PrLayoutClipKind_Shape);
}
static inline PrUiOp prUiOpClipPathBox(PrLayoutGeometryBox box) {
    return prUiOpFromWords(PrUiOpCode_ClipPath, 0, box, PrLayoutClipKind_Box);
}

// A positioned box's insets, on the sides of `sides`.
static inline PrUiOp prUiOpInset(PrUiSideFlags sides, PrLayoutLength length) {
    return prUiOpFromValue(PrUiOpCode_Inset, length.bits, sides);
}

// Whether the element draws: visible, hidden while it takes room, or, for a table's row or column, collapsed out of the
// table's layout. Its descendants inherit it.
enum {
    PrUiVisibility_Visible,
    PrUiVisibility_Hidden,
    PrUiVisibility_Collapse,
};
typedef uint8_t PrUiVisibility;
static inline PrUiOp prUiOpVisibility(PrUiVisibility visibility) {
    return prUiOpFromValue(PrUiOpCode_Visibility, visibility, 0);
}

// The element's stacking level, which makes it a stacking context.
static inline PrUiOp prUiOpZIndex(int32_t level) {
    return prUiOpFromValue(PrUiOpCode_ZIndex, (uint32_t)level, 0);
}

// Append the ops above to the open element's style.
static inline void prUiBuilderDisplay(PrUiBuilder* builder, PrLayoutDisplay display) {
    prUiBuilderOp(builder, prUiOpDisplay(display));
}
static inline void prUiBuilderDisplayInside(PrUiBuilder* builder, PrLayoutDisplay inside) {
    prUiBuilderOp(builder, prUiOpDisplayInside(inside));
}
static inline void prUiBuilderPosition(PrUiBuilder* builder, PrLayoutPosition position) {
    prUiBuilderOp(builder, prUiOpPosition(position));
}
static inline void prUiBuilderFloat(PrUiBuilder* builder, PrLayoutFloat side) {
    prUiBuilderOp(builder, prUiOpFloat(side));
}
static inline void prUiBuilderClear(PrUiBuilder* builder, PrLayoutClear side) {
    prUiBuilderOp(builder, prUiOpClear(side));
}
static inline void prUiBuilderColumnCount(PrUiBuilder* builder, uint32_t count) {
    prUiBuilderOp(builder, prUiOpColumnCount(count));
}
static inline void prUiBuilderColumnWidth(PrUiBuilder* builder, PrLayoutLength width) {
    prUiBuilderOp(builder, prUiOpColumnWidth(width));
}
static inline void prUiBuilderColumnFill(PrUiBuilder* builder, PrLayoutColumnFill fill) {
    prUiBuilderOp(builder, prUiOpColumnFill(fill));
}
static inline void prUiBuilderColumnSpan(PrUiBuilder* builder, PrLayoutColumnSpan span) {
    prUiBuilderOp(builder, prUiOpColumnSpan(span));
}
static inline void prUiBuilderColumnRuleWidth(PrUiBuilder* builder, float width) {
    prUiBuilderOp(builder, prUiOpColumnRuleWidth(width));
}
static inline void prUiBuilderColumnRuleColor(PrUiBuilder* builder, PrColor color) {
    prUiBuilderOp(builder, prUiOpColumnRuleColor(color));
}
static inline void prUiBuilderColumnRuleStyle(PrUiBuilder* builder, PrDrawBorderStyle style) {
    prUiBuilderOp(builder, prUiOpColumnRuleStyle(style));
}
static inline void prUiBuilderBreakBefore(PrUiBuilder* builder, PrLayoutBreak value) {
    prUiBuilderOp(builder, prUiOpBreakBefore(value));
}
static inline void prUiBuilderBreakAfter(PrUiBuilder* builder, PrLayoutBreak value) {
    prUiBuilderOp(builder, prUiOpBreakAfter(value));
}
static inline void prUiBuilderBreakInside(PrUiBuilder* builder, PrLayoutBreakInside value) {
    prUiBuilderOp(builder, prUiOpBreakInside(value));
}
static inline void prUiBuilderBoxDecorationBreak(PrUiBuilder* builder, PrLayoutBoxDecorationBreak value) {
    prUiBuilderOp(builder, prUiOpBoxDecorationBreak(value));
}
static inline void prUiBuilderBoxSizing(PrUiBuilder* builder, PrLayoutBoxSizing sizing) {
    prUiBuilderOp(builder, prUiOpBoxSizing(sizing));
}
static inline void prUiBuilderAspectRatio(PrUiBuilder* builder, float ratio) {
    prUiBuilderOp(builder, prUiOpAspectRatio(ratio));
}
static inline void prUiBuilderContain(PrUiBuilder* builder, PrUiContainFlags flags) {
    prUiBuilderOp(builder, prUiOpContain(flags));
}
static inline void prUiBuilderContainerType(PrUiBuilder* builder, PrLayoutContainerType type) {
    prUiBuilderOp(builder, prUiOpContainerType(type));
}
static inline void prUiBuilderContainIntrinsicSize(PrUiBuilder* builder, PrLayoutLength width, PrLayoutLength height) {
    prUiBuilderOp(builder, prUiOpContainIntrinsicSize(width, height));
}
static inline void prUiBuilderIsolate(PrUiBuilder* builder, bool isolated) {
    prUiBuilderOp(builder, prUiOpIsolate(isolated));
}
static inline void prUiBuilderObjectFit(PrUiBuilder* builder, PrLayoutObjectFit fit) {
    prUiBuilderOp(builder, prUiOpObjectFit(fit));
}
static inline void prUiBuilderObjectPosition(PrUiBuilder* builder, PrLayoutLength x, PrLayoutLength y) {
    prUiBuilderOp(builder, prUiOpObjectPosition(x, y));
}
static inline void prUiBuilderOverscroll(PrUiBuilder* builder, PrLayoutOverscroll x, PrLayoutOverscroll y) {
    prUiBuilderOp(builder, prUiOpOverscrollX(x));
    prUiBuilderOp(builder, prUiOpOverscrollY(y));
}
static inline void prUiBuilderOverflowClipMargin(PrUiBuilder* builder, PrUiSideFlags sides, PrLayoutVisualBox box, float px) {
    prUiBuilderOp(builder, prUiOpOverflowClipMargin(sides, box, px));
}
static inline void prUiBuilderClipPathShape(PrUiBuilder* builder, const PrLayoutShape* shape, PrLayoutGeometryBox box) {
    prUiBuilderOp(builder, prUiOpClipPathShape(prLayoutShapeIntern(prUiBuilderTree(builder), shape), box));
}
static inline void prUiBuilderClipPathBox(PrUiBuilder* builder, PrLayoutGeometryBox box) {
    prUiBuilderOp(builder, prUiOpClipPathBox(box));
}
static inline void prUiBuilderInset(PrUiBuilder* builder, PrUiSideFlags sides, PrLayoutLength length) {
    prUiBuilderOp(builder, prUiOpInset(sides, length));
}
static inline void prUiBuilderVisibility(PrUiBuilder* builder, PrUiVisibility visibility) {
    prUiBuilderOp(builder, prUiOpVisibility(visibility));
}
static inline void prUiBuilderZIndex(PrUiBuilder* builder, int32_t level) {
    prUiBuilderOp(builder, prUiOpZIndex(level));
}

// Overflow along each axis.
static inline void prUiBuilderOverflow(PrUiBuilder* builder, PrLayoutOverflow x, PrLayoutOverflow y) {
    prUiBuilderOp(builder, prUiOpOverflowX(x));
    prUiBuilderOp(builder, prUiOpOverflowY(y));
}

// ---------------------------------------------------------------------------------------------------------------------
// Flexbox and grid

// A flex item's basis, growth and shrinking, a flex container's direction and wrapping, and the order of an item among
// its container's items.
static inline PrUiOp prUiOpFlexBasis(PrLayoutLength basis) {
    return prUiOpFromValue(PrUiOpCode_FlexBasis, basis.bits, 0);
}
static inline PrUiOp prUiOpFlexDirection(PrLayoutFlexDirection direction) {
    return prUiOpFromValue(PrUiOpCode_FlexDirection, direction, 0);
}
static inline PrUiOp prUiOpFlexWrap(PrLayoutFlexWrap wrap) {
    return prUiOpFromValue(PrUiOpCode_FlexWrap, wrap, 0);
}
static inline PrUiOp prUiOpFlexGrow(float factor) {
    return prUiOpFromFloat(PrUiOpCode_FlexGrow, factor, 0);
}
static inline PrUiOp prUiOpFlexShrink(float factor) {
    return prUiOpFromFloat(PrUiOpCode_FlexShrink, factor, 0);
}
static inline PrUiOp prUiOpOrder(int32_t order) {
    return prUiOpFromValue(PrUiOpCode_Order, (uint32_t)order, 0);
}

// How each of `count` columns or rows of a grid is sized: a share of the room that may shrink below its content, as
// repeat(count, minmax(0, 1fr)), so that the tracks are equal; or by its content, as repeat(count, auto). A count of 0
// is none.
enum {
    PrUiGridTrack_Share,
    PrUiGridTrack_Auto,
};
typedef uint8_t PrUiGridTrack;

// How an implicit track of a grid is sized: by its content, as its smallest or its largest content, or as a share of
// the room, minmax(0, 1fr).
enum {
    PrUiGridAuto_Auto,
    PrUiGridAuto_Min,
    PrUiGridAuto_Max,
    PrUiGridAuto_Share,
};
typedef uint8_t PrUiGridAuto;

// A grid's explicit columns and rows: `count` tracks sized as `track` says, or a list of tracks, with the names of its
// lines, that the tree interned (prLayoutGridTracksIntern, or the setters below, which intern it); and the areas that
// its template names (prLayoutGridAreasIntern).
static inline PrUiOp prUiOpGridColumns(uint32_t count, PrUiGridTrack track) {
    return prUiOpFromValue(PrUiOpCode_GridColumns, count, track);
}
static inline PrUiOp prUiOpGridColumnTracks(PrLayoutGridTracksIndex tracks) {
    return prUiOpFromValue(PrUiOpCode_GridColumnTracks, tracks, 0);
}
static inline PrUiOp prUiOpGridRows(uint32_t count, PrUiGridTrack track) {
    return prUiOpFromValue(PrUiOpCode_GridRows, count, track);
}
static inline PrUiOp prUiOpGridRowTracks(PrLayoutGridTracksIndex tracks) {
    return prUiOpFromValue(PrUiOpCode_GridRowTracks, tracks, 0);
}
static inline PrUiOp prUiOpGridAreas(PrLayoutGridAreasIndex areas) {
    return prUiOpFromValue(PrUiOpCode_GridAreas, areas, 0);
}

// The lines of an item (PrLayoutGridLine): the line where it starts and the line where it ends along each axis, each a
// line, a span, or auto. Items that start at the same lines share a cell.
static inline PrUiOp prUiOpGridColumnStart(PrLayoutGridLine line) {
    return prUiOpFromWords(PrUiOpCode_GridColumnStart, line.name, (uint32_t)(int32_t)line.integer, line.kind);
}
static inline PrUiOp prUiOpGridColumnEnd(PrLayoutGridLine line) {
    return prUiOpFromWords(PrUiOpCode_GridColumnEnd, line.name, (uint32_t)(int32_t)line.integer, line.kind);
}
static inline PrUiOp prUiOpGridRowStart(PrLayoutGridLine line) {
    return prUiOpFromWords(PrUiOpCode_GridRowStart, line.name, (uint32_t)(int32_t)line.integer, line.kind);
}
static inline PrUiOp prUiOpGridRowEnd(PrLayoutGridLine line) {
    return prUiOpFromWords(PrUiOpCode_GridRowEnd, line.name, (uint32_t)(int32_t)line.integer, line.kind);
}

// A grid line by its number, counting from 1, or back from the end of the explicit grid if negative, or auto for 0; a
// span of `count` tracks; the `nth` line named `name`, or the edge of the area named `name` for an `nth` of 0; and a
// span to the `count`th line named `name`.
static inline PrLayoutGridLine prUiGridLine(int32_t number) {
    PrLayoutGridLine line = {
        .integer = (int16_t)number,
        .kind = (PrLayoutGridLineKind)(number != 0 ? PrLayoutGridLineKind_Line : PrLayoutGridLineKind_Auto),
    };
    return line;
}
static inline PrLayoutGridLine prUiGridSpan(uint32_t count) {
    PrLayoutGridLine line = {.integer = (int16_t)count, .kind = PrLayoutGridLineKind_Span};
    return line;
}
static inline PrLayoutGridLine prUiGridNamedLine(PrLayoutName name, int32_t nth) {
    PrLayoutGridLine line = {.name = name, .integer = (int16_t)nth, .kind = PrLayoutGridLineKind_Line};
    return line;
}
static inline PrLayoutGridLine prUiGridNamedSpan(PrLayoutName name, uint32_t count) {
    PrLayoutGridLine line = {.name = name, .integer = (int16_t)count, .kind = PrLayoutGridLineKind_Span};
    return line;
}

// How items without lines are placed, and how the implicit tracks that they make are sized: as `track` says, or by a
// list of tracks that the tree interned, which repeats as needed.
static inline PrUiOp prUiOpGridAutoFlow(PrLayoutGridAutoFlowFlags flow) {
    return prUiOpFromValue(PrUiOpCode_GridAutoFlow, flow, 0);
}
static inline PrUiOp prUiOpGridAutoColumns(PrUiGridAuto track) {
    return prUiOpFromValue(PrUiOpCode_GridAutoColumns, track, 0);
}
static inline PrUiOp prUiOpGridAutoColumnTracks(PrLayoutGridTracksIndex tracks) {
    return prUiOpFromValue(PrUiOpCode_GridAutoColumnTracks, tracks, 0);
}
static inline PrUiOp prUiOpGridAutoRows(PrUiGridAuto track) {
    return prUiOpFromValue(PrUiOpCode_GridAutoRows, track, 0);
}
static inline PrUiOp prUiOpGridAutoRowTracks(PrLayoutGridTracksIndex tracks) {
    return prUiOpFromValue(PrUiOpCode_GridAutoRowTracks, tracks, 0);
}

// The gaps between a container's columns and between its rows.
static inline PrUiOp prUiOpColumnGap(PrLayoutLength gap) {
    return prUiOpFromValue(PrUiOpCode_ColumnGap, gap.bits, 0);
}
static inline PrUiOp prUiOpRowGap(PrLayoutLength gap) {
    return prUiOpFromValue(PrUiOpCode_RowGap, gap.bits, 0);
}

// The alignment of a container's content, of its items and of the element itself, along the main or inline axis
// (justify) and across it (align). An alignment may be safe (PrLayoutAlignmentFlag_Safe), which keeps content that
// overflows from overflowing its start.
static inline PrUiOp prUiOpJustifyContent(PrLayoutAlignment alignment) {
    return prUiOpFromValue(PrUiOpCode_JustifyContent, alignment, 0);
}
static inline PrUiOp prUiOpJustifyItems(PrLayoutAlignment alignment) {
    return prUiOpFromValue(PrUiOpCode_JustifyItems, alignment, 0);
}
static inline PrUiOp prUiOpJustifySelf(PrLayoutAlignment alignment) {
    return prUiOpFromValue(PrUiOpCode_JustifySelf, alignment, 0);
}
static inline PrUiOp prUiOpAlignContent(PrLayoutAlignment alignment) {
    return prUiOpFromValue(PrUiOpCode_AlignContent, alignment, 0);
}
static inline PrUiOp prUiOpAlignItems(PrLayoutAlignment alignment) {
    return prUiOpFromValue(PrUiOpCode_AlignItems, alignment, 0);
}
static inline PrUiOp prUiOpAlignSelf(PrLayoutAlignment alignment) {
    return prUiOpFromValue(PrUiOpCode_AlignSelf, alignment, 0);
}

// Append the ops above to the open element's style.
static inline void prUiBuilderFlexBasis(PrUiBuilder* builder, PrLayoutLength basis) {
    prUiBuilderOp(builder, prUiOpFlexBasis(basis));
}
static inline void prUiBuilderFlexDirection(PrUiBuilder* builder, PrLayoutFlexDirection direction) {
    prUiBuilderOp(builder, prUiOpFlexDirection(direction));
}
static inline void prUiBuilderFlexWrap(PrUiBuilder* builder, PrLayoutFlexWrap wrap) {
    prUiBuilderOp(builder, prUiOpFlexWrap(wrap));
}
static inline void prUiBuilderFlexGrow(PrUiBuilder* builder, float factor) {
    prUiBuilderOp(builder, prUiOpFlexGrow(factor));
}
static inline void prUiBuilderFlexShrink(PrUiBuilder* builder, float factor) {
    prUiBuilderOp(builder, prUiOpFlexShrink(factor));
}
static inline void prUiBuilderOrder(PrUiBuilder* builder, int32_t order) {
    prUiBuilderOp(builder, prUiOpOrder(order));
}
static inline void prUiBuilderGridColumns(PrUiBuilder* builder, uint32_t count, PrUiGridTrack track) {
    prUiBuilderOp(builder, prUiOpGridColumns(count, track));
}
static inline void prUiBuilderGridColumnTracks(PrUiBuilder* builder, const PrLayoutGridTrackList* tracks) {
    prUiBuilderOp(builder, prUiOpGridColumnTracks(prLayoutGridTracksIntern(prUiBuilderTree(builder), tracks)));
}
static inline void prUiBuilderGridRows(PrUiBuilder* builder, uint32_t count, PrUiGridTrack track) {
    prUiBuilderOp(builder, prUiOpGridRows(count, track));
}
static inline void prUiBuilderGridRowTracks(PrUiBuilder* builder, const PrLayoutGridTrackList* tracks) {
    prUiBuilderOp(builder, prUiOpGridRowTracks(prLayoutGridTracksIntern(prUiBuilderTree(builder), tracks)));
}
static inline void prUiBuilderGridAreas(PrUiBuilder* builder, const PrLayoutGridAreas* areas) {
    prUiBuilderOp(builder, prUiOpGridAreas(prLayoutGridAreasIntern(prUiBuilderTree(builder), areas)));
}
static inline void prUiBuilderGridColumnStart(PrUiBuilder* builder, PrLayoutGridLine line) {
    prUiBuilderOp(builder, prUiOpGridColumnStart(line));
}
static inline void prUiBuilderGridColumnEnd(PrUiBuilder* builder, PrLayoutGridLine line) {
    prUiBuilderOp(builder, prUiOpGridColumnEnd(line));
}
static inline void prUiBuilderGridRowStart(PrUiBuilder* builder, PrLayoutGridLine line) {
    prUiBuilderOp(builder, prUiOpGridRowStart(line));
}
static inline void prUiBuilderGridRowEnd(PrUiBuilder* builder, PrLayoutGridLine line) {
    prUiBuilderOp(builder, prUiOpGridRowEnd(line));
}
static inline void prUiBuilderGridAutoFlow(PrUiBuilder* builder, PrLayoutGridAutoFlowFlags flow) {
    prUiBuilderOp(builder, prUiOpGridAutoFlow(flow));
}
static inline void prUiBuilderGridAutoColumns(PrUiBuilder* builder, PrUiGridAuto track) {
    prUiBuilderOp(builder, prUiOpGridAutoColumns(track));
}
static inline void prUiBuilderGridAutoColumnTracks(PrUiBuilder* builder, const PrLayoutGridTrackList* tracks) {
    prUiBuilderOp(builder, prUiOpGridAutoColumnTracks(prLayoutGridTracksIntern(prUiBuilderTree(builder), tracks)));
}
static inline void prUiBuilderGridAutoRows(PrUiBuilder* builder, PrUiGridAuto track) {
    prUiBuilderOp(builder, prUiOpGridAutoRows(track));
}
static inline void prUiBuilderGridAutoRowTracks(PrUiBuilder* builder, const PrLayoutGridTrackList* tracks) {
    prUiBuilderOp(builder, prUiOpGridAutoRowTracks(prLayoutGridTracksIntern(prUiBuilderTree(builder), tracks)));
}

// Places the item in the area named `area` of its grid's template: every line of it is the area's edge.
static inline void prUiBuilderGridArea(PrUiBuilder* builder, PrLayoutName area) {
    prUiBuilderOp(builder, prUiOpGridRowStart(prUiGridNamedLine(area, 0)));
    prUiBuilderOp(builder, prUiOpGridColumnStart(prUiGridNamedLine(area, 0)));
    prUiBuilderOp(builder, prUiOpGridRowEnd(prUiGridNamedLine(area, 0)));
    prUiBuilderOp(builder, prUiOpGridColumnEnd(prUiGridNamedLine(area, 0)));
}
static inline void prUiBuilderColumnGap(PrUiBuilder* builder, PrLayoutLength gap) {
    prUiBuilderOp(builder, prUiOpColumnGap(gap));
}
static inline void prUiBuilderRowGap(PrUiBuilder* builder, PrLayoutLength gap) {
    prUiBuilderOp(builder, prUiOpRowGap(gap));
}
static inline void prUiBuilderJustifyContent(PrUiBuilder* builder, PrLayoutAlignment alignment) {
    prUiBuilderOp(builder, prUiOpJustifyContent(alignment));
}
static inline void prUiBuilderJustifyItems(PrUiBuilder* builder, PrLayoutAlignment alignment) {
    prUiBuilderOp(builder, prUiOpJustifyItems(alignment));
}
static inline void prUiBuilderJustifySelf(PrUiBuilder* builder, PrLayoutAlignment alignment) {
    prUiBuilderOp(builder, prUiOpJustifySelf(alignment));
}
static inline void prUiBuilderAlignContent(PrUiBuilder* builder, PrLayoutAlignment alignment) {
    prUiBuilderOp(builder, prUiOpAlignContent(alignment));
}
static inline void prUiBuilderAlignItems(PrUiBuilder* builder, PrLayoutAlignment alignment) {
    prUiBuilderOp(builder, prUiOpAlignItems(alignment));
}
static inline void prUiBuilderAlignSelf(PrUiBuilder* builder, PrLayoutAlignment alignment) {
    prUiBuilderOp(builder, prUiOpAlignSelf(alignment));
}

// ---------------------------------------------------------------------------------------------------------------------
// Spacing

// Padding and margins, on the sides of `sides`.
static inline PrUiOp prUiOpPadding(PrUiSideFlags sides, PrLayoutLength length) {
    return prUiOpFromValue(PrUiOpCode_Padding, length.bits, sides);
}
static inline PrUiOp prUiOpMargin(PrUiSideFlags sides, PrLayoutLength length) {
    return prUiOpFromValue(PrUiOpCode_Margin, length.bits, sides);
}

// The space between the element's children: each child that the builder creates under the element after its first takes
// `length` as its margin on the inline start or on the top, before the ops of its own style, which override it.
static inline PrUiOp prUiOpSpaceX(PrLayoutLength length) {
    return prUiOpFromValue(PrUiOpCode_SpaceX, length.bits, 0);
}
static inline PrUiOp prUiOpSpaceY(PrLayoutLength length) {
    return prUiOpFromValue(PrUiOpCode_SpaceY, length.bits, 0);
}

// Append the ops above to the open element's style.
static inline void prUiBuilderPadding(PrUiBuilder* builder, PrUiSideFlags sides, PrLayoutLength length) {
    prUiBuilderOp(builder, prUiOpPadding(sides, length));
}
static inline void prUiBuilderMargin(PrUiBuilder* builder, PrUiSideFlags sides, PrLayoutLength length) {
    prUiBuilderOp(builder, prUiOpMargin(sides, length));
}
static inline void prUiBuilderSpaceX(PrUiBuilder* builder, PrLayoutLength length) {
    prUiBuilderOp(builder, prUiOpSpaceX(length));
}
static inline void prUiBuilderSpaceY(PrUiBuilder* builder, PrLayoutLength length) {
    prUiBuilderOp(builder, prUiOpSpaceY(length));
}

// ---------------------------------------------------------------------------------------------------------------------
// Sizing

// Sizes and their limits.
static inline PrUiOp prUiOpWidth(PrLayoutLength width) {
    return prUiOpFromValue(PrUiOpCode_Width, width.bits, 0);
}
static inline PrUiOp prUiOpMinWidth(PrLayoutLength width) {
    return prUiOpFromValue(PrUiOpCode_MinWidth, width.bits, 0);
}
static inline PrUiOp prUiOpMaxWidth(PrLayoutLength width) {
    return prUiOpFromValue(PrUiOpCode_MaxWidth, width.bits, 0);
}
static inline PrUiOp prUiOpHeight(PrLayoutLength height) {
    return prUiOpFromValue(PrUiOpCode_Height, height.bits, 0);
}
static inline PrUiOp prUiOpMinHeight(PrLayoutLength height) {
    return prUiOpFromValue(PrUiOpCode_MinHeight, height.bits, 0);
}
static inline PrUiOp prUiOpMaxHeight(PrLayoutLength height) {
    return prUiOpFromValue(PrUiOpCode_MaxHeight, height.bits, 0);
}

// Sizes the element across its lines as `count` characters of its font, measuring none of its content, as HTML sizes a
// text control (PrLayoutBoxStyle::intrinsicCharacters): what it is given if its width is auto, or what it contributes
// to a container that sizes to its content. A width that its container resolves applies as ever. Zero measures its
// content.
static inline PrUiOp prUiOpIntrinsicCharacters(uint16_t count) {
    return prUiOpFromValue(PrUiOpCode_IntrinsicCharacters, count, 0);
}

// Append the ops above to the open element's style.
static inline void prUiBuilderWidth(PrUiBuilder* builder, PrLayoutLength width) {
    prUiBuilderOp(builder, prUiOpWidth(width));
}
static inline void prUiBuilderMinWidth(PrUiBuilder* builder, PrLayoutLength width) {
    prUiBuilderOp(builder, prUiOpMinWidth(width));
}
static inline void prUiBuilderMaxWidth(PrUiBuilder* builder, PrLayoutLength width) {
    prUiBuilderOp(builder, prUiOpMaxWidth(width));
}
static inline void prUiBuilderHeight(PrUiBuilder* builder, PrLayoutLength height) {
    prUiBuilderOp(builder, prUiOpHeight(height));
}
static inline void prUiBuilderMinHeight(PrUiBuilder* builder, PrLayoutLength height) {
    prUiBuilderOp(builder, prUiOpMinHeight(height));
}
static inline void prUiBuilderMaxHeight(PrUiBuilder* builder, PrLayoutLength height) {
    prUiBuilderOp(builder, prUiOpMaxHeight(height));
}
static inline void prUiBuilderIntrinsicCharacters(PrUiBuilder* builder, uint16_t count) {
    prUiBuilderOp(builder, prUiOpIntrinsicCharacters(count));
}

// ---------------------------------------------------------------------------------------------------------------------
// Typography
//
// Text properties, which the element's descendants inherit. The family's op holds the family's index among the
// resources' families (prUiBuilderFontFamilyOp).

// The family that text is set in. The builder interns the family, so the op holds a small number.
PrUiOp prUiBuilderFontFamilyOp(PrUiBuilder* builder, PrFontFamily family);

// The font's size in px, its weight as CSS numbers it, its width as a percentage of its normal width, and its slant.
static inline PrUiOp prUiOpFontSize(float px) {
    return prUiOpFromFloat(PrUiOpCode_FontSize, px, 0);
}
static inline PrUiOp prUiOpFontWeight(float weight) {
    return prUiOpFromFloat(PrUiOpCode_FontWeight, weight, 0);
}
static inline PrUiOp prUiOpFontStretch(float percent) {
    return prUiOpFromFloat(PrUiOpCode_FontStretch, percent, 0);
}
static inline PrUiOp prUiOpFontItalic(bool italic) {
    return prUiOpFromValue(PrUiOpCode_FontItalic, (uint32_t)italic, 0);
}

// A value for an axis of a variable font, such as 'opsz', after the values that the font's size, weight, width and
// slant give it, which it overrides for that axis. An element takes at most kPrUiMaxFontVariations, with those that it
// inherits, a later value for an axis replacing an earlier one.
enum { kPrUiMaxFontVariations = 4 };
static inline PrUiOp prUiOpFontVariation(uint32_t tag, float value) {
    uint32_t bits = 0;
    prMemCopy(&bits, &value, sizeof bits);
    return prUiOpFromWords(PrUiOpCode_FontVariation, tag, bits, 0);
}

// The language of the element's text, which font fallback, shaping and hyphenation read, or zero for none.
static inline PrUiOp prUiOpLanguage(PrLocale locale) {
    return prUiOpFromValue(PrUiOpCode_Language, locale, 0);
}

// What the text asks of shaping (PrTextFeatureSetDesc): an OpenType feature's value, after those that it inherits, a
// later value for a feature replacing an earlier one, at most kPrUiMaxFontFeatures; its capital forms, its subscript or
// superscript forms, its kerning, and the forms that may be synthesized where the font has none. Each needs the
// builder's resources, which make the fonts' features.
enum { kPrUiMaxFontFeatures = 8 };
static inline PrUiOp prUiOpFontFeature(uint32_t tag, uint32_t value) {
    return prUiOpFromWords(PrUiOpCode_FontFeature, tag, value, 0);
}
static inline PrUiOp prUiOpFontVariantCaps(PrTextCaps caps) {
    return prUiOpFromValue(PrUiOpCode_FontVariantCaps, caps, 0);
}
static inline PrUiOp prUiOpFontVariantPosition(PrTextVariantPosition position) {
    return prUiOpFromValue(PrUiOpCode_FontVariantPosition, position, 0);
}
static inline PrUiOp prUiOpFontKerning(PrTextKerning kerning) {
    return prUiOpFromValue(PrUiOpCode_FontKerning, kerning, 0);
}
static inline PrUiOp prUiOpFontSynthesis(PrTextSynthesisFlags synthesis) {
    return prUiOpFromValue(PrUiOpCode_FontSynthesis, synthesis, 0);
}

// The glyphs of numbers, as font-variant-numeric chooses them, each choice an op of its own: ordinal markers, a slashed
// zero, the figures' style, their spacing, and fractions. Each needs the builder's resources, which make the fonts'
// features.
enum {
    PrUiNumericFigure_Normal,
    PrUiNumericFigure_Lining,
    PrUiNumericFigure_Oldstyle,
};
typedef uint8_t PrUiNumericFigure;
enum {
    PrUiNumericSpacing_Normal,
    PrUiNumericSpacing_Proportional,
    PrUiNumericSpacing_Tabular,
};
typedef uint8_t PrUiNumericSpacing;
enum {
    PrUiNumericFraction_Normal,
    PrUiNumericFraction_Diagonal,
    PrUiNumericFraction_Stacked,
};
typedef uint8_t PrUiNumericFraction;
static inline PrUiOp prUiOpNumericOrdinal(bool ordinal) {
    return prUiOpFromValue(PrUiOpCode_NumericOrdinal, (uint32_t)ordinal, 0);
}
static inline PrUiOp prUiOpNumericSlashedZero(bool slashed) {
    return prUiOpFromValue(PrUiOpCode_NumericSlashedZero, (uint32_t)slashed, 0);
}
static inline PrUiOp prUiOpNumericFigure(PrUiNumericFigure figure) {
    return prUiOpFromValue(PrUiOpCode_NumericFigure, figure, 0);
}
static inline PrUiOp prUiOpNumericSpacing(PrUiNumericSpacing spacing) {
    return prUiOpFromValue(PrUiOpCode_NumericSpacing, spacing, 0);
}
static inline PrUiOp prUiOpNumericFraction(PrUiNumericFraction fraction) {
    return prUiOpFromValue(PrUiOpCode_NumericFraction, fraction, 0);
}

// The space added after each character, in px or as a multiple of the font's size.
static inline PrUiOp prUiOpLetterSpacing(float px) {
    return prUiOpFromFloat(PrUiOpCode_LetterSpacing, px, 0);
}
static inline PrUiOp prUiOpLetterSpacingEm(float em) {
    return prUiOpFromFloat(PrUiOpCode_LetterSpacing, em, 1);
}

// The space added after each word separator, in px or as a multiple of the font's size.
static inline PrUiOp prUiOpWordSpacing(float px) {
    return prUiOpFromFloat(PrUiOpCode_WordSpacing, px, 0);
}
static inline PrUiOp prUiOpWordSpacingEm(float em) {
    return prUiOpFromFloat(PrUiOpCode_WordSpacing, em, 1);
}

// The most lines that the element's block shows, the last ending in an ellipsis, or 0 for no limit. The element's
// content past its last line neither shows nor sizes it (css-overflow-4/#line-clamp).
static inline PrUiOp prUiOpLineClamp(uint32_t lines) {
    return prUiOpFromValue(PrUiOpCode_LineClamp, lines, 0);
}

// The height of a line in px, or as a multiple of the font's size, which descendants inherit as a multiple, as CSS's
// unitless line-height does.
static inline PrUiOp prUiOpLineHeight(float px) {
    return prUiOpFromFloat(PrUiOpCode_LineHeight, px, 0);
}
static inline PrUiOp prUiOpLineHeightNumber(float factor) {
    return prUiOpFromFloat(PrUiOpCode_LineHeight, factor, 1);
}

// How lines align, the last line and each line before a forced break apart, which auto aligns as the others unless they
// justify; what a justified line stretches; and the color of text.
static inline PrUiOp prUiOpTextAlign(PrLayoutTextAlign align) {
    return prUiOpFromValue(PrUiOpCode_TextAlign, align, 0);
}
static inline PrUiOp prUiOpTextAlignLast(PrLayoutTextAlign align) {
    return prUiOpFromValue(PrUiOpCode_TextAlignLast, align, 0);
}
static inline PrUiOp prUiOpTextJustify(PrLayoutTextJustify justify) {
    return prUiOpFromValue(PrUiOpCode_TextJustify, justify, 0);
}
static inline PrUiOp prUiOpColor(PrColor color) {
    return prUiOpFromColor(PrUiOpCode_TextColor, color, 0);
}

// Lines that decorate the text, their color, which is the text's without it, their style, their thickness in px, and
// how far below the baseline an underline sits in px.
static inline PrUiOp prUiOpTextDecorationLine(PrLayoutTextDecorationLines lines) {
    return prUiOpFromValue(PrUiOpCode_TextDecorationLine, lines, 0);
}
static inline PrUiOp prUiOpTextDecorationColor(PrColor color) {
    return prUiOpFromColor(PrUiOpCode_TextDecorationColor, color, 0);
}
static inline PrUiOp prUiOpTextDecorationStyle(PrDrawDecorationStyle style) {
    return prUiOpFromValue(PrUiOpCode_TextDecorationStyle, style, 0);
}
static inline PrUiOp prUiOpTextDecorationThickness(float px) {
    return prUiOpFromFloat(PrUiOpCode_TextDecorationThickness, px, 0);
}
static inline PrUiOp prUiOpTextUnderlineOffset(float px) {
    return prUiOpFromFloat(PrUiOpCode_TextUnderlineOffset, px, 0);
}

// How far the decorating lines stop short of the start and the end of the element's lines
// (css-text-decor-4/#text-decoration-inset-property).
static inline PrUiOp prUiOpTextDecorationInset(PrLayoutLength start, PrLayoutLength end) {
    return prUiOpFromLengths(PrUiOpCode_TextDecorationInset, start, end, 0);
}

// The case that text shows in, and whether text that overflows its line is clipped or ends in an ellipsis.
static inline PrUiOp prUiOpTextTransform(PrTextTransform transform) {
    return prUiOpFromValue(PrUiOpCode_TextTransform, transform, 0);
}
static inline PrUiOp prUiOpTextOverflow(PrLayoutTextOverflow overflow) {
    return prUiOpFromValue(PrUiOpCode_TextOverflow, overflow, 0);
}

// Whether lines wrap, and how wrapping chooses their breaks: greedily, balancing the lengths of the lines, or avoiding
// a short last line (css-text-4/#text-wrap-style).
static inline PrUiOp prUiOpTextWrapMode(PrLayoutTextWrapMode mode) {
    return prUiOpFromValue(PrUiOpCode_TextWrapMode, mode, 0);
}
static inline PrUiOp prUiOpTextWrapStyle(PrLayoutTextWrapStyle style) {
    return prUiOpFromValue(PrUiOpCode_TextWrapStyle, style, 0);
}

// The indent of the first line, a length or a percentage of the block's width, and of each line after a forced break
// too, or of every line but those, as `flags` say.
static inline PrUiOp prUiOpTextIndent(PrLayoutLength indent, PrLayoutTextIndentFlags flags) {
    return prUiOpFromValue(PrUiOpCode_TextIndent, indent.bits, flags);
}

// How an inline-level box aligns in its line, as vertical-align sets it: the baseline of its own that it aligns, and
// how far it moves from there, which may align it with the line box instead (PrLayoutBaselineShift).
static inline PrUiOp prUiOpAlignmentBaseline(PrLayoutAlignmentBaseline baseline) {
    return prUiOpFromValue(PrUiOpCode_AlignmentBaseline, baseline, 0);
}
static inline PrUiOp prUiOpBaselineShift(PrLayoutBaselineShift shift) {
    return prUiOpFromValue(PrUiOpCode_BaselineShift, shift.bits, 0);
}

// Which baseline of an inline-level block the line aligns, its first or its last; and the baseline by which the element
// aligns its own text and the children that align by default.
static inline PrUiOp prUiOpBaselineSource(PrLayoutBaselineSource source) {
    return prUiOpFromValue(PrUiOpCode_BaselineSource, source, 0);
}
static inline PrUiOp prUiOpDominantBaseline(PrLayoutDominantBaseline baseline) {
    return prUiOpFromValue(PrUiOpCode_DominantBaseline, baseline, 0);
}

// How white space collapses, where lines may break within words, and whether a word that fits no line breaks.
static inline PrUiOp prUiOpWhiteSpaceCollapse(PrLayoutWhiteSpaceCollapse collapse) {
    return prUiOpFromValue(PrUiOpCode_WhiteSpaceCollapse, collapse, 0);
}
static inline PrUiOp prUiOpWordBreak(PrTextWordBreak value) {
    return prUiOpFromValue(PrUiOpCode_WordBreak, value, 0);
}
static inline PrUiOp prUiOpOverflowWrap(PrTextOverflowWrap value) {
    return prUiOpFromValue(PrUiOpCode_OverflowWrap, value, 0);
}

// Whether words hyphenate where lines break: only at soft hyphens, also where the rules of the text's language allow,
// or never.
static inline PrUiOp prUiOpHyphens(PrTextHyphens hyphens) {
    return prUiOpFromValue(PrUiOpCode_Hyphens, hyphens, 0);
}

// The fewest lines of a block that a column or page break leaves before it and after it, at least 1.
static inline PrUiOp prUiOpOrphans(uint32_t lines) {
    return prUiOpFromValue(PrUiOpCode_Orphans, lines, 0);
}
static inline PrUiOp prUiOpWidows(uint32_t lines) {
    return prUiOpFromValue(PrUiOpCode_Widows, lines, 0);
}

// The direction of the element's text and of its inline content, as HTML's dir attribute sets it; how the element's own
// direction takes part in the bidirectional order of the text around it, as an isolate that the text around it does not
// reorder, as HTML's bdi does (css-writing-modes-4/#unicode-bidi); the direction in which blocks stack and lines run;
// and how glyphs sit on a vertical line.
static inline PrUiOp prUiOpDirection(PrTextDirection direction) {
    return prUiOpFromValue(PrUiOpCode_Direction, direction, 0);
}
static inline PrUiOp prUiOpUnicodeBidi(PrTextBidi bidi) {
    return prUiOpFromValue(PrUiOpCode_UnicodeBidi, bidi, 0);
}
static inline PrUiOp prUiOpWritingMode(PrLayoutWritingMode mode) {
    return prUiOpFromValue(PrUiOpCode_WritingMode, mode, 0);
}
static inline PrUiOp prUiOpTextOrientation(PrLayoutTextOrientation orientation) {
    return prUiOpFromValue(PrUiOpCode_TextOrientation, orientation, 0);
}

// Append the ops above to the open element's style.
static inline void prUiBuilderFontFamily(PrUiBuilder* builder, PrFontFamily family) {
    prUiBuilderOp(builder, prUiBuilderFontFamilyOp(builder, family));
}
static inline void prUiBuilderFontSize(PrUiBuilder* builder, float px) {
    prUiBuilderOp(builder, prUiOpFontSize(px));
}
static inline void prUiBuilderFontWeight(PrUiBuilder* builder, float weight) {
    prUiBuilderOp(builder, prUiOpFontWeight(weight));
}
static inline void prUiBuilderFontStretch(PrUiBuilder* builder, float percent) {
    prUiBuilderOp(builder, prUiOpFontStretch(percent));
}
static inline void prUiBuilderFontItalic(PrUiBuilder* builder, bool italic) {
    prUiBuilderOp(builder, prUiOpFontItalic(italic));
}
static inline void prUiBuilderFontVariation(PrUiBuilder* builder, uint32_t tag, float value) {
    prUiBuilderOp(builder, prUiOpFontVariation(tag, value));
}
static inline void prUiBuilderLanguage(PrUiBuilder* builder, PrLocale locale) {
    prUiBuilderOp(builder, prUiOpLanguage(locale));
}
static inline void prUiBuilderFontFeature(PrUiBuilder* builder, uint32_t tag, uint32_t value) {
    prUiBuilderOp(builder, prUiOpFontFeature(tag, value));
}
static inline void prUiBuilderFontVariantCaps(PrUiBuilder* builder, PrTextCaps caps) {
    prUiBuilderOp(builder, prUiOpFontVariantCaps(caps));
}
static inline void prUiBuilderFontVariantPosition(PrUiBuilder* builder, PrTextVariantPosition position) {
    prUiBuilderOp(builder, prUiOpFontVariantPosition(position));
}
static inline void prUiBuilderFontKerning(PrUiBuilder* builder, PrTextKerning kerning) {
    prUiBuilderOp(builder, prUiOpFontKerning(kerning));
}
static inline void prUiBuilderFontSynthesis(PrUiBuilder* builder, PrTextSynthesisFlags synthesis) {
    prUiBuilderOp(builder, prUiOpFontSynthesis(synthesis));
}
static inline void prUiBuilderNumericOrdinal(PrUiBuilder* builder, bool ordinal) {
    prUiBuilderOp(builder, prUiOpNumericOrdinal(ordinal));
}
static inline void prUiBuilderNumericSlashedZero(PrUiBuilder* builder, bool slashed) {
    prUiBuilderOp(builder, prUiOpNumericSlashedZero(slashed));
}
static inline void prUiBuilderNumericFigure(PrUiBuilder* builder, PrUiNumericFigure figure) {
    prUiBuilderOp(builder, prUiOpNumericFigure(figure));
}
static inline void prUiBuilderNumericSpacing(PrUiBuilder* builder, PrUiNumericSpacing spacing) {
    prUiBuilderOp(builder, prUiOpNumericSpacing(spacing));
}
static inline void prUiBuilderNumericFraction(PrUiBuilder* builder, PrUiNumericFraction fraction) {
    prUiBuilderOp(builder, prUiOpNumericFraction(fraction));
}
static inline void prUiBuilderLetterSpacing(PrUiBuilder* builder, float px) {
    prUiBuilderOp(builder, prUiOpLetterSpacing(px));
}
static inline void prUiBuilderLetterSpacingEm(PrUiBuilder* builder, float em) {
    prUiBuilderOp(builder, prUiOpLetterSpacingEm(em));
}
static inline void prUiBuilderWordSpacing(PrUiBuilder* builder, float px) {
    prUiBuilderOp(builder, prUiOpWordSpacing(px));
}
static inline void prUiBuilderWordSpacingEm(PrUiBuilder* builder, float em) {
    prUiBuilderOp(builder, prUiOpWordSpacingEm(em));
}
static inline void prUiBuilderLineClamp(PrUiBuilder* builder, uint32_t lines) {
    prUiBuilderOp(builder, prUiOpLineClamp(lines));
}
static inline void prUiBuilderLineHeight(PrUiBuilder* builder, float px) {
    prUiBuilderOp(builder, prUiOpLineHeight(px));
}
static inline void prUiBuilderLineHeightNumber(PrUiBuilder* builder, float factor) {
    prUiBuilderOp(builder, prUiOpLineHeightNumber(factor));
}
static inline void prUiBuilderTextAlign(PrUiBuilder* builder, PrLayoutTextAlign align) {
    prUiBuilderOp(builder, prUiOpTextAlign(align));
}
static inline void prUiBuilderTextAlignLast(PrUiBuilder* builder, PrLayoutTextAlign align) {
    prUiBuilderOp(builder, prUiOpTextAlignLast(align));
}
static inline void prUiBuilderTextJustify(PrUiBuilder* builder, PrLayoutTextJustify justify) {
    prUiBuilderOp(builder, prUiOpTextJustify(justify));
}
static inline void prUiBuilderColor(PrUiBuilder* builder, PrColor color) {
    prUiBuilderOp(builder, prUiOpColor(color));
}
static inline void prUiBuilderTextDecorationLine(PrUiBuilder* builder, PrLayoutTextDecorationLines lines) {
    prUiBuilderOp(builder, prUiOpTextDecorationLine(lines));
}
static inline void prUiBuilderTextDecorationColor(PrUiBuilder* builder, PrColor color) {
    prUiBuilderOp(builder, prUiOpTextDecorationColor(color));
}
static inline void prUiBuilderTextDecorationStyle(PrUiBuilder* builder, PrDrawDecorationStyle style) {
    prUiBuilderOp(builder, prUiOpTextDecorationStyle(style));
}
static inline void prUiBuilderTextDecorationThickness(PrUiBuilder* builder, float px) {
    prUiBuilderOp(builder, prUiOpTextDecorationThickness(px));
}
static inline void prUiBuilderTextUnderlineOffset(PrUiBuilder* builder, float px) {
    prUiBuilderOp(builder, prUiOpTextUnderlineOffset(px));
}
static inline void prUiBuilderTextDecorationInset(PrUiBuilder* builder, PrLayoutLength start, PrLayoutLength end) {
    prUiBuilderOp(builder, prUiOpTextDecorationInset(start, end));
}
static inline void prUiBuilderTextTransform(PrUiBuilder* builder, PrTextTransform transform) {
    prUiBuilderOp(builder, prUiOpTextTransform(transform));
}
static inline void prUiBuilderTextOverflow(PrUiBuilder* builder, PrLayoutTextOverflow overflow) {
    prUiBuilderOp(builder, prUiOpTextOverflow(overflow));
}
static inline void prUiBuilderTextWrapMode(PrUiBuilder* builder, PrLayoutTextWrapMode mode) {
    prUiBuilderOp(builder, prUiOpTextWrapMode(mode));
}
static inline void prUiBuilderTextWrapStyle(PrUiBuilder* builder, PrLayoutTextWrapStyle style) {
    prUiBuilderOp(builder, prUiOpTextWrapStyle(style));
}
static inline void prUiBuilderTextIndent(PrUiBuilder* builder, PrLayoutLength indent, PrLayoutTextIndentFlags flags) {
    prUiBuilderOp(builder, prUiOpTextIndent(indent, flags));
}
static inline void prUiBuilderAlignmentBaseline(PrUiBuilder* builder, PrLayoutAlignmentBaseline baseline) {
    prUiBuilderOp(builder, prUiOpAlignmentBaseline(baseline));
}
static inline void prUiBuilderBaselineShift(PrUiBuilder* builder, PrLayoutBaselineShift shift) {
    prUiBuilderOp(builder, prUiOpBaselineShift(shift));
}
static inline void prUiBuilderBaselineSource(PrUiBuilder* builder, PrLayoutBaselineSource source) {
    prUiBuilderOp(builder, prUiOpBaselineSource(source));
}
static inline void prUiBuilderDominantBaseline(PrUiBuilder* builder, PrLayoutDominantBaseline baseline) {
    prUiBuilderOp(builder, prUiOpDominantBaseline(baseline));
}
static inline void prUiBuilderWhiteSpaceCollapse(PrUiBuilder* builder, PrLayoutWhiteSpaceCollapse collapse) {
    prUiBuilderOp(builder, prUiOpWhiteSpaceCollapse(collapse));
}
static inline void prUiBuilderWordBreak(PrUiBuilder* builder, PrTextWordBreak value) {
    prUiBuilderOp(builder, prUiOpWordBreak(value));
}
static inline void prUiBuilderOverflowWrap(PrUiBuilder* builder, PrTextOverflowWrap value) {
    prUiBuilderOp(builder, prUiOpOverflowWrap(value));
}
static inline void prUiBuilderHyphens(PrUiBuilder* builder, PrTextHyphens hyphens) {
    prUiBuilderOp(builder, prUiOpHyphens(hyphens));
}
static inline void prUiBuilderOrphans(PrUiBuilder* builder, uint32_t lines) {
    prUiBuilderOp(builder, prUiOpOrphans(lines));
}
static inline void prUiBuilderWidows(PrUiBuilder* builder, uint32_t lines) {
    prUiBuilderOp(builder, prUiOpWidows(lines));
}
static inline void prUiBuilderDirection(PrUiBuilder* builder, PrTextDirection direction) {
    prUiBuilderOp(builder, prUiOpDirection(direction));
}
static inline void prUiBuilderUnicodeBidi(PrUiBuilder* builder, PrTextBidi bidi) {
    prUiBuilderOp(builder, prUiOpUnicodeBidi(bidi));
}
static inline void prUiBuilderWritingMode(PrUiBuilder* builder, PrLayoutWritingMode mode) {
    prUiBuilderOp(builder, prUiOpWritingMode(mode));
}
static inline void prUiBuilderTextOrientation(PrUiBuilder* builder, PrLayoutTextOrientation orientation) {
    prUiBuilderOp(builder, prUiOpTextOrientation(orientation));
}

// ---------------------------------------------------------------------------------------------------------------------
// Backgrounds
//
// A background is a color, under layers of images and gradients, each sized, placed, repeated and clipped as the
// background ops below say. The ops describe one layer until a layer op starts the next, which lies beneath the layers
// before it, as CSS lists a background's layers from the top down. An element has at most kPrUiMaxLayers.

// The most layers of an element's background, and of its mask.
enum { kPrUiMaxLayers = 4 };

// The background color, and a layer below those that the ops described already, which the ops that follow describe.
static inline PrUiOp prUiOpBackgroundColor(PrColor color) {
    return prUiOpFromColor(PrUiOpCode_BackgroundColor, color, 0);
}
static inline PrUiOp prUiOpBackgroundLayer(void) {
    return prUiOpFromValue(PrUiOpCode_BackgroundLayer, 0, 0);
}

// The layer's image, which the tree retains while the element shows it.
static inline PrUiOp prUiOpBackgroundImage(const PrTextureSource* image) {
    return prUiOpFromPointer(PrUiOpCode_BackgroundImage, image, 0);
}

// A gradient in place of the layer's image, through the stops that follow it (Gradients below): linear along `degrees`,
// clockwise from up as CSS measures it; radial, from its center out; or conic, around its center from `degrees`;
// repeating its stops' range along its line, ray or turn if `repeating` is set. A linear gradient may point at a corner
// instead, whatever the box's ratio.
static inline uint16_t prUiOpGradientModifier(PrLayoutGradientKind kind, bool repeating, PrLayoutGradientCorner corner) {
    return (uint16_t)(kind | (repeating ? 1u << 4 : 0u) | ((uint32_t)corner << 8));
}
static inline PrUiOp prUiOpBackgroundGradient(PrLayoutGradientKind kind, float degrees, bool repeating) {
    return prUiOpFromFloat(PrUiOpCode_BackgroundGradient, degrees,
        prUiOpGradientModifier(kind, repeating, PrLayoutGradientCorner_None));
}
static inline PrUiOp prUiOpBackgroundGradientToCorner(PrLayoutGradientCorner corner, bool repeating) {
    return prUiOpFromFloat(PrUiOpCode_BackgroundGradient, 0,
        prUiOpGradientModifier(PrLayoutGradientKind_Linear, repeating, corner));
}

// Whether the layer scrolls with the element's content or stays with the viewport, what the background paints within,
// including the text alone, and the box that the layer is placed and sized in.
static inline PrUiOp prUiOpBackgroundAttachment(PrLayoutBackgroundAttachment attachment) {
    return prUiOpFromValue(PrUiOpCode_BackgroundAttachment, attachment, 0);
}
static inline PrUiOp prUiOpBackgroundClip(PrLayoutBackgroundClip clip) {
    return prUiOpFromValue(PrUiOpCode_BackgroundClip, clip, 0);
}
static inline PrUiOp prUiOpBackgroundOrigin(PrLayoutVisualBox origin) {
    return prUiOpFromValue(PrUiOpCode_BackgroundOrigin, origin, 0);
}

// Where the layer sits in its box, as background-position places it, whether it repeats along each axis, and its size:
// lengths, where auto keeps its natural size or ratio, or covering or contained in its box.
static inline PrUiOp prUiOpBackgroundPosition(PrLayoutLength x, PrLayoutLength y) {
    return prUiOpFromLengths(PrUiOpCode_BackgroundPosition, x, y, 0);
}
static inline PrUiOp prUiOpBackgroundRepeat(PrLayoutBackgroundRepeat x, PrLayoutBackgroundRepeat y) {
    return prUiOpFromWords(PrUiOpCode_BackgroundRepeat, x, y, 0);
}
static inline PrUiOp prUiOpBackgroundSize(PrLayoutBackgroundSize size, PrLayoutLength x, PrLayoutLength y) {
    return prUiOpFromLengths(PrUiOpCode_BackgroundSize, x, y, size);
}

// How the layer blends with the layers beneath it and the background color (compositing-1/#background-blend-mode).
static inline PrUiOp prUiOpBackgroundBlend(PrDrawBlendMode mode) {
    return prUiOpFromValue(PrUiOpCode_BackgroundBlend, mode, 0);
}

// Append the ops above to the open element's style.
static inline void prUiBuilderBackgroundColor(PrUiBuilder* builder, PrColor color) {
    prUiBuilderOp(builder, prUiOpBackgroundColor(color));
}
static inline void prUiBuilderBackgroundLayer(PrUiBuilder* builder) {
    prUiBuilderOp(builder, prUiOpBackgroundLayer());
}
static inline void prUiBuilderBackgroundImage(PrUiBuilder* builder, const PrTextureSource* image) {
    prUiBuilderOp(builder, prUiOpBackgroundImage(image));
}
static inline void prUiBuilderBackgroundGradient(PrUiBuilder* builder, PrLayoutGradientKind kind, float degrees,
        bool repeating) {
    prUiBuilderOp(builder, prUiOpBackgroundGradient(kind, degrees, repeating));
}
static inline void prUiBuilderBackgroundGradientToCorner(PrUiBuilder* builder, PrLayoutGradientCorner corner,
        bool repeating) {
    prUiBuilderOp(builder, prUiOpBackgroundGradientToCorner(corner, repeating));
}
static inline void prUiBuilderBackgroundAttachment(PrUiBuilder* builder, PrLayoutBackgroundAttachment attachment) {
    prUiBuilderOp(builder, prUiOpBackgroundAttachment(attachment));
}
static inline void prUiBuilderBackgroundClip(PrUiBuilder* builder, PrLayoutBackgroundClip clip) {
    prUiBuilderOp(builder, prUiOpBackgroundClip(clip));
}
static inline void prUiBuilderBackgroundOrigin(PrUiBuilder* builder, PrLayoutVisualBox origin) {
    prUiBuilderOp(builder, prUiOpBackgroundOrigin(origin));
}
static inline void prUiBuilderBackgroundPosition(PrUiBuilder* builder, PrLayoutLength x, PrLayoutLength y) {
    prUiBuilderOp(builder, prUiOpBackgroundPosition(x, y));
}
static inline void prUiBuilderBackgroundRepeat(PrUiBuilder* builder, PrLayoutBackgroundRepeat x,
        PrLayoutBackgroundRepeat y) {
    prUiBuilderOp(builder, prUiOpBackgroundRepeat(x, y));
}
static inline void prUiBuilderBackgroundSize(PrUiBuilder* builder, PrLayoutBackgroundSize size, PrLayoutLength x,
        PrLayoutLength y) {
    prUiBuilderOp(builder, prUiOpBackgroundSize(size, x, y));
}
static inline void prUiBuilderBackgroundBlend(PrUiBuilder* builder, PrDrawBlendMode mode) {
    prUiBuilderOp(builder, prUiOpBackgroundBlend(mode));
}

// ---------------------------------------------------------------------------------------------------------------------
// Gradients
//
// The stops, hints, color mixing, shape and center of the gradient of a layer: the background's layer or the mask's
// that the ops describe, as `target` says. A stop or a hint applies to a gradient that an op before it started, and the
// others to the layer's gradient wherever they stand among its ops. A gradient has at most kPrUiMaxGradientStops stops
// and hints.

// The layers that a gradient op applies to.
enum {
    PrUiGradientTarget_Background,
    PrUiGradientTarget_Mask,
};
typedef uint8_t PrUiGradientTarget;

// The most stops and hints of a gradient.
enum { kPrUiMaxGradientStops = 16 };

// The modifier of a gradient stop at `position`, from 0 to 1, or of one without a position, of `target`'s gradient.
static inline uint16_t prUiOpStopModifier(PrUiGradientTarget target, float position) {
    uint32_t place = 0x7fff;
    if (position >= 0) {
        float clamped = position < 1 ? position : 1;
        place = (uint32_t)(clamped * 10000 + 0.5f);
    }
    return (uint16_t)(place | ((uint32_t)target << 15));
}

// A color stop: its color, and its place along the gradient from 0 to 1, or below 0 for where CSS places a stop without
// a position, evenly between the stops around it. A hint between two stops: the place from 0 to 1 at which their colors
// mix half and half (css-images-4/#color-transition-hint).
static inline PrUiOp prUiOpGradientStop(PrUiGradientTarget target, PrColor color, float position) {
    return prUiOpFromColor(PrUiOpCode_GradientStop, color, prUiOpStopModifier(target, position));
}
static inline PrUiOp prUiOpGradientHint(PrUiGradientTarget target, float position) {
    return prUiOpFromFloat(PrUiOpCode_GradientHint, position, target);
}

// The space that the colors mix in, Oklab without the op, and the way that hues go around in a polar space.
static inline PrUiOp prUiOpGradientInterpolation(PrUiGradientTarget target, PrColorSpace space, PrColorHueMethod hue) {
    return prUiOpFromWords(PrUiOpCode_GradientInterpolation, space, hue, target);
}

// A radial gradient's ending shape and how it is sized, a farthest-corner ellipse without the op, and its radii, which
// size it (PrLayoutRadialExtent_Radii), where a circle reads `x`; and the center of a radial or conic gradient, the
// box's center without the op.
static inline PrUiOp prUiOpGradientShape(PrUiGradientTarget target, PrLayoutRadialShape shape, PrLayoutRadialExtent extent) {
    return prUiOpFromWords(PrUiOpCode_GradientShape, shape, extent, target);
}
static inline PrUiOp prUiOpGradientRadii(PrUiGradientTarget target, PrLayoutLength x, PrLayoutLength y) {
    return prUiOpFromLengths(PrUiOpCode_GradientRadii, x, y, target);
}
static inline PrUiOp prUiOpGradientCenter(PrUiGradientTarget target, PrLayoutLength x, PrLayoutLength y) {
    return prUiOpFromLengths(PrUiOpCode_GradientCenter, x, y, target);
}

// Append the ops above to the open element's style.
static inline void prUiBuilderGradientStop(PrUiBuilder* builder, PrUiGradientTarget target, PrColor color,
        float position) {
    prUiBuilderOp(builder, prUiOpGradientStop(target, color, position));
}
static inline void prUiBuilderGradientHint(PrUiBuilder* builder, PrUiGradientTarget target, float position) {
    prUiBuilderOp(builder, prUiOpGradientHint(target, position));
}
static inline void prUiBuilderGradientInterpolation(PrUiBuilder* builder, PrUiGradientTarget target,
        PrColorSpace space, PrColorHueMethod hue) {
    prUiBuilderOp(builder, prUiOpGradientInterpolation(target, space, hue));
}
static inline void prUiBuilderGradientShape(PrUiBuilder* builder, PrUiGradientTarget target, PrLayoutRadialShape shape,
        PrLayoutRadialExtent extent) {
    prUiBuilderOp(builder, prUiOpGradientShape(target, shape, extent));
}
static inline void prUiBuilderGradientRadii(PrUiBuilder* builder, PrUiGradientTarget target, PrLayoutLength x,
        PrLayoutLength y) {
    prUiBuilderOp(builder, prUiOpGradientRadii(target, x, y));
}
static inline void prUiBuilderGradientCenter(PrUiBuilder* builder, PrUiGradientTarget target, PrLayoutLength x,
        PrLayoutLength y) {
    prUiBuilderOp(builder, prUiOpGradientCenter(target, x, y));
}

// ---------------------------------------------------------------------------------------------------------------------
// Borders

// Corner radii in px on the corners of `corners`; and borders on the sides of `sides`: `width` px wide, solid unless
// their style says otherwise, in their color, or in the current text color without one.
static inline PrUiOp prUiOpBorderRadius(PrUiCornerFlags corners, float radius) {
    return prUiOpFromFloat(PrUiOpCode_BorderRadius, radius, corners);
}

// The shape of the corners of `corners` within their radii: K of superellipse(K) (css-borders-4/#corner-shape), 1 for
// round, 2 for a squircle, 0 for a bevel, and infinite for square.
static inline PrUiOp prUiOpCornerShape(PrUiCornerFlags corners, float k) {
    return prUiOpFromFloat(PrUiOpCode_CornerShape, k, corners);
}
static inline PrUiOp prUiOpBorderWidth(PrUiSideFlags sides, float width) {
    return prUiOpFromFloat(PrUiOpCode_BorderWidth, width, sides);
}
static inline PrUiOp prUiOpBorderColor(PrUiSideFlags sides, PrColor color) {
    return prUiOpFromColor(PrUiOpCode_BorderColor, color, sides);
}
static inline PrUiOp prUiOpBorderStyle(PrUiSideFlags sides, PrDrawBorderStyle style) {
    return prUiOpFromValue(PrUiOpCode_BorderStyle, style, sides);
}

// Borders between the element's children: each child that the builder creates under the element after its first takes a
// border `width` px wide on its inline start or on its top, in the divide's color and style, before the ops of its own
// style, which override them.
static inline PrUiOp prUiOpDivideX(float width) {
    return prUiOpFromFloat(PrUiOpCode_DivideX, width, 0);
}
static inline PrUiOp prUiOpDivideY(float width) {
    return prUiOpFromFloat(PrUiOpCode_DivideY, width, 0);
}
static inline PrUiOp prUiOpDivideColor(PrColor color) {
    return prUiOpFromColor(PrUiOpCode_DivideColor, color, 0);
}
static inline PrUiOp prUiOpDivideStyle(PrDrawBorderStyle style) {
    return prUiOpFromValue(PrUiOpCode_DivideStyle, style, 0);
}

// An outline `width` px wide, `offset` px outside the border, which takes no room; its color, which is the text's
// without one; and its style, solid without one.
static inline PrUiOp prUiOpOutline(float width, float offset) {
    return prUiOpFromFloats(PrUiOpCode_OutlineWidth, width, offset, 0);
}
static inline PrUiOp prUiOpOutlineColor(PrColor color) {
    return prUiOpFromColor(PrUiOpCode_OutlineColor, color, 0);
}
static inline PrUiOp prUiOpOutlineStyle(PrDrawBorderStyle style) {
    return prUiOpFromValue(PrUiOpCode_OutlineStyle, style, 0);
}

// Append the ops above to the open element's style.
static inline void prUiBuilderBorderRadius(PrUiBuilder* builder, PrUiCornerFlags corners, float radius) {
    prUiBuilderOp(builder, prUiOpBorderRadius(corners, radius));
}
static inline void prUiBuilderCornerShape(PrUiBuilder* builder, PrUiCornerFlags corners, float k) {
    prUiBuilderOp(builder, prUiOpCornerShape(corners, k));
}
static inline void prUiBuilderBorderWidth(PrUiBuilder* builder, PrUiSideFlags sides, float width) {
    prUiBuilderOp(builder, prUiOpBorderWidth(sides, width));
}
static inline void prUiBuilderBorderColor(PrUiBuilder* builder, PrUiSideFlags sides, PrColor color) {
    prUiBuilderOp(builder, prUiOpBorderColor(sides, color));
}
static inline void prUiBuilderBorderStyle(PrUiBuilder* builder, PrUiSideFlags sides, PrDrawBorderStyle style) {
    prUiBuilderOp(builder, prUiOpBorderStyle(sides, style));
}
static inline void prUiBuilderDivideX(PrUiBuilder* builder, float width) {
    prUiBuilderOp(builder, prUiOpDivideX(width));
}
static inline void prUiBuilderDivideY(PrUiBuilder* builder, float width) {
    prUiBuilderOp(builder, prUiOpDivideY(width));
}
static inline void prUiBuilderDivideColor(PrUiBuilder* builder, PrColor color) {
    prUiBuilderOp(builder, prUiOpDivideColor(color));
}
static inline void prUiBuilderDivideStyle(PrUiBuilder* builder, PrDrawBorderStyle style) {
    prUiBuilderOp(builder, prUiOpDivideStyle(style));
}
static inline void prUiBuilderOutline(PrUiBuilder* builder, float width, float offset) {
    prUiBuilderOp(builder, prUiOpOutline(width, offset));
}
static inline void prUiBuilderOutlineColor(PrUiBuilder* builder, PrColor color) {
    prUiBuilderOp(builder, prUiOpOutlineColor(color));
}
static inline void prUiBuilderOutlineStyle(PrUiBuilder* builder, PrDrawBorderStyle style) {
    prUiBuilderOp(builder, prUiOpOutlineStyle(style));
}

// ---------------------------------------------------------------------------------------------------------------------
// Effects

// A box shadow, after the shadows that the style already has, which draw above it: an outer shadow cast by the border
// box, or an inset one inside the padding box, offset by `offset` px, blurred by `blur` px and grown by `spread` px. A
// shadow is these three ops in order.
static inline PrUiOp prUiOpShadowOffset(PrVec2 offset, bool inset) {
    return prUiOpFromFloats(PrUiOpCode_ShadowOffset, offset.x, offset.y, (uint16_t)inset);
}
static inline PrUiOp prUiOpShadowBlur(float blur, float spread) {
    return prUiOpFromFloats(PrUiOpCode_ShadowBlur, blur, spread, 0);
}
static inline PrUiOp prUiOpShadowColor(PrColor color) {
    return prUiOpFromColor(PrUiOpCode_ShadowColor, color, 0);
}

// A shadow of the element's text, after the text shadows that the style already has, offset by `offset` px and blurred
// by `blur` px. A text shadow is these three ops in order. Its descendants inherit it.
static inline PrUiOp prUiOpTextShadowOffset(PrVec2 offset) {
    return prUiOpFromFloats(PrUiOpCode_TextShadowOffset, offset.x, offset.y, 0);
}
static inline PrUiOp prUiOpTextShadowBlur(float blur) {
    return prUiOpFromFloat(PrUiOpCode_TextShadowBlur, blur, 0);
}
static inline PrUiOp prUiOpTextShadowColor(PrColor color) {
    return prUiOpFromColor(PrUiOpCode_TextShadowColor, color, 0);
}

// The element's opacity, and how it, as one picture, blends with what lies beneath it, as mix-blend-mode does
// (compositing-1/#mix-blend-mode), where `composite` is source-over, or plus-lighter, which adds its light to what is
// beneath.
static inline PrUiOp prUiOpOpacity(float opacity) {
    return prUiOpFromFloat(PrUiOpCode_Opacity, opacity, 0);
}
static inline PrUiOp prUiOpMixBlend(PrDrawBlendMode mode, PrDrawComposite composite) {
    return prUiOpFromValue(PrUiOpCode_MixBlend, mode, (uint16_t)composite);
}

// A mask over the element and what it holds, in layers as a background's are, from the top down: each an image,
// retained as a background's is, or a gradient through the stops that follow it (Gradients), whose alpha, or luminance
// in that mode, shows the element; placed, repeated and sized in the border box as a background's layer is, unless its
// origin says otherwise; clipped to the border box, unless its clip says otherwise; and composited onto the layers
// beneath it by adding to them, unless its operator says otherwise (css-masking-1/#the-mask-composite).
static inline PrUiOp prUiOpMaskLayer(void) {
    return prUiOpFromValue(PrUiOpCode_MaskLayer, 0, 0);
}
static inline PrUiOp prUiOpMaskImage(const PrTextureSource* image) {
    return prUiOpFromPointer(PrUiOpCode_MaskImage, image, 0);
}
static inline PrUiOp prUiOpMaskGradient(PrLayoutGradientKind kind, float degrees, bool repeating) {
    return prUiOpFromFloat(PrUiOpCode_MaskGradient, degrees,
        prUiOpGradientModifier(kind, repeating, PrLayoutGradientCorner_None));
}
static inline PrUiOp prUiOpMaskGradientToCorner(PrLayoutGradientCorner corner, bool repeating) {
    return prUiOpFromFloat(PrUiOpCode_MaskGradient, 0, prUiOpGradientModifier(PrLayoutGradientKind_Linear, repeating, corner));
}
static inline PrUiOp prUiOpMaskMode(PrLayoutMaskMode mode) {
    return prUiOpFromValue(PrUiOpCode_MaskMode, mode, 0);
}
static inline PrUiOp prUiOpMaskComposite(PrDrawComposite composite) {
    return prUiOpFromValue(PrUiOpCode_MaskComposite, composite, 0);
}
static inline PrUiOp prUiOpMaskOrigin(PrLayoutVisualBox origin) {
    return prUiOpFromValue(PrUiOpCode_MaskOrigin, origin, 0);
}

// What a mask layer masks within: a box, or no box, which leaves its painting area unclipped.
static inline PrUiOp prUiOpMaskClip(PrLayoutVisualBox clip) {
    return prUiOpFromValue(PrUiOpCode_MaskClip, clip, 0);
}
static inline PrUiOp prUiOpMaskNoClip(void) {
    return prUiOpFromValue(PrUiOpCode_MaskClip, 0, 1);
}
static inline PrUiOp prUiOpMaskPosition(PrLayoutLength x, PrLayoutLength y) {
    return prUiOpFromLengths(PrUiOpCode_MaskPosition, x, y, 0);
}
static inline PrUiOp prUiOpMaskRepeat(PrLayoutBackgroundRepeat x, PrLayoutBackgroundRepeat y) {
    return prUiOpFromWords(PrUiOpCode_MaskRepeat, x, y, 0);
}
static inline PrUiOp prUiOpMaskSize(PrLayoutBackgroundSize size, PrLayoutLength x, PrLayoutLength y) {
    return prUiOpFromLengths(PrUiOpCode_MaskSize, x, y, size);
}

// Append the ops above to the open element's style.
static inline void prUiBuilderShadowOffset(PrUiBuilder* builder, PrVec2 offset, bool inset) {
    prUiBuilderOp(builder, prUiOpShadowOffset(offset, inset));
}
static inline void prUiBuilderShadowBlur(PrUiBuilder* builder, float blur, float spread) {
    prUiBuilderOp(builder, prUiOpShadowBlur(blur, spread));
}
static inline void prUiBuilderShadowColor(PrUiBuilder* builder, PrColor color) {
    prUiBuilderOp(builder, prUiOpShadowColor(color));
}
static inline void prUiBuilderTextShadowOffset(PrUiBuilder* builder, PrVec2 offset) {
    prUiBuilderOp(builder, prUiOpTextShadowOffset(offset));
}
static inline void prUiBuilderTextShadowBlur(PrUiBuilder* builder, float blur) {
    prUiBuilderOp(builder, prUiOpTextShadowBlur(blur));
}
static inline void prUiBuilderTextShadowColor(PrUiBuilder* builder, PrColor color) {
    prUiBuilderOp(builder, prUiOpTextShadowColor(color));
}
static inline void prUiBuilderOpacity(PrUiBuilder* builder, float opacity) {
    prUiBuilderOp(builder, prUiOpOpacity(opacity));
}
static inline void prUiBuilderMixBlend(PrUiBuilder* builder, PrDrawBlendMode mode, PrDrawComposite composite) {
    prUiBuilderOp(builder, prUiOpMixBlend(mode, composite));
}
static inline void prUiBuilderMaskLayer(PrUiBuilder* builder) {
    prUiBuilderOp(builder, prUiOpMaskLayer());
}
static inline void prUiBuilderMaskImage(PrUiBuilder* builder, const PrTextureSource* image) {
    prUiBuilderOp(builder, prUiOpMaskImage(image));
}
static inline void prUiBuilderMaskGradient(PrUiBuilder* builder, PrLayoutGradientKind kind, float degrees,
        bool repeating) {
    prUiBuilderOp(builder, prUiOpMaskGradient(kind, degrees, repeating));
}
static inline void prUiBuilderMaskGradientToCorner(PrUiBuilder* builder, PrLayoutGradientCorner corner, bool repeating) {
    prUiBuilderOp(builder, prUiOpMaskGradientToCorner(corner, repeating));
}
static inline void prUiBuilderMaskMode(PrUiBuilder* builder, PrLayoutMaskMode mode) {
    prUiBuilderOp(builder, prUiOpMaskMode(mode));
}
static inline void prUiBuilderMaskComposite(PrUiBuilder* builder, PrDrawComposite composite) {
    prUiBuilderOp(builder, prUiOpMaskComposite(composite));
}
static inline void prUiBuilderMaskOrigin(PrUiBuilder* builder, PrLayoutVisualBox origin) {
    prUiBuilderOp(builder, prUiOpMaskOrigin(origin));
}
static inline void prUiBuilderMaskClip(PrUiBuilder* builder, PrLayoutVisualBox clip) {
    prUiBuilderOp(builder, prUiOpMaskClip(clip));
}
static inline void prUiBuilderMaskNoClip(PrUiBuilder* builder) {
    prUiBuilderOp(builder, prUiOpMaskNoClip());
}
static inline void prUiBuilderMaskPosition(PrUiBuilder* builder, PrLayoutLength x, PrLayoutLength y) {
    prUiBuilderOp(builder, prUiOpMaskPosition(x, y));
}
static inline void prUiBuilderMaskRepeat(PrUiBuilder* builder, PrLayoutBackgroundRepeat x, PrLayoutBackgroundRepeat y) {
    prUiBuilderOp(builder, prUiOpMaskRepeat(x, y));
}
static inline void prUiBuilderMaskSize(PrUiBuilder* builder, PrLayoutBackgroundSize size, PrLayoutLength x,
        PrLayoutLength y) {
    prUiBuilderOp(builder, prUiOpMaskSize(size, x, y));
}

// A box shadow, as its three ops make it.
static inline void prUiBuilderBoxShadow(PrUiBuilder* builder, PrVec2 offset, float blur, float spread, PrColor color,
        bool inset) {
    prUiBuilderOp(builder, prUiOpShadowOffset(offset, inset));
    prUiBuilderOp(builder, prUiOpShadowBlur(blur, spread));
    prUiBuilderOp(builder, prUiOpShadowColor(color));
}

// ---------------------------------------------------------------------------------------------------------------------
// Filters
//
// CSS's filter functions, which filter the element and what it holds as one picture (filter-effects-1/#FilterProperty),
// and the same functions over what shows behind the element (filter-effects-2/#BackdropFilterProperty), as frosted
// glass. Each sets its own amount, and they apply in a fixed order: blur, brightness, contrast, grayscale, hue-rotate,
// invert, saturate, sepia and drop-shadow on the element, and blur, brightness, contrast, grayscale, hue-rotate,
// invert, opacity, saturate and sepia behind it.
//
// A blur's amount is its standard deviation in px. An amount of 1 leaves the picture as it is for brightness, contrast,
// opacity and saturate, and 0 does for grayscale, invert and sepia, whose amount is how far toward their full effect
// they go. hue-rotate turns the hue by `degrees`. A drop shadow is the shadow of the picture's alpha, offset by
// `offset` px and blurred by a standard deviation of `blur` px, in its color: these three ops in order.
static inline PrUiOp prUiOpBlur(float px) {
    return prUiOpFromFloat(PrUiOpCode_Blur, px, 0);
}
static inline PrUiOp prUiOpBrightness(float amount) {
    return prUiOpFromFloat(PrUiOpCode_Brightness, amount, 0);
}
static inline PrUiOp prUiOpContrast(float amount) {
    return prUiOpFromFloat(PrUiOpCode_Contrast, amount, 0);
}
static inline PrUiOp prUiOpDropShadowOffset(PrVec2 offset) {
    return prUiOpFromFloats(PrUiOpCode_DropShadowOffset, offset.x, offset.y, 0);
}
static inline PrUiOp prUiOpDropShadowBlur(float blur) {
    return prUiOpFromFloat(PrUiOpCode_DropShadowBlur, blur, 0);
}
static inline PrUiOp prUiOpDropShadowColor(PrColor color) {
    return prUiOpFromColor(PrUiOpCode_DropShadowColor, color, 0);
}
static inline PrUiOp prUiOpGrayscale(float amount) {
    return prUiOpFromFloat(PrUiOpCode_Grayscale, amount, 0);
}
static inline PrUiOp prUiOpHueRotate(float degrees) {
    return prUiOpFromFloat(PrUiOpCode_HueRotate, degrees, 0);
}
static inline PrUiOp prUiOpInvert(float amount) {
    return prUiOpFromFloat(PrUiOpCode_Invert, amount, 0);
}
static inline PrUiOp prUiOpSaturate(float amount) {
    return prUiOpFromFloat(PrUiOpCode_Saturate, amount, 0);
}
static inline PrUiOp prUiOpSepia(float amount) {
    return prUiOpFromFloat(PrUiOpCode_Sepia, amount, 0);
}
static inline PrUiOp prUiOpBackdropBlur(float px) {
    return prUiOpFromFloat(PrUiOpCode_BackdropBlur, px, 0);
}
static inline PrUiOp prUiOpBackdropBrightness(float amount) {
    return prUiOpFromFloat(PrUiOpCode_BackdropBrightness, amount, 0);
}
static inline PrUiOp prUiOpBackdropContrast(float amount) {
    return prUiOpFromFloat(PrUiOpCode_BackdropContrast, amount, 0);
}
static inline PrUiOp prUiOpBackdropGrayscale(float amount) {
    return prUiOpFromFloat(PrUiOpCode_BackdropGrayscale, amount, 0);
}
static inline PrUiOp prUiOpBackdropHueRotate(float degrees) {
    return prUiOpFromFloat(PrUiOpCode_BackdropHueRotate, degrees, 0);
}
static inline PrUiOp prUiOpBackdropInvert(float amount) {
    return prUiOpFromFloat(PrUiOpCode_BackdropInvert, amount, 0);
}
static inline PrUiOp prUiOpBackdropOpacity(float amount) {
    return prUiOpFromFloat(PrUiOpCode_BackdropOpacity, amount, 0);
}
static inline PrUiOp prUiOpBackdropSaturate(float amount) {
    return prUiOpFromFloat(PrUiOpCode_BackdropSaturate, amount, 0);
}
static inline PrUiOp prUiOpBackdropSepia(float amount) {
    return prUiOpFromFloat(PrUiOpCode_BackdropSepia, amount, 0);
}

// Append the ops above to the open element's style.
static inline void prUiBuilderBlur(PrUiBuilder* builder, float px) {
    prUiBuilderOp(builder, prUiOpBlur(px));
}
static inline void prUiBuilderBrightness(PrUiBuilder* builder, float amount) {
    prUiBuilderOp(builder, prUiOpBrightness(amount));
}
static inline void prUiBuilderContrast(PrUiBuilder* builder, float amount) {
    prUiBuilderOp(builder, prUiOpContrast(amount));
}
static inline void prUiBuilderDropShadow(PrUiBuilder* builder, PrVec2 offset, float blur, PrColor color) {
    prUiBuilderOp(builder, prUiOpDropShadowOffset(offset));
    prUiBuilderOp(builder, prUiOpDropShadowBlur(blur));
    prUiBuilderOp(builder, prUiOpDropShadowColor(color));
}
static inline void prUiBuilderGrayscale(PrUiBuilder* builder, float amount) {
    prUiBuilderOp(builder, prUiOpGrayscale(amount));
}
static inline void prUiBuilderHueRotate(PrUiBuilder* builder, float degrees) {
    prUiBuilderOp(builder, prUiOpHueRotate(degrees));
}
static inline void prUiBuilderInvert(PrUiBuilder* builder, float amount) {
    prUiBuilderOp(builder, prUiOpInvert(amount));
}
static inline void prUiBuilderSaturate(PrUiBuilder* builder, float amount) {
    prUiBuilderOp(builder, prUiOpSaturate(amount));
}
static inline void prUiBuilderSepia(PrUiBuilder* builder, float amount) {
    prUiBuilderOp(builder, prUiOpSepia(amount));
}
static inline void prUiBuilderBackdropBlur(PrUiBuilder* builder, float px) {
    prUiBuilderOp(builder, prUiOpBackdropBlur(px));
}
static inline void prUiBuilderBackdropBrightness(PrUiBuilder* builder, float amount) {
    prUiBuilderOp(builder, prUiOpBackdropBrightness(amount));
}
static inline void prUiBuilderBackdropContrast(PrUiBuilder* builder, float amount) {
    prUiBuilderOp(builder, prUiOpBackdropContrast(amount));
}
static inline void prUiBuilderBackdropGrayscale(PrUiBuilder* builder, float amount) {
    prUiBuilderOp(builder, prUiOpBackdropGrayscale(amount));
}
static inline void prUiBuilderBackdropHueRotate(PrUiBuilder* builder, float degrees) {
    prUiBuilderOp(builder, prUiOpBackdropHueRotate(degrees));
}
static inline void prUiBuilderBackdropInvert(PrUiBuilder* builder, float amount) {
    prUiBuilderOp(builder, prUiOpBackdropInvert(amount));
}
static inline void prUiBuilderBackdropOpacity(PrUiBuilder* builder, float amount) {
    prUiBuilderOp(builder, prUiOpBackdropOpacity(amount));
}
static inline void prUiBuilderBackdropSaturate(PrUiBuilder* builder, float amount) {
    prUiBuilderOp(builder, prUiOpBackdropSaturate(amount));
}
static inline void prUiBuilderBackdropSepia(PrUiBuilder* builder, float amount) {
    prUiBuilderOp(builder, prUiOpBackdropSepia(amount));
}

// ---------------------------------------------------------------------------------------------------------------------
// Tables

// Whether a table's cells share their borders, the spacing between separate cells in px, how the table sizes its
// columns, and where its caption goes.
static inline PrUiOp prUiOpBorderCollapse(PrLayoutBorderCollapse collapse) {
    return prUiOpFromValue(PrUiOpCode_BorderCollapse, collapse, 0);
}
static inline PrUiOp prUiOpBorderSpacing(float x, float y) {
    return prUiOpFromFloats(PrUiOpCode_BorderSpacing, x, y, 0);
}
static inline PrUiOp prUiOpTableLayout(PrLayoutTableLayout layout) {
    return prUiOpFromValue(PrUiOpCode_TableLayout, layout, 0);
}
static inline PrUiOp prUiOpCaptionSide(PrLayoutCaptionSide side) {
    return prUiOpFromValue(PrUiOpCode_CaptionSide, side, 0);
}

// The columns that a table cell spans, from 1 through kPrLayoutTableMaxColumnSpan, and its rows, at most
// kPrLayoutTableMaxRowSpan, or 0 for the rest of its row group: what HTML's colspan and rowspan give a cell. A column
// or a column group takes the columns alone.
static inline PrUiOp prUiOpTableSpan(uint32_t columns, uint32_t rows) {
    return prUiOpFromWords(PrUiOpCode_TableSpan, columns, rows, 0);
}

// Whether a cell with no content draws its borders and background when the table's cells are separate. Its descendants
// inherit it.
static inline PrUiOp prUiOpEmptyCells(PrLayoutEmptyCells cells) {
    return prUiOpFromValue(PrUiOpCode_EmptyCells, cells, 0);
}

// Append the ops above to the open element's style.
static inline void prUiBuilderBorderCollapse(PrUiBuilder* builder, PrLayoutBorderCollapse collapse) {
    prUiBuilderOp(builder, prUiOpBorderCollapse(collapse));
}
static inline void prUiBuilderBorderSpacing(PrUiBuilder* builder, float x, float y) {
    prUiBuilderOp(builder, prUiOpBorderSpacing(x, y));
}
static inline void prUiBuilderTableLayout(PrUiBuilder* builder, PrLayoutTableLayout layout) {
    prUiBuilderOp(builder, prUiOpTableLayout(layout));
}
static inline void prUiBuilderCaptionSide(PrUiBuilder* builder, PrLayoutCaptionSide side) {
    prUiBuilderOp(builder, prUiOpCaptionSide(side));
}
static inline void prUiBuilderTableSpan(PrUiBuilder* builder, uint32_t columns, uint32_t rows) {
    prUiBuilderOp(builder, prUiOpTableSpan(columns, rows));
}
static inline void prUiBuilderEmptyCells(PrUiBuilder* builder, PrLayoutEmptyCells cells) {
    prUiBuilderOp(builder, prUiOpEmptyCells(cells));
}

// ---------------------------------------------------------------------------------------------------------------------
// Transitions and animation

// The properties that move to new values over a transition instead of at once: colors, opacity, shadows, transforms,
// filters, and the sizes, spacing, radii, border widths and flex factors, which the default leaves out. A length that
// changes kind, such as from px to auto, takes its new value at once.
enum {
    PrUiTransitionFlag_Colors = 1u << 0,
    PrUiTransitionFlag_Opacity = 1u << 1,
    PrUiTransitionFlag_Shadow = 1u << 2,
    PrUiTransitionFlag_Transform = 1u << 3,
    PrUiTransitionFlag_Filter = 1u << 4,
    PrUiTransitionFlag_Layout = 1u << 5,
    PrUiTransitionFlag_Default = PrUiTransitionFlag_Colors | PrUiTransitionFlag_Opacity | PrUiTransitionFlag_Shadow |
        PrUiTransitionFlag_Transform | PrUiTransitionFlag_Filter,
    PrUiTransitionFlag_All = PrUiTransitionFlag_Default | PrUiTransitionFlag_Layout,
};
typedef uint16_t PrUiTransitionFlags;

// The properties that transition, wherever the op stands in the style; how long a transition takes in milliseconds, 150
// without the op; its easing, cubic-bezier(0.4, 0, 0.2, 1) without the op; and how many milliseconds it waits before it
// starts.
static inline PrUiOp prUiOpTransitionProperty(PrUiTransitionFlags properties) {
    return prUiOpFromValue(PrUiOpCode_TransitionProperty, properties, 0);
}
static inline PrUiOp prUiOpTransitionDuration(float milliseconds) {
    return prUiOpFromFloat(PrUiOpCode_TransitionDuration, milliseconds, 0);
}
PrUiOp prUiOpTransitionEase(PrLayoutEasing easing);
static inline PrUiOp prUiOpTransitionDelay(float milliseconds) {
    return prUiOpFromFloat(PrUiOpCode_TransitionDelay, milliseconds, 0);
}

// Append the ops above to the open element's style.
static inline void prUiBuilderTransitionProperty(PrUiBuilder* builder, PrUiTransitionFlags properties) {
    prUiBuilderOp(builder, prUiOpTransitionProperty(properties));
}
static inline void prUiBuilderTransitionDuration(PrUiBuilder* builder, float milliseconds) {
    prUiBuilderOp(builder, prUiOpTransitionDuration(milliseconds));
}
static inline void prUiBuilderTransitionEase(PrUiBuilder* builder, PrLayoutEasing easing) {
    prUiBuilderOp(builder, prUiOpTransitionEase(easing));
}
static inline void prUiBuilderTransitionDelay(PrUiBuilder* builder, float milliseconds) {
    prUiBuilderOp(builder, prUiOpTransitionDelay(milliseconds));
}

// Animates an effect of the open element as the compositor plays it (prUiAnimate), and makes the element paint as a
// layer of its own, which the effect applies to.
void prUiBuilderAnimate(PrUiBuilder* builder, PrLayoutTrack track);

// Animations of the open element that repeat forever, as the compositor plays them (prUiBuilderAnimate), changing
// `frameRate` times a second, or with every frame for 0: spin turns it once a second; ping grows it to twice its size
// as it fades out, once a second; pulse fades it to half opacity and back every two seconds; and bounce drops it by a
// quarter of its height and back once a second. Each starts at zero on the context's timeline (prUiTimelineOrigin), so
// that the elements that run one animation run it together.
void prUiBuilderAnimateSpin(PrUiBuilder* builder, float frameRate);
void prUiBuilderAnimatePing(PrUiBuilder* builder, float frameRate);
void prUiBuilderAnimatePulse(PrUiBuilder* builder, float frameRate);
void prUiBuilderAnimateBounce(PrUiBuilder* builder, float frameRate);

// When an animation runs, from `start` on the clock of the round's time, with its other times in milliseconds, and how
// its iterations play: each from its start to its end, or, if they alternate, every other one back, eased along
// `easing`. `iterations` may be infinite.
typedef struct PrUiAnimation {
    PrClockTime start;
    double delay;
    double duration;
    double iterations;
    bool alternate;
    PrLayoutEasing easing;
} PrUiAnimation;

// An animation from `start`, of one iteration of 300 milliseconds, with no delay, on the curve that starts quickly and
// settles slowly (0.4, 0, 0.2, 1) that transitions take by default.
PrUiAnimation prUiAnimationDefault(PrClockTime start);

// Where an element is while it is away, which it animates in from (prUiBuilderAnimateIn) and out to
// (prUiBuilderAnimateOut): its opacity, its scale about its transform origin, and its translation along each axis, in
// px or a percentage of its own size.
typedef struct PrUiAway {
    float opacity;
    float scale;
    PrLayoutLength translateX;
    PrLayoutLength translateY;
} PrUiAway;

// Returns where an element is while away that animates nothing: full opacity, a scale of 1, and no translation.
PrUiAway prUiAwayNone(void);

// Animates the open element in from `from` to full opacity and no transform, or out from them to `to`, along
// `animation`, as the compositor plays it (prUiBuilderAnimate), so that the animation runs with no round. An element
// animating in is at `from` until the animation begins, and once it ends shows its style, with no track or layer of the
// animation's from the next build on. An element animating out holds where the animation ends until its build no longer
// makes it. While the animation plays, it gives the element the opacity and transform of each value of the away that
// differs from none, in place of its style's.
void prUiBuilderAnimateIn(PrUiBuilder* builder, PrUiAnimation animation, PrUiAway from);
void prUiBuilderAnimateOut(PrUiBuilder* builder, PrUiAnimation animation, PrUiAway to);

// ---------------------------------------------------------------------------------------------------------------------
// Transforms
//
// The element's transform about its origin, composed from separate ops: its translation, then its rotation, then its
// scale, as CSS's translate, rotate and scale properties apply, then its rotation about each axis and its skews, in
// that order, as the transform property applies them. Angles are in degrees. A translation along x or y may be a
// percentage of the element's size. The element still takes the pointer where it is drawn.

// Whether the element draws nothing while it faces away; the distance in px from the eye to the plane of the element's
// children, which projects their 3D transforms, and the point that they are seen from; whether the element's children
// share its 3D space, as transform-style: preserve-3d makes them, rather than flattening into it; and the box that the
// transform's percentages and its origin are relative to, the border box without one.
static inline PrUiOp prUiOpBackfaceHidden(bool hidden) {
    return prUiOpFromValue(PrUiOpCode_BackfaceHidden, (uint32_t)hidden, 0);
}
static inline PrUiOp prUiOpPerspective(float px) {
    return prUiOpFromFloat(PrUiOpCode_Perspective, px, 0);
}
static inline PrUiOp prUiOpPerspectiveOrigin(PrLayoutLength x, PrLayoutLength y) {
    return prUiOpFromLengths(PrUiOpCode_PerspectiveOrigin, x, y, 0);
}
static inline PrUiOp prUiOpTransformStyle3d(bool preserve) {
    return prUiOpFromValue(PrUiOpCode_TransformStyle, (uint32_t)preserve, 0);
}
static inline PrUiOp prUiOpTransformBox(PrLayoutTransformBox box) {
    return prUiOpFromValue(PrUiOpCode_TransformBox, box, 0);
}

// The rotation in the plane, which CSS's rotate property sets, and the rotations about each axis.
static inline PrUiOp prUiOpRotate(float degrees) {
    return prUiOpFromFloat(PrUiOpCode_Rotate, degrees, 0);
}
static inline PrUiOp prUiOpRotateX(float degrees) {
    return prUiOpFromFloat(PrUiOpCode_RotateX, degrees, 0);
}
static inline PrUiOp prUiOpRotateY(float degrees) {
    return prUiOpFromFloat(PrUiOpCode_RotateY, degrees, 0);
}
static inline PrUiOp prUiOpRotateZ(float degrees) {
    return prUiOpFromFloat(PrUiOpCode_RotateZ, degrees, 0);
}

// The scale along each axis, the skews along x and y, and the origin that the transform turns and scales about, the
// center without one.
static inline PrUiOp prUiOpScaleX(float factor) {
    return prUiOpFromFloat(PrUiOpCode_ScaleX, factor, 0);
}
static inline PrUiOp prUiOpScaleY(float factor) {
    return prUiOpFromFloat(PrUiOpCode_ScaleY, factor, 0);
}
static inline PrUiOp prUiOpScaleZ(float factor) {
    return prUiOpFromFloat(PrUiOpCode_ScaleZ, factor, 0);
}
static inline PrUiOp prUiOpSkewX(float degrees) {
    return prUiOpFromFloat(PrUiOpCode_SkewX, degrees, 0);
}
static inline PrUiOp prUiOpSkewY(float degrees) {
    return prUiOpFromFloat(PrUiOpCode_SkewY, degrees, 0);
}
static inline PrUiOp prUiOpTransformOrigin(PrLayoutLength x, PrLayoutLength y) {
    return prUiOpFromLengths(PrUiOpCode_TransformOrigin, x, y, 0);
}

// The translation along each axis: px or a percentage of the element's size along x and y, and px along z.
static inline PrUiOp prUiOpTranslateX(PrLayoutLength x) {
    return prUiOpFromValue(PrUiOpCode_TranslateX, x.bits, 0);
}
static inline PrUiOp prUiOpTranslateY(PrLayoutLength y) {
    return prUiOpFromValue(PrUiOpCode_TranslateY, y.bits, 0);
}
static inline PrUiOp prUiOpTranslateZ(float px) {
    return prUiOpFromFloat(PrUiOpCode_TranslateZ, px, 0);
}

// Append the ops above to the open element's style.
static inline void prUiBuilderBackfaceHidden(PrUiBuilder* builder, bool hidden) {
    prUiBuilderOp(builder, prUiOpBackfaceHidden(hidden));
}
static inline void prUiBuilderPerspective(PrUiBuilder* builder, float px) {
    prUiBuilderOp(builder, prUiOpPerspective(px));
}
static inline void prUiBuilderPerspectiveOrigin(PrUiBuilder* builder, PrLayoutLength x, PrLayoutLength y) {
    prUiBuilderOp(builder, prUiOpPerspectiveOrigin(x, y));
}
static inline void prUiBuilderTransformStyle3d(PrUiBuilder* builder, bool preserve) {
    prUiBuilderOp(builder, prUiOpTransformStyle3d(preserve));
}
static inline void prUiBuilderTransformBox(PrUiBuilder* builder, PrLayoutTransformBox box) {
    prUiBuilderOp(builder, prUiOpTransformBox(box));
}
static inline void prUiBuilderRotate(PrUiBuilder* builder, float degrees) {
    prUiBuilderOp(builder, prUiOpRotate(degrees));
}
static inline void prUiBuilderRotateX(PrUiBuilder* builder, float degrees) {
    prUiBuilderOp(builder, prUiOpRotateX(degrees));
}
static inline void prUiBuilderRotateY(PrUiBuilder* builder, float degrees) {
    prUiBuilderOp(builder, prUiOpRotateY(degrees));
}
static inline void prUiBuilderRotateZ(PrUiBuilder* builder, float degrees) {
    prUiBuilderOp(builder, prUiOpRotateZ(degrees));
}
static inline void prUiBuilderScaleX(PrUiBuilder* builder, float factor) {
    prUiBuilderOp(builder, prUiOpScaleX(factor));
}
static inline void prUiBuilderScaleY(PrUiBuilder* builder, float factor) {
    prUiBuilderOp(builder, prUiOpScaleY(factor));
}
static inline void prUiBuilderScaleZ(PrUiBuilder* builder, float factor) {
    prUiBuilderOp(builder, prUiOpScaleZ(factor));
}
static inline void prUiBuilderSkewX(PrUiBuilder* builder, float degrees) {
    prUiBuilderOp(builder, prUiOpSkewX(degrees));
}
static inline void prUiBuilderSkewY(PrUiBuilder* builder, float degrees) {
    prUiBuilderOp(builder, prUiOpSkewY(degrees));
}
static inline void prUiBuilderTransformOrigin(PrUiBuilder* builder, PrLayoutLength x, PrLayoutLength y) {
    prUiBuilderOp(builder, prUiOpTransformOrigin(x, y));
}
static inline void prUiBuilderTranslateX(PrUiBuilder* builder, PrLayoutLength x) {
    prUiBuilderOp(builder, prUiOpTranslateX(x));
}
static inline void prUiBuilderTranslateY(PrUiBuilder* builder, PrLayoutLength y) {
    prUiBuilderOp(builder, prUiOpTranslateY(y));
}
static inline void prUiBuilderTranslateZ(PrUiBuilder* builder, float px) {
    prUiBuilderOp(builder, prUiOpTranslateZ(px));
}

// ---------------------------------------------------------------------------------------------------------------------
// Interactivity

// Whether the pointer reaches the element, which its descendants inherit.
static inline PrUiOp prUiOpPointerEvents(PrLayoutPointerEvents events) {
    return prUiOpFromValue(PrUiOpCode_PointerEvents, events, 0);
}

// The cursor over the element and its descendants, unless one under the pointer sets another (prUiSetCursor).
static inline PrUiOp prUiOpCursor(PrAppCursor cursor) {
    return prUiOpFromValue(PrUiOpCode_Cursor, cursor, 0);
}

// The margin around the element that a scroll that brings it into view keeps, and the padding inside a scroll container
// that such a scroll keeps clear, on the sides of `sides`.
static inline PrUiOp prUiOpScrollMargin(PrUiSideFlags sides, PrLayoutLength length) {
    return prUiOpFromValue(PrUiOpCode_ScrollMargin, length.bits, sides);
}
static inline PrUiOp prUiOpScrollPadding(PrUiSideFlags sides, PrLayoutLength length) {
    return prUiOpFromValue(PrUiOpCode_ScrollPadding, length.bits, sides);
}

// Scroll snapping (css-scroll-snap-1): the axes of a scroll container that snap and how strictly, where a child's box
// snaps to the scrollport along each axis, and whether a scroll may pass over the child without stopping.
enum {
    PrUiSnapStrictness_None,
    PrUiSnapStrictness_Proximity,
    PrUiSnapStrictness_Mandatory,
};
typedef uint8_t PrUiSnapStrictness;
enum {
    PrUiSnapAlign_None,
    PrUiSnapAlign_Start,
    PrUiSnapAlign_End,
    PrUiSnapAlign_Center,
};
typedef uint8_t PrUiSnapAlign;
static inline PrUiOp prUiOpScrollSnapType(PrUiAxisFlags axes, PrUiSnapStrictness strictness) {
    return prUiOpFromValue(PrUiOpCode_ScrollSnapType, strictness, axes);
}
static inline PrUiOp prUiOpScrollSnapAlign(PrUiSnapAlign block, PrUiSnapAlign inlineAxis) {
    return prUiOpFromWords(PrUiOpCode_ScrollSnapAlign, block, inlineAxis, 0);
}
static inline PrUiOp prUiOpScrollSnapStop(bool always) {
    return prUiOpFromValue(PrUiOpCode_ScrollSnapStop, (uint32_t)always, 0);
}

// Whether a box and what it holds take part in choosing the content that holds still as the content of the scroll
// containers around it changes (PrLayoutOverflowAnchor), as a control that loads more content does not.
static inline PrUiOp prUiOpOverflowAnchor(PrLayoutOverflowAnchor anchor) {
    return prUiOpFromValue(PrUiOpCode_OverflowAnchor, anchor, 0);
}

// A scroll container's scrollbars: how wide they are, whether their room is kept while they do not show, and their
// colors, a thumb over a track. A container that sets no colors takes the light defaults.
static inline PrUiOp prUiOpScrollbarWidth(PrLayoutScrollbarWidth width) {
    return prUiOpFromValue(PrUiOpCode_ScrollbarWidth, width, 0);
}
static inline PrUiOp prUiOpScrollbarGutter(PrLayoutScrollbarGutter gutter) {
    return prUiOpFromValue(PrUiOpCode_ScrollbarGutter, gutter, 0);
}
static inline PrUiOp prUiOpScrollbarThumbColor(PrColor color) {
    return prUiOpFromColor(PrUiOpCode_ScrollbarThumbColor, color, 0);
}
static inline PrUiOp prUiOpScrollbarTrackColor(PrColor color) {
    return prUiOpFromColor(PrUiOpCode_ScrollbarTrackColor, color, 0);
}

// Whether the element paints as a layer of its own, as will-change of its transform or opacity makes it, so that a
// change of either composites it again rather than painting it again.
static inline PrUiOp prUiOpWillChange(bool layer) {
    return prUiOpFromValue(PrUiOpCode_WillChange, (uint32_t)layer, 0);
}

// What of the element's text the user may select (prUiSetUserSelect).
static inline PrUiOp prUiOpUserSelect(PrUiUserSelect select) {
    return prUiOpFromValue(PrUiOpCode_UserSelect, select, 0);
}

// The color of a text input's caret, white without one (prUiBuilderEdit), and of the background of the selected text of
// the element and its descendants, as prUiSetSelectionColor sets it.
static inline PrUiOp prUiOpCaretColor(PrColor color) {
    return prUiOpFromColor(PrUiOpCode_CaretColor, color, 0);
}
static inline PrUiOp prUiOpSelectionColor(PrColor color) {
    return prUiOpFromColor(PrUiOpCode_SelectionColor, color, 0);
}

// Append the ops above to the open element's style.
static inline void prUiBuilderPointerEvents(PrUiBuilder* builder, PrLayoutPointerEvents events) {
    prUiBuilderOp(builder, prUiOpPointerEvents(events));
}
static inline void prUiBuilderCursor(PrUiBuilder* builder, PrAppCursor cursor) {
    prUiBuilderOp(builder, prUiOpCursor(cursor));
}
static inline void prUiBuilderScrollMargin(PrUiBuilder* builder, PrUiSideFlags sides, PrLayoutLength length) {
    prUiBuilderOp(builder, prUiOpScrollMargin(sides, length));
}
static inline void prUiBuilderScrollPadding(PrUiBuilder* builder, PrUiSideFlags sides, PrLayoutLength length) {
    prUiBuilderOp(builder, prUiOpScrollPadding(sides, length));
}
static inline void prUiBuilderScrollSnapType(PrUiBuilder* builder, PrUiAxisFlags axes, PrUiSnapStrictness strictness) {
    prUiBuilderOp(builder, prUiOpScrollSnapType(axes, strictness));
}
static inline void prUiBuilderScrollSnapAlign(PrUiBuilder* builder, PrUiSnapAlign block, PrUiSnapAlign inlineAxis) {
    prUiBuilderOp(builder, prUiOpScrollSnapAlign(block, inlineAxis));
}
static inline void prUiBuilderScrollSnapStop(PrUiBuilder* builder, bool always) {
    prUiBuilderOp(builder, prUiOpScrollSnapStop(always));
}
static inline void prUiBuilderOverflowAnchor(PrUiBuilder* builder, PrLayoutOverflowAnchor anchor) {
    prUiBuilderOp(builder, prUiOpOverflowAnchor(anchor));
}
static inline void prUiBuilderScrollbarWidth(PrUiBuilder* builder, PrLayoutScrollbarWidth width) {
    prUiBuilderOp(builder, prUiOpScrollbarWidth(width));
}
static inline void prUiBuilderScrollbarGutter(PrUiBuilder* builder, PrLayoutScrollbarGutter gutter) {
    prUiBuilderOp(builder, prUiOpScrollbarGutter(gutter));
}
static inline void prUiBuilderScrollbarThumbColor(PrUiBuilder* builder, PrColor color) {
    prUiBuilderOp(builder, prUiOpScrollbarThumbColor(color));
}
static inline void prUiBuilderScrollbarTrackColor(PrUiBuilder* builder, PrColor color) {
    prUiBuilderOp(builder, prUiOpScrollbarTrackColor(color));
}
static inline void prUiBuilderWillChange(PrUiBuilder* builder, bool layer) {
    prUiBuilderOp(builder, prUiOpWillChange(layer));
}
static inline void prUiBuilderUserSelect(PrUiBuilder* builder, PrUiUserSelect select) {
    prUiBuilderOp(builder, prUiOpUserSelect(select));
}
static inline void prUiBuilderCaretColor(PrUiBuilder* builder, PrColor color) {
    prUiBuilderOp(builder, prUiOpCaretColor(color));
}
static inline void prUiBuilderSelectionColor(PrUiBuilder* builder, PrColor color) {
    prUiBuilderOp(builder, prUiOpSelectionColor(color));
}

// ---------------------------------------------------------------------------------------------------------------------
// Input
//
// Queries about a node are lib/ui's own (prUiActivated, prUiIsHovered, prUiDrag), on the node that a creation returned.
// These also style the element or set the flags that they need.

// Returns true if `node` was clicked in the round: a primary click, or Enter or Space while it has focus
// (prUiActivated). The element takes presses and focus.
static inline bool prUiBuilderClicked(PrUiBuilder* builder, PrLayoutNode node) {
    PrUi* ui = prUiBuilderUi(builder);
    prUiAddFlags(ui, node, PrUiFlag_Pressable | PrUiFlag_Focusable);
    return prUiActivated(ui, node);
}

// What a text input edits: the text, which the caller holds and passes in each round; how the input treats its text;
// and the kind of text, which chooses the on-screen keyboard (PrUiTextEditDesc). The element's style colors its caret
// and its selection (prUiOpCaretColor, prUiOpSelectionColor).
typedef struct PrUiBuilderEditDesc {
    PrStringView value;
    PrUiTextEditFlags flags;
    PrAppTextInputKind kind;
} PrUiBuilderEditDesc;

// An edit of `value`, of one line of plain text.
PrUiBuilderEditDesc prUiBuilderEditDescDefault(PrStringView value);

// Makes `node` a text input that edits the text of `desc`, after any content that it already has. Returns true if the
// round's input changed the text, and writes the new text to `changed` (prUiTextEdit). The element takes focus and
// presses, keeps the spaces of its text, keeps it on one line unless the edit is multiline, and shows the text cursor
// unless it is disabled. Like a text call, this completes the element's style, and its text inherits it.
bool prUiBuilderEdit(PrUiBuilder* builder, PrLayoutNode node, PrUiBuilderEditDesc desc, PrStringView* changed);

// ---------------------------------------------------------------------------------------------------------------------
// Memos
//
// A memo is a part of a build that a round keeps, unbuilt, while its inputs are unchanged (prUiMemo). The builder adds
// to a memo's inputs what its root inherits from its parent, the text and the space and divide rules of the parent's
// children, so a change of that builds it too, and keeps the style that its build gave the root, which a call on a kept
// root starts from.

// A memo's type: the build of its part from its inputs on its open root, writing what happened to the part to `result`
// if it is not null; and how inputs of `size` bytes compare, copy into storage of that size, and release a copy. Null
// members compare and copy bytes, and release nothing.
typedef struct PrUiBuilderMemoType {
    void (*build)(void* PR_NULLABLE context, PrUiBuilder* builder, PrLayoutNode root, const void* inputs,
        void* PR_NULLABLE result);
    bool (*PR_NULLABLE equal)(const void* a, const void* b, uint32_t size);
    void (*PR_NULLABLE copy)(void* to, const void* from, uint32_t size);
    void (*PR_NULLABLE destroy)(void* inputs);
} PrUiBuilderMemoType;

// A memo of a round: its type and the context that its build takes, which must outlive what the context keeps of it,
// its inputs of `size` bytes, the result that its build writes if it has one, and its root's key, or 0.
typedef struct PrUiBuilderMemoDesc {
    const PrUiBuilderMemoType* type;
    void* PR_NULLABLE context;
    const void* inputs;
    uint32_t size;
    void* PR_NULLABLE result;
    PrUiKey key;
} PrUiBuilderMemoDesc;

// Creates a memo's root under `parent`, and keeps its subtree as the last round built it or builds it. Returns the
// root. A kept memo had nothing happen to it, and leaves its result as the caller gave it.
PrLayoutNode prUiBuilderMemo(PrUiBuilder* builder, PrLayoutNode parent, PrUiBuilderMemoDesc desc);

// ---------------------------------------------------------------------------------------------------------------------
// Time

// The round's time. A kept memo's build does not run, so a memo whose part shows what the time decides holds that in
// its inputs, or says when it changes on a node of its part (prUiRequestMotionAt).
PrClockTime prUiBuilderTime(PrUiBuilder* builder);

// Returns the eased progress of `animation` at the round's time: 0 before it starts, rising to 1 over each iteration,
// and where its last iteration left it once it ends. `node` shows the animation: while the animation runs, or waits out
// its delay, the context has frames for it, and the build that owns the node builds again in each (prUiRequestMotion).
// An animation of an element's opacity and transform that the compositor plays (prUiBuilderAnimateIn) costs no build.
float prUiBuilderProgress(PrUiBuilder* builder, PrLayoutNode node, PrUiAnimation animation);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
