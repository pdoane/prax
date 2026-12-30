// Elements: nodes of the layout tree that a builder creates in immediate mode, each styled by a list of ops.

#include "pr/ui_builder.h"

#include "pr/alloc.h"
#include "pr/arena.h"
#include "pr/assert.h"
#include "pr/bit_cast.h"
#include "pr/count_of.h"
#include "pr/draw_list.h"
#include "pr/float.h"
#include "pr/layout_animation.h"
#include "pr/layout_query.h"
#include "pr/layout_unit.h"
#include "pr/mem.h"
#include "pr/min_max.h"
#include "pr/path_data.h"
#include "pr/raw_array.h"
#include "pr/text_font.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// What an element is: a block box, which its style may make a flex or grid container, an inline box, or a replaced box,
// which clips what it draws at its content box unless its style says otherwise, as HTML's replaced elements do.
enum : uint8_t {
    UiKind_Div,
    UiKind_Span,
    UiKind_Replaced,
};
typedef uint8_t UiKind;

// What an element created under another inherits: a font group and a color group.
struct Inherited {
    PrLayoutGroupIndex font;
    PrLayoutGroupIndex color;

    bool operator==(const Inherited&) const = default;
};

// What closing an element does for some styles alone, by the ops that ask for it.
enum : uint8_t {
    StyleNeed_Place = 1 << 0,       // an op applies at some places among the parent's children, or to the children
    StyleNeed_ChildRule = 1 << 1,   // an op spaces or divides the children, or applies to them
    StyleNeed_Transition = 1 << 2,
    StyleNeed_Context = 1 << 3,     // an op sets the context's state of the element (contextOf)
    StyleNeed_Scroll = 1 << 4,      // the element scrolls (contextOf)
    StyleNeed_Selection = 1 << 5,   // an op colors the element's selection
};
typedef uint8_t StyleNeeds;

// What a font that the resources made was made of: its size, weight, width, family as an index of the resources'
// families, slant, language, and the values of its variable axes, in the order that the style set them.
PR_NO_PADDING_BEGIN
struct UiFontKey {
    float size;
    float weight;
    float width;
    uint16_t family;
    uint8_t italic;
    uint8_t variationCount;
    PrLocale locale;
    PrFontVariation variations[kPrUiMaxFontVariations];
};
PR_NO_PADDING_END

// What a style asks of shaping, as the resources key the feature sets that they make: the capital and position forms,
// the kerning, the forms that may not be synthesized, the glyphs of numbers (kNumericFigureShift), and the features
// that the style sets, in the order that it set them. All zero asks for the shaper's defaults.
PR_NO_PADDING_BEGIN
struct UiFeatureKey {
    PrTextCaps caps;
    PrTextVariantPosition position;
    PrTextKerning kerning;
    PrTextSynthesisFlags noSynthesis;
    uint16_t numeric;
    uint16_t featureCount;
    struct Feature {
        uint32_t tag;
        uint32_t value;
    } features[kPrUiMaxFontFeatures];
};
PR_NO_PADDING_END

// A font that the resources made, which they hold a reference to.
struct UiFontEntry {
    UiFontKey key;
    PrTextFont* font;
};

// A feature set that the resources made (featuresFor).
struct UiFeatureEntry {
    UiFeatureKey key;
    PrTextFeatureSet* features;
};

// The fonts, families, features and paths that builders draw with. The families start with the default, the serif and
// the monospaced one, at indices 0, 1 and 2, and a family that a style names joins them on its first use.
struct UiResourcesState {
    PrFontSet* PR_NULLABLE set;
    RawArray<PrFontFamily> families;    // by family index, with their names in `names`
    Arena names;                        // keeps a name in place as `families` grows
    RawArray<UiFontEntry> made;
    RawArray<UiFeatureEntry> features;  // made on first use
    PrPathCache* paths;
    bool ownsPaths;
};

// The most ops that the builder gives a child for the space and the divide between it and the child before it: a margin
// and a border's width, color and style on each axis.
constexpr uint32_t kMaxChildOps = 8;

// The cursor or the selection of an element whose style sets none (UiBuilderState::Closed).
constexpr uint8_t kNotSet = 0xff;

// The rule of a parent that has none (UiBuilderState::Element).
constexpr uint32_t kNoRule = 0xffffffffu;

// A builder's state, after its head: its context and tree, its resources, and the text of an element that nothing above
// sets text for.
struct UiBuilderState : PrUiBuilderHead {
    PrUi* ui;
    PrLayoutTree* tree;
    UiResourcesState* PR_NULLABLE fonts;
    UiFontKey defaultKey;
    PrLayoutGroupIndex defaultFont;
    PrLayoutGroupIndex defaultColor;

    bool ending;                    // whether the end of the round's build is deferred (endBuild)

    // An element that a build closed, and what it closed with: the cursor and the selection that its ops set in the
    // context, or kNotSet; its ops as its build gave them, and those that applied to it at its place, the same ops
    // unless some apply at some places alone, both ranges of the build's ops; what the element inherited and what it
    // gives to those under it; its record; and its values that a transition moves, a range of the build's tweens.
    struct Closed {
        PrLayoutNode node;          // none once the element is open again
        UiKind kind;
        StyleNeeds needs;           // of the ops that applied
        PrAppCursor cursor;
        PrUiUserSelect select;
        uint32_t index;             // its place among its parent's children
        uint32_t first;
        uint32_t count;
        uint32_t placedFirst;
        uint32_t placedCount;
        uint32_t tweenFirst;
        uint32_t tweenCount;
        Inherited inherited;
        Inherited gives;
        PrLayoutStyleIndex record;
    };

    // A value of an element's style that a transition moves, by its key among the element's: where it moves from and
    // to, where it is, and when its target last changed. A value at rest has none.
    struct Tween {
        uint64_t key;
        float from;
        float target;
        float value;
        PrClockTime start;
    };

    // The elements that a build closed, and the ops and the tweens of their styles, one element's after another's. The
    // builder has two: the build in progress, which starts empty, and the one before it, which each element of the
    // round compares its style with. The tree holds the records of the one before until the round commits.
    struct Build {
        RawArray<Closed> closed;
        RawArray<PrUiOp> ops;
        RawArray<Tween> tweens;
    };
    Build now;
    Build last;

    // Of the open element (PrUiBuilderHead::open): its parent, what it inherits, and its parent's rule in `childRules`
    // for its children if that has ops that end their styles, or kNoRule; its place among its parent's children and
    // whether it is taken to be the last of them; and where its style starts in the build's ops, whose count takes in
    // its ops once it closes.
    PrLayoutNode openParent;
    Inherited openInherits;
    uint32_t openRule;
    UiKind openKind;
    bool openLast;
    uint32_t openIndex;
    uint32_t openFirst;

    // What the children of an element that the round closed take from its style: from its space and divide ops, the ops
    // that each child after the first starts its style with; and from its ops for its children (PrUiWhere_Children),
    // the ops in `tailOps` that each child ends its style with, where each applies.
    struct ChildRule {
        PrLayoutNode parent;
        uint32_t opCount;
        uint32_t tailFirst;
        uint32_t tailCount;
        PrUiOp ops[kMaxChildOps];
    };
    RawArray<ChildRule> childRules;
    RawArray<PrUiOp> tailOps;

    // What the builds hold of a node, by its slot. For an element: its places in the closed elements of the build in
    // progress and of the one before, or kArrayMissing. For a parent: the number of its children and the latest of
    // them; the last child that its children had when the builder last created them, which a child closes as the last
    // if it is; its rule in `childRules`, if it has one; and whether a child's style has ops for the last child, which
    // the build's end settles. `build` tells the round's entries from those of earlier rounds; `settling` holds the
    // slots of the parents to settle.
    struct Element {
        PrLayoutNode node;
        PrLayoutNode lastChild;
        PrLayoutNode previousLast;
        uint32_t build;
        uint32_t closed;
        uint32_t closedBefore;
        uint32_t childCount;
        uint32_t rule;
        bool settles;
    };
    RawArray<Element> elements;
    RawArray<uint32_t> settling;
    uint32_t build;

    RawArray<PrUiOp> tweened;       // scratch: the style of the element that closes, with the values that move

    // The round's path elements, whose content closing them sets, in the color that their style resolves to if they
    // draw in the current color, and the parts of their paths. The build's end empties them.
    struct PathElement {
        PrLayoutNode node;
        PrLayoutPath path;
        uint32_t firstPart;
        bool currentColor;
    };
    RawArray<PathElement> paths;
    RawArray<PrLayoutPathPart> pathParts;
};

namespace {

// The easing of a transition without an ease op.
constexpr PrLayoutEasing kTransitionEasing{
    .x1 = 0.4,
    .y1 = 0,
    .x2 = 0.2,
    .y2 = 1,
    .kind = PrLayoutEasingKind_CubicBezier,
};

// A filter function in the order that it applies, with the amount that leaves the picture as it is.
struct FilterOrder {
    PrLayoutFilterKind kind;
    float identity;
};

// The filters of an element, except its drop shadow, which applies after them.
constexpr FilterOrder kFilterOrder[] = {
    {PrLayoutFilterKind_Blur, 0},
    {PrLayoutFilterKind_Brightness, 1},
    {PrLayoutFilterKind_Contrast, 1},
    {PrLayoutFilterKind_Grayscale, 0},
    {PrLayoutFilterKind_HueRotate, 0},
    {PrLayoutFilterKind_Invert, 0},
    {PrLayoutFilterKind_Saturate, 1},
    {PrLayoutFilterKind_Sepia, 0},
};
constexpr uint32_t kFilterCount = uint32_t(countOf(kFilterOrder));

// The filters of what shows behind an element, in the order of their ops' codes, from PrUiOpCode_BackdropBlur.
constexpr FilterOrder kBackdropOrder[] = {
    {PrLayoutFilterKind_Blur, 0},
    {PrLayoutFilterKind_Brightness, 1},
    {PrLayoutFilterKind_Contrast, 1},
    {PrLayoutFilterKind_Grayscale, 0},
    {PrLayoutFilterKind_HueRotate, 0},
    {PrLayoutFilterKind_Invert, 0},
    {PrLayoutFilterKind_Opacity, 1},
    {PrLayoutFilterKind_Saturate, 1},
    {PrLayoutFilterKind_Sepia, 0},
};
constexpr uint32_t kBackdropCount = uint32_t(countOf(kBackdropOrder));
static_assert(PrUiOpCode_BackdropSepia - PrUiOpCode_BackdropBlur + 1 == kBackdropCount);

// Returns the place of an element's filter op among kFilterOrder, or kFilterCount for another op.
uint32_t filterSlot(PrUiOpCode code) {
    switch (code) {
        case PrUiOpCode_Blur: return 0;
        case PrUiOpCode_Brightness: return 1;
        case PrUiOpCode_Contrast: return 2;
        case PrUiOpCode_Grayscale: return 3;
        case PrUiOpCode_HueRotate: return 4;
        case PrUiOpCode_Invert: return 5;
        case PrUiOpCode_Saturate: return 6;
        case PrUiOpCode_Sepia: return 7;
        default: return kFilterCount;
    }
}

// Writes the filters of `amounts`, in the order of `order`, to `out`, leaving out those that leave the picture as it
// is, and returns their number.
uint32_t filtersOf(const FilterOrder* order, const float* amounts, uint32_t count, PrLayoutFilter* out) {
    uint32_t written = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (amounts[i] == order[i].identity)
            continue;
        float amount = amounts[i];
        if (order[i].kind == PrLayoutFilterKind_HueRotate)
            amount = prF32DegreesToRadians(amount);
        out[written++] = PrLayoutFilter{.kind = order[i].kind, .amount = amount};
    }
    return written;
}

// How the open element's style transitions: the properties that move, and how they move.
struct Transition {
    PrUiTransitionFlags properties;     // none for a style that does not transition
    float duration;                     // milliseconds
    float delay;                        // milliseconds
    PrLayoutEasing easing;
};

PrLayoutLength lengthOf(const PrUiOp& op) {
    return PrLayoutLength{op.a};
}
PrLayoutLength secondLengthOf(const PrUiOp& op) {
    return PrLayoutLength{op.b};
}
float floatOf(const PrUiOp& op) {
    return bitCast<float>(op.a);
}
float secondFloatOf(const PrUiOp& op) {
    return bitCast<float>(op.b);
}
const void* PR_NULLABLE pointerOf(const PrUiOp& op) {
    return reinterpret_cast<const void*>(uintptr_t(uint64_t(op.a) | (uint64_t(op.b) << 32)));
}

// Returns the display of a flex or grid container, `inside`, with the outside of `display`: inline-level if `display`
// is, and none if `display` makes no box (prUiOpDisplayInside).
PrLayoutDisplay displayInside(PrLayoutDisplay display, PrLayoutDisplay inside) {
    if (display == PrLayoutDisplay_None)
        return display;
    constexpr uint32_t kInlineLevel = 1u << PrLayoutDisplay_Inline | 1u << PrLayoutDisplay_InlineBlock |
        1u << PrLayoutDisplay_InlineFlex | 1u << PrLayoutDisplay_InlineGrid | 1u << PrLayoutDisplay_InlineTable |
        1u << PrLayoutDisplay_InlineMath;
    if ((kInlineLevel & 1u << display) == 0)
        return inside;
    return inside == PrLayoutDisplay_Grid ? PrLayoutDisplay_InlineGrid : PrLayoutDisplay_InlineFlex;
}

// Returns the grid line of a line op, its integer clamped as layout clamps it: a span of one track at least, and a line
// of no number and no name auto.
PrLayoutGridLine lineOf(const PrUiOp& op) {
    PrLayoutGridLine line{.name = op.a, .kind = PrLayoutGridLineKind(op.aux)};
    int32_t integer = bitCast<int32_t>(op.b);
    if (line.kind == PrLayoutGridLineKind_Span)
        line.integer = int16_t(clamp<int32_t>(integer, 1, kPrLayoutGridMaxLine));
    else if (line.kind == PrLayoutGridLineKind_Line)
        line.integer = int16_t(clamp<int32_t>(integer, -kPrLayoutGridMaxLine, kPrLayoutGridMaxLine));
    if (line.kind == PrLayoutGridLineKind_Line && line.integer == 0 && line.name == kPrLayoutNameNone)
        line.kind = PrLayoutGridLineKind_Auto;
    return line;
}
PrColor16 colorOf(const PrUiOp& op) {
    return bitCast<PrColor16>(uint64_t(op.a) | (uint64_t(op.b) << 32));
}
void setColor(PrUiOp& op, PrColor16 color) {
    uint64_t packed = bitCast<uint64_t>(color);
    op.a = uint32_t(packed);
    op.b = uint32_t(packed >> 32);
}

// A transition's easing packs its control points as signed fixed-point numbers, two to a word.
constexpr double kEaseScale = 10000;

uint32_t packEase(double first, double second) {
    auto fixed = [](double value) {
        double scaled = prF64Clamp(value * kEaseScale, INT16_MIN, INT16_MAX);
        return uint32_t(uint16_t(int16_t(scaled < 0 ? scaled - 0.5 : scaled + 0.5)));
    };
    return fixed(first) | (fixed(second) << 16);
}
double unpackEase(uint32_t word, uint32_t half) {
    return double(int16_t(uint16_t(word >> (half * 16)))) / kEaseScale;
}

// Returns the easing of a TransitionEase op.
PrLayoutEasing easingOf(const PrUiOp& op) {
    PrLayoutEasing easing{.kind = PrLayoutEasingKind(op.aux)};
    if (easing.kind == PrLayoutEasingKind_Steps) {
        easing.steps = op.a;
        easing.position = PrLayoutStepPosition(op.b);
    } else if (easing.kind == PrLayoutEasingKind_CubicBezier) {
        easing.x1 = unpackEase(op.a, 0);
        easing.y1 = unpackEase(op.a, 1);
        easing.x2 = unpackEase(op.b, 0);
        easing.y2 = unpackEase(op.b, 1);
    }
    return easing;
}

// Returns the physical sides of a style's sides, its start and end resolved by its direction.
uint32_t physicalSides(uint16_t sides, bool rtl) {
    uint32_t physical = sides & PrUiSideFlag_All;
    if (sides & PrUiSideFlag_Start)
        physical |= rtl ? PrUiSideFlag_Right : PrUiSideFlag_Left;
    if (sides & PrUiSideFlag_End)
        physical |= rtl ? PrUiSideFlag_Left : PrUiSideFlag_Right;
    return physical;
}

// Returns the physical corners of a style's corners, those named for the axes resolved by its direction: the block axis
// runs down, and the inline axis runs as the text does.
uint32_t physicalCorners(uint16_t corners, bool rtl) {
    uint32_t physical = corners & PrUiCornerFlag_All;
    uint32_t startStart = rtl ? PrUiCornerFlag_TopRight : PrUiCornerFlag_TopLeft;
    uint32_t startEnd = rtl ? PrUiCornerFlag_TopLeft : PrUiCornerFlag_TopRight;
    uint32_t endEnd = rtl ? PrUiCornerFlag_BottomLeft : PrUiCornerFlag_BottomRight;
    uint32_t endStart = rtl ? PrUiCornerFlag_BottomRight : PrUiCornerFlag_BottomLeft;
    if (corners & PrUiCornerFlag_StartStart)
        physical |= startStart;
    if (corners & PrUiCornerFlag_StartEnd)
        physical |= startEnd;
    if (corners & PrUiCornerFlag_EndEnd)
        physical |= endEnd;
    if (corners & PrUiCornerFlag_EndStart)
        physical |= endStart;
    return physical;
}

template <typename T>
void setSides(T* values, uint32_t sides, T value) {
    for (uint32_t side = 0; side < PrRectSide_Count; ++side) {
        if (sides & (1u << side))
            values[side] = value;
    }
}

// Returns the font that `key` names, which the builder's fonts make on its first use, or null with no fonts.
PrTextFont* PR_NULLABLE fontFor(UiBuilderState& b, const UiFontKey& key) {
    UiResourcesState* fonts = b.fonts;
    if (fonts == nullptr || fonts->set == nullptr)
        return nullptr;
    for (uint32_t i = 0; i < fonts->made.count; ++i) {
        if (prMemEquals(&fonts->made.data[i].key, &key, sizeof key))
            return fonts->made.data[i].font;
    }
    PrFontStyle style = prFontStyleDefault();
    style.size = key.size;
    style.weight = key.weight;
    style.width = key.width;
    if (key.italic)
        style.slope = PrFontSlope_Italic;
    const PrFontFamily& family = fonts->families.data[key.family < fonts->families.count ? key.family : 0];
    PrTextFontDesc desc{
        .set = fonts->set,
        .families = &family,
        .familyCount = 1,
        .style = style,
        .locale = key.locale,
        .variations = key.variations,
        .variationCount = key.variationCount,
    };
    PrTextFont* made = prTextFontCreate(&desc);
    fonts->made.push(UiFontEntry{.key = key, .font = made});
    return made;
}

// Returns what `font` was made of, or the builder's default if its fonts did not make it.
const UiFontKey& keyFor(const UiBuilderState& b, PrTextFont* PR_NULLABLE font) {
    for (uint32_t i = 0; b.fonts != nullptr && i < b.fonts->made.count; ++i) {
        if (b.fonts->made.data[i].font == font)
            return b.fonts->made.data[i].key;
    }
    return b.defaultKey;
}

// The glyphs of numbers that a style chooses, packed as UiFeatureKey::numeric's bits: ordinal markers, a slashed zero,
// then the figures' style, their spacing and fractions, two bits each.
constexpr uint32_t kNumericFigureShift = 2;
constexpr uint32_t kNumericSpacingShift = 4;
constexpr uint32_t kNumericFractionShift = 6;

// Returns the feature set that `key` asks for, which `fonts` keeps from its first use for their life, or null for the
// shaper's defaults.
const PrTextFeatureSet* PR_NULLABLE featuresFor(UiResourcesState& fonts, const UiFeatureKey& key) {
    constexpr UiFeatureKey kDefaults{};
    if (prMemEquals(&key, &kDefaults, sizeof key))
        return nullptr;
    for (uint32_t i = 0; i < fonts.features.count; ++i) {
        if (prMemEquals(&fonts.features.data[i].key, &key, sizeof key))
            return fonts.features.data[i].features;
    }
    PrTextFeature features[5 + kPrUiMaxFontFeatures];
    uint32_t count = 0;
    auto add = [&](uint32_t tag, uint32_t value) {
        features[count++] = PrTextFeature{.tag = tag, .value = value, .end = ~0u};
    };
    uint32_t numeric = key.numeric;
    if (numeric & 1)
        add(PR_FONT_TAG('o', 'r', 'd', 'n'), 1);
    if (numeric & 2)
        add(PR_FONT_TAG('z', 'e', 'r', 'o'), 1);
    switch ((numeric >> kNumericFigureShift) & 3) {
        case PrUiNumericFigure_Lining: add(PR_FONT_TAG('l', 'n', 'u', 'm'), 1); break;
        case PrUiNumericFigure_Oldstyle: add(PR_FONT_TAG('o', 'n', 'u', 'm'), 1); break;
        default: break;
    }
    switch ((numeric >> kNumericSpacingShift) & 3) {
        case PrUiNumericSpacing_Proportional: add(PR_FONT_TAG('p', 'n', 'u', 'm'), 1); break;
        case PrUiNumericSpacing_Tabular: add(PR_FONT_TAG('t', 'n', 'u', 'm'), 1); break;
        default: break;
    }
    switch ((numeric >> kNumericFractionShift) & 3) {
        case PrUiNumericFraction_Diagonal: add(PR_FONT_TAG('f', 'r', 'a', 'c'), 1); break;
        case PrUiNumericFraction_Stacked: add(PR_FONT_TAG('a', 'f', 'r', 'c'), 1); break;
        default: break;
    }
    // The style's own features apply after those of its choices of numbers, so that a feature that it sets wins.
    for (uint32_t i = 0; i < key.featureCount; ++i)
        add(key.features[i].tag, key.features[i].value);
    PrTextFeatureSetDesc desc{
        .caps = key.caps,
        .position = key.position,
        .kerning = key.kerning,
        .synthesis =
            PrTextSynthesisFlags(~key.noSynthesis & (PrTextSynthesisFlag_SmallCaps | PrTextSynthesisFlag_Position)),
        .features = features,
        .featureCount = count,
    };
    PrTextFeatureSet* made = prTextFeatureSetCreate(&desc);
    fonts.features.push(UiFeatureEntry{.key = key, .features = made});
    return made;
}

// Returns what `features` asks of shaping, or the defaults for features that the resources did not make.
UiFeatureKey featureKeyFor(const UiBuilderState& b, const PrTextFeatureSet* PR_NULLABLE features) {
    for (uint32_t i = 0; b.fonts != nullptr && features != nullptr && i < b.fonts->features.count; ++i) {
        if (b.fonts->features.data[i].features == features)
            return b.fonts->features.data[i].key;
    }
    return UiFeatureKey{};
}

// How a value of an op moves over a transition: not at all, as a length of the kind that it has, as one or two numbers,
// or as a color.
enum : uint8_t {
    TweenKind_None,
    TweenKind_Length,
    TweenKind_Float,
    TweenKind_Floats,
    TweenKind_Color,
};
typedef uint8_t TweenKind;

// How an op of `code` moves over a transition, and the property that makes it move.
struct Tweened {
    TweenKind kind;
    PrUiTransitionFlags property;
};

Tweened tweenedOf(PrUiOpCode code) {
    switch (code) {
        case PrUiOpCode_BackgroundColor:
        case PrUiOpCode_GradientStop:
        case PrUiOpCode_BorderColor:
        case PrUiOpCode_ColumnRuleColor:
        case PrUiOpCode_TextColor:
        case PrUiOpCode_TextDecorationColor:
        case PrUiOpCode_OutlineColor:
            return {TweenKind_Color, PrUiTransitionFlag_Colors};
        case PrUiOpCode_Opacity:
            return {TweenKind_Float, PrUiTransitionFlag_Opacity};
        case PrUiOpCode_ShadowOffset:
        case PrUiOpCode_ShadowBlur:
            return {TweenKind_Floats, PrUiTransitionFlag_Shadow};
        case PrUiOpCode_ShadowColor:
            return {TweenKind_Color, PrUiTransitionFlag_Shadow};
        case PrUiOpCode_TranslateX:
        case PrUiOpCode_TranslateY:
            return {TweenKind_Length, PrUiTransitionFlag_Transform};
        case PrUiOpCode_TranslateZ:
        case PrUiOpCode_Rotate:
        case PrUiOpCode_RotateX:
        case PrUiOpCode_RotateY:
        case PrUiOpCode_RotateZ:
        case PrUiOpCode_ScaleX:
        case PrUiOpCode_ScaleY:
        case PrUiOpCode_ScaleZ:
        case PrUiOpCode_SkewX:
        case PrUiOpCode_SkewY:
            return {TweenKind_Float, PrUiTransitionFlag_Transform};
        case PrUiOpCode_Blur:
        case PrUiOpCode_Brightness:
        case PrUiOpCode_Contrast:
        case PrUiOpCode_Grayscale:
        case PrUiOpCode_HueRotate:
        case PrUiOpCode_Invert:
        case PrUiOpCode_Saturate:
        case PrUiOpCode_Sepia:
        case PrUiOpCode_DropShadowBlur:
        case PrUiOpCode_BackdropBlur:
        case PrUiOpCode_BackdropBrightness:
        case PrUiOpCode_BackdropContrast:
        case PrUiOpCode_BackdropGrayscale:
        case PrUiOpCode_BackdropHueRotate:
        case PrUiOpCode_BackdropInvert:
        case PrUiOpCode_BackdropOpacity:
        case PrUiOpCode_BackdropSaturate:
        case PrUiOpCode_BackdropSepia:
            return {TweenKind_Float, PrUiTransitionFlag_Filter};
        case PrUiOpCode_DropShadowOffset:
            return {TweenKind_Floats, PrUiTransitionFlag_Filter};
        case PrUiOpCode_DropShadowColor:
            return {TweenKind_Color, PrUiTransitionFlag_Filter};
        case PrUiOpCode_FlexBasis:
        case PrUiOpCode_RowGap:
        case PrUiOpCode_ColumnGap:
        case PrUiOpCode_Width:
        case PrUiOpCode_Height:
        case PrUiOpCode_MinWidth:
        case PrUiOpCode_MinHeight:
        case PrUiOpCode_MaxWidth:
        case PrUiOpCode_MaxHeight:
        case PrUiOpCode_Padding:
        case PrUiOpCode_Margin:
        case PrUiOpCode_Inset:
            return {TweenKind_Length, PrUiTransitionFlag_Layout};
        case PrUiOpCode_FlexGrow:
        case PrUiOpCode_FlexShrink:
        case PrUiOpCode_BorderRadius:
        case PrUiOpCode_BorderWidth:
            return {TweenKind_Float, PrUiTransitionFlag_Layout};
        default:
            return {TweenKind_None, 0};
    }
}

// Returns the op of `code` that comes `nth` among the ops of its code in the `count` ops at `ops`, or null.
const PrUiOp* PR_NULLABLE nthOp(const PrUiOp* PR_NULLABLE ops, uint32_t count, PrUiOpCode code, uint32_t nth) {
    for (uint32_t i = 0; i < count; ++i) {
        if (ops[i].code == code && nth-- == 0)
            return &ops[i];
    }
    return nullptr;
}

// Moves the value of the open element's style under `key` toward `target`, over `duration` milliseconds from `delay`
// milliseconds after the target last changed, along `easing`, and returns its value at the round's time. It moves on
// from where it was if `was`, the element in the build before, was moving it. Otherwise it starts at `from`, where it
// was at rest, or at its target without one. A value that moves is one of the build's tweens, and asks for the next
// frame.
float styleTween(UiBuilderState& b, const UiBuilderState::Closed* PR_NULLABLE was, uint64_t key, float target,
        const float* PR_NULLABLE from, double duration, double delay, const PrLayoutEasing& easing) {
    if (duration <= 0)
        return target;
    PrClockTime now = prUiCurrentRound(b.ui)->time;
    const UiBuilderState::Tween* moving = nullptr;
    for (uint32_t i = 0; was != nullptr && i < was->tweenCount && moving == nullptr; ++i) {
        const UiBuilderState::Tween& t = b.last.tweens.data[was->tweenFirst + i];
        if (t.key == key)
            moving = &t;
    }
    UiBuilderState::Tween t{};
    if (moving != nullptr) {
        t = *moving;
        if (t.target != target) {
            t.from = t.value;
            t.target = target;
            t.start = now;
        }
    } else if (from != nullptr) {
        t = UiBuilderState::Tween{.key = key, .from = *from, .target = target, .value = *from, .start = now};
    } else {
        return target;
    }
    double progress = (now - t.start - delay) / duration;
    if (progress >= 1 || t.from == target)
        return target;
    double eased = prLayoutEase(&easing, progress < 0 ? 0 : progress, false);
    t.value = float(double(t.from) + (double(target) - double(t.from)) * eased);
    b.now.tweens.push(t);
    prUiRequestFrame(b.ui);
    return t.value;
}

// Returns whether an op that applies `where` applies to a child at `index` among its parent's children, the last of
// them if `last`.
bool applies(PrUiWhere where, uint32_t index, bool last) {
    switch (PrUiWhere(where & ~PrUiWhere_Children)) {
        case PrUiWhere_First: return index == 0;
        case PrUiWhere_NotFirst: return index != 0;
        case PrUiWhere_Last: return last;
        case PrUiWhere_NotLast: return !last;
        case PrUiWhere_Odd: return index % 2 == 0;
        case PrUiWhere_Even: return index % 2 == 1;
        default: return true;
    }
}

// Returns whether an op that applies `where` waits on whether the child is its parent's last, which the build's end
// settles.
bool forLast(PrUiWhere where) {
    PrUiWhere place = PrUiWhere(where & ~PrUiWhere_Children);
    return place == PrUiWhere_Last || place == PrUiWhere_NotLast;
}

// Returns whether any of the `count` ops at `ops`, which style an element, waits on whether the element is its parent's
// last child, leaving out those for the element's children.
bool readsLast(const PrUiOp* PR_NULLABLE ops, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        if ((ops[i].where & PrUiWhere_Children) == 0 && forLast(ops[i].where))
            return true;
    }
    return false;
}

// Moves each value of `ops`, the open element's style of `count` ops, that `transition` moves toward its target, in
// place. Each value is keyed by its op's place among the style's ops of its code, so that a style with the same ops in
// each round moves each value on its own. A value that starts to move moves from the one that the style of `was`, the
// element in the build before, gave it, as a CSS transition moves from the before-change style. An op whose value is at
// rest stays as it is.
void tweenOps(UiBuilderState& b, PrUiOp* ops, uint32_t count, const Transition& transition,
        const UiBuilderState::Closed* PR_NULLABLE was) {
    const PrUiOp* before = was != nullptr ? b.last.ops.data + was->placedFirst : nullptr;
    uint32_t beforeCount = was != nullptr ? was->placedCount : 0;
    uint8_t seen[PrUiOpCode_Count] = {};
    double duration = double(transition.duration);
    double delay = double(transition.delay);
    // Moves a value under `key`, from the value that `from` gives of `prior`, the op that gave it before, if any.
    auto tween = [&](uint64_t key, float target, const PrUiOp* PR_NULLABLE prior, auto from) {
        if (prior == nullptr)
            return styleTween(b, was, key, target, nullptr, duration, delay, transition.easing);
        float start = from(*prior);
        return styleTween(b, was, key, target, &start, duration, delay, transition.easing);
    };
    for (uint32_t i = 0; i < count; ++i) {
        PrUiOp op = ops[i];
        Tweened tweened = tweenedOf(op.code);
        if ((tweened.property & transition.properties) == 0 || forLast(op.where))
            continue;
        uint32_t nth = seen[op.code]++;
        uint64_t key = (uint64_t(op.code) << 16) | (uint64_t(nth) << 4);
        const PrUiOp* prior = nthOp(before, beforeCount, PrUiOpCode(op.code), nth);
        uint32_t moving = b.now.tweens.count;
        switch (tweened.kind) {
            case TweenKind_Length: {
                // A length moves in its own kind: px and percentages each have a tween, so that a change of kind, which
                // has nothing to move between, takes its new value at once. Other kinds, such as auto, do not move.
                uint32_t word = op.a;
                PrLayoutWordKind kind = prLayoutWordKind(word);
                // A value before of another kind has nothing to move from.
                const PrUiOp* same = prior != nullptr && prLayoutWordKind(prior->a) == kind ? prior : nullptr;
                if (kind == PrLayoutWordKind_Px) {
                    float px = tween(key, prLayoutUnitToPx(prLayoutWordPxValue(word)), same,
                        [](const PrUiOp& o) { return prLayoutUnitToPx(prLayoutWordPxValue(o.a)); });
                    op.a = prLayoutWordPx(px);
                } else if (kind == PrLayoutWordKind_Percent) {
                    float percent = tween(key | 1, prLayoutWordPercentValue(word), same,
                        [](const PrUiOp& o) { return prLayoutWordPercentValue(o.a); });
                    op.a = prLayoutWordPercent(percent);
                }
                break;
            }
            case TweenKind_Color: {
                // A color moves premultiplied, as CSS interpolates colors (css-color-4/#interpolation-alpha), so that a
                // color that fades in from transparent keeps its hue instead of passing through the transparent
                // color's.
                auto premultiplied = [](const PrUiOp& o, uint32_t c) {
                    PrColor v = prColorFromColor16(colorOf(o));
                    float channels[4] = {v.r * v.a, v.g * v.a, v.b * v.a, v.a};
                    return channels[c];
                };
                float channels[4] = {};
                for (uint32_t c = 0; c < 4; ++c) {
                    channels[c] =
                        tween(key | c, premultiplied(op, c), prior, [&](const PrUiOp& o) { return premultiplied(o, c); });
                }
                float alpha = channels[3];
                float unmultiply = alpha > 0 ? 1 / alpha : 0;
                PrColor value{channels[0] * unmultiply, channels[1] * unmultiply, channels[2] * unmultiply, alpha};
                setColor(op, prColor16FromColor(value));
                break;
            }
            case TweenKind_Floats:
                op.b = bitCast<uint32_t>(
                    tween(key | 1, secondFloatOf(op), prior, [](const PrUiOp& o) { return secondFloatOf(o); }));
                op.a = bitCast<uint32_t>(tween(key, floatOf(op), prior, [](const PrUiOp& o) { return floatOf(o); }));
                break;
            case TweenKind_Float:
                op.a = bitCast<uint32_t>(tween(key, floatOf(op), prior, [](const PrUiOp& o) { return floatOf(o); }));
                break;
            case TweenKind_None: break;
        }
        if (b.now.tweens.count != moving)
            ops[i] = op;
    }
}

// Returns how a style of the `count` ops at `ops` transitions, from its transition ops wherever they stand.
Transition transitionOf(const PrUiOp* ops, uint32_t count) {
    Transition transition{.duration = 150, .easing = kTransitionEasing};
    for (uint32_t i = 0; i < count; ++i) {
        const PrUiOp& op = ops[i];
        switch (op.code) {
            case PrUiOpCode_TransitionProperty: transition.properties = PrUiTransitionFlags(op.a); break;
            case PrUiOpCode_TransitionDuration: transition.duration = floatOf(op); break;
            case PrUiOpCode_TransitionDelay: transition.delay = floatOf(op); break;
            case PrUiOpCode_TransitionEase: transition.easing = easingOf(op); break;
            default: break;
        }
    }
    return transition;
}

// The parts of a transform that separate ops set, as they stand once a style's ops are read.
struct TransformParts {
    PrLayoutLength translateX;
    PrLayoutLength translateY;
    float translateZ;
    float rotate;
    float scale[3];
    float rotateAxes[3];
    float skewX;
    float skewY;
};

// Returns the transform of `parts`: its translation, then its rotation, then its scale, then its rotations about each
// axis and its skews, as CSS applies the translate, rotate and scale properties and then the transform property.
PrLayoutTransform transformOf(const TransformParts& parts) {
    PrLayoutTransform transform{.matrix = prMatrix4Identity()};
    // The steps that apply to the element first come first, as the last function of a transform list does.
    auto then = [&](const PrMatrix4& step) { transform.matrix = prMatrix4Concat(&transform.matrix, &step); };
    if (parts.skewY != 0) {
        PrMatrix4 skew = prMatrix4Identity();
        skew.m[1][0] = prF32Tan(prF32DegreesToRadians(parts.skewY));
        then(skew);
    }
    if (parts.skewX != 0) {
        PrMatrix4 skew = prMatrix4Identity();
        skew.m[0][1] = prF32Tan(prF32DegreesToRadians(parts.skewX));
        then(skew);
    }
    constexpr PrVec3 kAxes[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    for (uint32_t axis = 3; axis-- > 0;) {
        if (parts.rotateAxes[axis] != 0)
            then(prMatrix4Rotate(kAxes[axis], prF32DegreesToRadians(parts.rotateAxes[axis])));
    }
    if (parts.scale[0] != 1 || parts.scale[1] != 1 || parts.scale[2] != 1)
        then(prMatrix4Scale(PrVec3{parts.scale[0], parts.scale[1], parts.scale[2]}));
    if (parts.rotate != 0)
        then(prMatrix4Rotate(kAxes[2], prF32DegreesToRadians(parts.rotate)));
    // The translation applies last, so its percentages of the box's size add to the last column exactly.
    PrVec3 offset{0, 0, parts.translateZ};
    PrLayoutLength axes[2] = {parts.translateX, parts.translateY};
    for (uint32_t axis = 0; axis < 2; ++axis) {
        uint32_t word = axes[axis].bits;
        if (prLayoutWordKind(word) == PrLayoutWordKind_Px)
            (axis == 0 ? offset.x : offset.y) = prLayoutUnitToPx(prLayoutWordPxValue(word));
        else if (prLayoutWordKind(word) == PrLayoutWordKind_Percent)
            (axis == 0 ? transform.perWidth : transform.perHeight)[axis] = prLayoutWordPercentValue(word) / 100;
    }
    then(prMatrix4Translate(offset));
    return transform;
}

// A track list of one track repeated `n` times, at most 64, as `kind` sizes it.
PrLayoutGridTracksIndex tracksOf(UiBuilderState& b, uint32_t n, PrLayoutGridTrack track) {
    constexpr uint32_t kMaxTracks = 64;
    PrLayoutGridTrack tracks[kMaxTracks];
    n = n < kMaxTracks ? n : kMaxTracks;
    for (uint32_t i = 0; i < n; ++i)
        tracks[i] = track;
    PrLayoutGridTrackList list{.tracks = tracks, .trackCount = n};
    return prLayoutGridTracksIntern(b.tree, &list);
}

// A track that shares the room and may shrink below its content, minmax(0, 1fr).
constexpr PrLayoutGridTrack kShareTrack{.min = prLayoutTrackBreadthPx(0), .max = prLayoutTrackBreadthFlex(1)};

PrLayoutGridTrack explicitTrack(PrUiGridTrack kind) {
    if (kind == PrUiGridTrack_Auto)
        return PrLayoutGridTrack{.min = prLayoutTrackBreadthAuto(), .max = prLayoutTrackBreadthAuto()};
    return kShareTrack;
}

PrLayoutGridTrack implicitTrack(PrUiGridAuto kind) {
    switch (kind) {
        case PrUiGridAuto_Min:
            return PrLayoutGridTrack{.min = prLayoutTrackBreadthMinContent(), .max = prLayoutTrackBreadthMinContent()};
        case PrUiGridAuto_Max:
            return PrLayoutGridTrack{.min = prLayoutTrackBreadthMaxContent(), .max = prLayoutTrackBreadthMaxContent()};
        case PrUiGridAuto_Share: return kShareTrack;
        default: return PrLayoutGridTrack{.min = prLayoutTrackBreadthAuto(), .max = prLayoutTrackBreadthAuto()};
    }
}

// A background or mask layer that a style's ops describe: an image, or a gradient through its stops, whose mixing,
// shape and center `shape` holds whichever op comes first; and, for a mask, how it masks and composites, and whether
// its painting area is unclipped.
struct LayerParts {
    PrLayoutBackgroundLayer layer;
    PrLayoutGradient shape;
    PrLayoutColorStop stops[kPrUiMaxGradientStops];
    PrLayoutMaskMode mode;
    PrDrawComposite composite;
    bool unclipped;
    bool set;
};

// The layers of a background or a mask that a style's ops describe, the one that its ops describe now last.
struct Layers {
    LayerParts parts[kPrUiMaxLayers];
    uint32_t count;
    bool mask;

    // The layer that the ops describe now.
    LayerParts& current() { return parts[count - 1]; }

    // Starts the next layer, unless the element has as many as it may, which then takes the ops that follow.
    void next() {
        if (count < kPrUiMaxLayers)
            parts[count++] = start(mask);
    }

    // A layer at its defaults: a background's in its padding box, and a mask's in its border box, which adds to the
    // layers beneath it and matches its source.
    static LayerParts start(bool mask) {
        PrLayoutMaskLayer defaults = prLayoutMaskLayerDefault();
        return LayerParts{
            .layer = mask ? defaults.image : prLayoutBackgroundLayerDefault(),
            .shape = prLayoutGradientDefault(),
            .mode = defaults.mode,
            .composite = defaults.composite,
        };
    }
};

Layers layersOf(bool mask) {
    Layers layers{.count = 1, .mask = mask};
    layers.parts[0] = Layers::start(mask);
    return layers;
}

// Apply a layer's gradient, stop, hint and image ops to `parts`.
void layerGradient(LayerParts& parts, const PrUiOp& op) {
    parts.layer.kind = PrLayoutImageKind_Gradient;
    parts.layer.gradient = prLayoutGradientDefault();
    parts.layer.gradient.kind = PrLayoutGradientKind(op.aux & 0xf);
    parts.layer.gradient.repeating = (op.aux & (1u << 4)) != 0;
    parts.layer.gradient.corner = PrLayoutGradientCorner(op.aux >> 8);
    parts.layer.gradient.angle = floatOf(op);
    parts.set = true;
}
void layerStop(LayerParts& parts, const PrUiOp& op) {
    PrLayoutGradient& gradient = parts.layer.gradient;
    if (parts.layer.kind != PrLayoutImageKind_Gradient || gradient.stopCount >= kPrUiMaxGradientStops)
        return;
    uint32_t place = op.aux & 0x7fff;
    PrLayoutLength at = place == 0x7fff ? prLayoutLengthAuto() : prLayoutLengthPercent(float(place) / 100.0f);
    parts.stops[gradient.stopCount++] = PrLayoutColorStop{.position = at, .color = colorOf(op)};
}
void layerHint(LayerParts& parts, const PrUiOp& op) {
    PrLayoutGradient& gradient = parts.layer.gradient;
    if (parts.layer.kind != PrLayoutImageKind_Gradient || gradient.stopCount >= kPrUiMaxGradientStops)
        return;
    PrLayoutLength at = prLayoutLengthPercent(clamp(floatOf(op), 0.0f, 1.0f) * 100);
    parts.stops[gradient.stopCount++] = PrLayoutColorStop{.position = at, .kind = PrLayoutColorStopKind_Hint};
}
// An image is shown upright, as an image element's is, and its natural size is that of the picture that it shows, by
// which a layer that covers or is contained in its area keeps its ratio.
void layerImage(LayerParts& parts, const PrUiOp& op) {
    const PrTextureSource* image = static_cast<const PrTextureSource*>(pointerOf(op));
    parts.layer.kind = image != nullptr ? PrLayoutImageKind_Image : PrLayoutImageKind_None;
    parts.layer.image = image;
    parts.layer.upright = true;
    parts.layer.natural = prLayoutNaturalSizeNone();
    if (image != nullptr) {
        PrUVec2 extent = prTextureDescDisplayedExtent(prTextureSourceDesc(image));
        parts.layer.natural.width = prLayoutUnitFromPx(float(extent.x));
        parts.layer.natural.height = prLayoutUnitFromPx(float(extent.y));
    }
    parts.set = image != nullptr;
}

// Returns true if `parts` paints: an image, or a gradient of at least two color stops, whose stops it then points at.
bool layerPaints(LayerParts& parts) {
    if (!parts.set)
        return false;
    if (parts.layer.kind == PrLayoutImageKind_Gradient) {
        PrLayoutGradient& gradient = parts.layer.gradient;
        gradient.space = parts.shape.space;
        gradient.hueMethod = parts.shape.hueMethod;
        gradient.shape = parts.shape.shape;
        gradient.extent = parts.shape.extent;
        gradient.radiusX = parts.shape.radiusX;
        gradient.radiusY = parts.shape.radiusY;
        gradient.centerX = parts.shape.centerX;
        gradient.centerY = parts.shape.centerY;
        gradient.stops = parts.stops;
        // A hint stands between two color stops, and one that does not is dropped.
        uint32_t kept = 0;
        uint32_t colors = 0;
        for (uint32_t i = 0; i < gradient.stopCount; ++i) {
            const PrLayoutColorStop& stop = parts.stops[i];
            bool between = i + 1 < gradient.stopCount && parts.stops[i + 1].kind == PrLayoutColorStopKind_Color &&
                kept > 0 && parts.stops[kept - 1].kind == PrLayoutColorStopKind_Color;
            if (stop.kind == PrLayoutColorStopKind_Hint && !between)
                continue;
            colors += stop.kind == PrLayoutColorStopKind_Color;
            parts.stops[kept++] = stop;
        }
        gradient.stopCount = kept;
        return colors >= 2;
    }
    return parts.layer.kind == PrLayoutImageKind_Image;
}

// Writes the layers of `layers` that paint to `out`, from the top down, and returns their number.
uint32_t paintingLayers(Layers& layers, PrLayoutBackgroundLayer* out) {
    uint32_t count = 0;
    for (uint32_t i = 0; i < layers.count; ++i) {
        if (layerPaints(layers.parts[i]))
            out[count++] = layers.parts[i].layer;
    }
    return count;
}

// Returns the record of the style of the `count` ops at `ops` for the open element, under `inherited`.
PrLayoutStyleIndex recordOf(UiBuilderState& b, const PrUiOp* ops, uint32_t count, const Inherited& inherited) {
    PrLayoutBoxStyle box = prLayoutBoxStyleDefault();
    box.display = b.openKind == UiKind_Span ? PrLayoutDisplay_Inline : PrLayoutDisplay_Block;
    box.boxSizing = PrLayoutBoxSizing_BorderBox;
    if (b.openKind == UiKind_Replaced) {
        box.overflowX = PrLayoutOverflow_Clip;
        box.overflowY = PrLayoutOverflow_Clip;
        for (PrLayoutVisualBox& side : box.clipBox)
            side = PrLayoutVisualBox_ContentBox;
    }
    PrLayoutFlexStyle flex = prLayoutFlexStyleDefault();
    PrLayoutGridStyle grid = prLayoutGridStyleDefault();
    PrLayoutDecorationStyle decoration = prLayoutDecorationStyleDefault();
    PrLayoutEffectStyle effect = prLayoutEffectStyleDefault();
    PrLayoutCompositingStyle compositing = prLayoutCompositingStyleDefault();
    PrLayoutScrollStyle scroll = prLayoutScrollStyleDefault();
    PrLayoutTableStyle table = prLayoutTableStyleDefault();
    PrLayoutFontStyle font{};
    PrLayoutColorStyle color{};
    UiFontKey fontKey{};
    UiFeatureKey featureKey{};
    bool fontRead = false;
    bool fontKeyChanged = false;
    bool featuresChanged = false;
    bool colorRead = false;
    bool flexSet = false;
    bool gridSet = false;
    bool decorationSet = false;
    bool effectSet = false;
    bool compositingSet = false;
    bool scrollSet = false;
    bool tableSet = false;
    bool borderColorSet = false;
    bool decorationColorSet = false;
    bool outlineStyleSet = false;
    bool transformSet = false;
    bool letterSpacingEm = false;
    float letterSpacing = 0;
    bool letterSpacingSet = false;
    bool wordSpacingEm = false;
    float wordSpacing = 0;
    bool wordSpacingSet = false;
    PrUiContainFlags contain = 0;
    PrLayoutContainerType containerType = PrLayoutContainerType_Normal;
    bool columnRuleColorSet = false;
    bool columnRuleStyleSet = false;
    // Borders are solid where they are drawn, so that a width alone draws one.
    PrDrawBorderStyle borderStyles[PrRectSide_Count] = {
        PrDrawBorderStyle_Solid,
        PrDrawBorderStyle_Solid,
        PrDrawBorderStyle_Solid,
        PrDrawBorderStyle_Solid,
    };
    // What the style sets that lives in the tree's lists, which the record interns once the ops are read.
    constexpr uint32_t kMaxShadows = 8;
    PrLayoutShadow shadows[kMaxShadows];
    uint32_t shadowCount = 0;
    Layers background = layersOf(false);
    Layers mask = layersOf(true);
    uint32_t columns = 0;
    uint32_t rows = 0;
    PrUiGridTrack columnTrack = PrUiGridTrack_Share;
    PrUiGridTrack rowTrack = PrUiGridTrack_Share;
    TransformParts parts{.scale = {1, 1, 1}};
    float filterAmounts[kFilterCount];
    for (uint32_t i = 0; i < kFilterCount; ++i)
        filterAmounts[i] = kFilterOrder[i].identity;
    float backdropAmounts[kBackdropCount];
    for (uint32_t i = 0; i < kBackdropCount; ++i)
        backdropAmounts[i] = kBackdropOrder[i].identity;
    PrLayoutFilter dropShadow{.kind = PrLayoutFilterKind_DropShadow};
    bool dropShadowSet = false;
    bool dropShadowColorSet = false;
    // The inherited text groups are read only if the style sets a text property.
    auto touchFont = [&] {
        if (!fontRead) {
            font = prLayoutFontStyleRecord(b.tree, inherited.font);
            fontKey = keyFor(b, font.font);
            featureKey = featureKeyFor(b, font.features);
            fontRead = true;
        }
    };
    auto touchColor = [&] {
        if (!colorRead) {
            color = prLayoutColorStyleRecord(b.tree, inherited.color);
            colorRead = true;
        }
    };
    auto touchFeatures = [&]() -> UiFeatureKey& {
        touchFont();
        featuresChanged = true;
        return featureKey;
    };
    auto setNumeric = [&](uint32_t shift, uint32_t bits, uint32_t value) {
        UiFeatureKey& key = touchFeatures();
        key.numeric = uint16_t((key.numeric & ~(bits << shift)) | (value << shift));
    };
    // The layers that a gradient op applies to.
    auto gradientLayer = [&](const PrUiOp& op) -> LayerParts& {
        return (op.aux & 1) == PrUiGradientTarget_Mask ? mask.current() : background.current();
    };

    // The style's direction, which resolves the sides and corners named for the axes: its own, or the one it inherits.
    bool rtl = false;
    bool directionSet = false;
    for (uint32_t i = count; i-- > 0;) {
        if (ops[i].code == PrUiOpCode_Direction) {
            rtl = ops[i].a == PrTextDirection_Rtl;
            directionSet = true;
            break;
        }
    }
    if (!directionSet)
        rtl = prLayoutFontStyleRecord(b.tree, inherited.font).direction == PrTextDirection_Rtl;

    for (uint32_t i = 0; i < count; ++i) {
        const PrUiOp& op = ops[i];
        switch (op.code) {
            // Layout
            case PrUiOpCode_Display:
                // TODO: layout has no node that makes no box, which display: contents needs; the element keeps its box.
                if (op.a == kPrUiDisplayContents)
                    break;
                box.display = op.aux != 0 ? displayInside(box.display, PrLayoutDisplay(op.a)) : PrLayoutDisplay(op.a);
                break;
            case PrUiOpCode_Position: box.position = PrLayoutPosition(op.a); break;
            case PrUiOpCode_Float: box.floating = PrLayoutFloat(op.a); break;
            case PrUiOpCode_Clear: box.clear = PrLayoutClear(op.a); break;
            case PrUiOpCode_ColumnCount:
                table.fragmentation.columnCount = uint16_t(op.a);
                tableSet = true;
                break;
            case PrUiOpCode_ColumnWidth: table.fragmentation.columnWidth = lengthOf(op); tableSet = true; break;
            case PrUiOpCode_ColumnFill:
                table.fragmentation.columnFill = PrLayoutColumnFill(op.a);
                tableSet = true;
                break;
            case PrUiOpCode_ColumnSpan:
                table.fragmentation.columnSpan = PrLayoutColumnSpan(op.a);
                tableSet = true;
                break;
            case PrUiOpCode_ColumnRuleWidth:
                decoration.columnRuleWidth = prLayoutUnitFromPx(floatOf(op));
                decorationSet = true;
                break;
            case PrUiOpCode_ColumnRuleColor:
                decoration.columnRuleColor = colorOf(op);
                columnRuleColorSet = true;
                decorationSet = true;
                break;
            case PrUiOpCode_ColumnRuleStyle:
                decoration.columnRuleStyle = PrDrawBorderStyle(op.a);
                columnRuleStyleSet = true;
                decorationSet = true;
                break;
            case PrUiOpCode_BreakBefore: table.fragmentation.breakBefore = PrLayoutBreak(op.a); tableSet = true; break;
            case PrUiOpCode_BreakAfter: table.fragmentation.breakAfter = PrLayoutBreak(op.a); tableSet = true; break;
            case PrUiOpCode_BreakInside:
                table.fragmentation.breakInside = PrLayoutBreakInside(op.a);
                tableSet = true;
                break;
            case PrUiOpCode_BoxDecorationBreak:
                table.fragmentation.boxDecorationBreak = PrLayoutBoxDecorationBreak(op.a);
                tableSet = true;
                break;
            case PrUiOpCode_BoxSizing: box.boxSizing = PrLayoutBoxSizing(op.a); break;
            case PrUiOpCode_AspectRatio: box.aspectRatio = floatOf(op); break;
            case PrUiOpCode_Contain: contain = PrUiContainFlags(op.a); break;
            case PrUiOpCode_ContainerType: containerType = PrLayoutContainerType(op.a); break;
            case PrUiOpCode_ContainIntrinsicSize:
                box.containIntrinsicWidth = lengthOf(op);
                box.containIntrinsicHeight = secondLengthOf(op);
                break;
            case PrUiOpCode_Isolate: compositing.isolated = op.a != 0; compositingSet = true; break;
            case PrUiOpCode_ObjectFit: decoration.objectFit = PrLayoutObjectFit(op.a); decorationSet = true; break;
            case PrUiOpCode_ObjectPosition:
                decoration.objectPositionX = lengthOf(op);
                decoration.objectPositionY = secondLengthOf(op);
                decorationSet = true;
                break;
            case PrUiOpCode_OverflowX: box.overflowX = PrLayoutOverflow(op.a); break;
            case PrUiOpCode_OverflowY: box.overflowY = PrLayoutOverflow(op.a); break;
            case PrUiOpCode_OverscrollX: box.overscrollX = PrLayoutOverscroll(op.a); break;
            case PrUiOpCode_OverscrollY: box.overscrollY = PrLayoutOverscroll(op.a); break;
            case PrUiOpCode_OverflowClipMargin: {
                uint32_t sides = physicalSides(op.aux, rtl);
                setSides(box.clipMargin, sides, prLayoutUnitFromPx(max(secondFloatOf(op), 0.0f)));
                setSides(box.clipBox, sides, PrLayoutVisualBox(op.a));
                break;
            }
            case PrUiOpCode_ClipPath:
                compositing.clipKind = PrLayoutClipKind(op.aux);
                compositing.clipShape =
                    op.aux == PrLayoutClipKind_Shape ? PrLayoutShapeIndex(op.a) : kPrLayoutShapeNone;
                compositing.clipBox = PrLayoutGeometryBox(op.b);
                compositingSet = true;
                break;
            case PrUiOpCode_Inset: setSides(box.inset, physicalSides(op.aux, rtl), lengthOf(op)); break;
            case PrUiOpCode_Visibility:
                touchColor();
                color.visibility =
                    op.a == PrUiVisibility_Visible ? PrLayoutVisibility_Visible : PrLayoutVisibility_Hidden;
                box.collapsed = op.a == PrUiVisibility_Collapse;
                break;
            case PrUiOpCode_ZIndex:
                box.zIndexed = 1;
                effect.zIndex = int32_t(op.a);
                effectSet = true;
                break;

            // Flexbox and grid
            case PrUiOpCode_FlexBasis: flex.basis = lengthOf(op); flexSet = true; break;
            case PrUiOpCode_FlexDirection: flex.direction = PrLayoutFlexDirection(op.a); flexSet = true; break;
            case PrUiOpCode_FlexWrap: flex.wrap = PrLayoutFlexWrap(op.a); flexSet = true; break;
            case PrUiOpCode_FlexGrow: flex.grow = floatOf(op); flexSet = true; break;
            case PrUiOpCode_FlexShrink: flex.shrink = floatOf(op); flexSet = true; break;
            case PrUiOpCode_Order: flex.order = int32_t(op.a); flexSet = true; break;
            case PrUiOpCode_GridColumns:
                columns = op.a;
                columnTrack = PrUiGridTrack(op.aux);
                grid.templateColumns = 0;
                gridSet = true;
                break;
            case PrUiOpCode_GridColumnTracks:
                columns = 0;
                grid.templateColumns = PrLayoutGridTracksIndex(op.a);
                gridSet = true;
                break;
            case PrUiOpCode_GridColumnStart: grid.columnStart = lineOf(op); gridSet = true; break;
            case PrUiOpCode_GridColumnEnd: grid.columnEnd = lineOf(op); gridSet = true; break;
            case PrUiOpCode_GridRows:
                rows = op.a;
                rowTrack = PrUiGridTrack(op.aux);
                grid.templateRows = 0;
                gridSet = true;
                break;
            case PrUiOpCode_GridRowTracks:
                rows = 0;
                grid.templateRows = PrLayoutGridTracksIndex(op.a);
                gridSet = true;
                break;
            case PrUiOpCode_GridRowStart: grid.rowStart = lineOf(op); gridSet = true; break;
            case PrUiOpCode_GridRowEnd: grid.rowEnd = lineOf(op); gridSet = true; break;
            case PrUiOpCode_GridAreas: grid.templateAreas = PrLayoutGridAreasIndex(op.a); gridSet = true; break;
            case PrUiOpCode_GridAutoFlow: grid.autoFlow = PrLayoutGridAutoFlowFlags(op.a); gridSet = true; break;
            case PrUiOpCode_GridAutoColumns:
                grid.autoColumns = tracksOf(b, 1, implicitTrack(PrUiGridAuto(op.a)));
                gridSet = true;
                break;
            case PrUiOpCode_GridAutoRows:
                grid.autoRows = tracksOf(b, 1, implicitTrack(PrUiGridAuto(op.a)));
                gridSet = true;
                break;
            case PrUiOpCode_GridAutoColumnTracks:
                grid.autoColumns = PrLayoutGridTracksIndex(op.a);
                gridSet = true;
                break;
            case PrUiOpCode_GridAutoRowTracks: grid.autoRows = PrLayoutGridTracksIndex(op.a); gridSet = true; break;
            case PrUiOpCode_ColumnGap: flex.columnGap = lengthOf(op); flexSet = true; break;
            case PrUiOpCode_RowGap: flex.rowGap = lengthOf(op); flexSet = true; break;
            case PrUiOpCode_JustifyContent: flex.justifyContent = PrLayoutAlignment(op.a); flexSet = true; break;
            case PrUiOpCode_JustifyItems: flex.justifyItems = PrLayoutAlignment(op.a); flexSet = true; break;
            case PrUiOpCode_JustifySelf: flex.justifySelf = PrLayoutAlignment(op.a); flexSet = true; break;
            case PrUiOpCode_AlignContent: flex.alignContent = PrLayoutAlignment(op.a); flexSet = true; break;
            case PrUiOpCode_AlignItems: flex.alignItems = PrLayoutAlignment(op.a); flexSet = true; break;
            case PrUiOpCode_AlignSelf: flex.alignSelf = PrLayoutAlignment(op.a); flexSet = true; break;

            // Spacing: the space between children is the children's, which the builder gives them.
            case PrUiOpCode_Padding: setSides(box.padding, physicalSides(op.aux, rtl), lengthOf(op)); break;
            case PrUiOpCode_Margin: setSides(box.margin, physicalSides(op.aux, rtl), lengthOf(op)); break;
            case PrUiOpCode_SpaceX:
            case PrUiOpCode_SpaceY: break;

            // Sizing
            case PrUiOpCode_Width: box.width = lengthOf(op); break;
            case PrUiOpCode_MinWidth: box.minWidth = lengthOf(op); break;
            case PrUiOpCode_MaxWidth: box.maxWidth = lengthOf(op); break;
            case PrUiOpCode_Height: box.height = lengthOf(op); break;
            case PrUiOpCode_MinHeight: box.minHeight = lengthOf(op); break;
            case PrUiOpCode_MaxHeight: box.maxHeight = lengthOf(op); break;
            case PrUiOpCode_IntrinsicCharacters:
                box.intrinsicCharacters = uint16_t(op.a);
                box.containInline = op.a != 0;
                break;

            // Typography
            case PrUiOpCode_FontFamily: touchFont(); fontKey.family = uint16_t(op.a); fontKeyChanged = true; break;
            case PrUiOpCode_FontSize: touchFont(); fontKey.size = floatOf(op); fontKeyChanged = true; break;
            case PrUiOpCode_FontWeight: touchFont(); fontKey.weight = floatOf(op); fontKeyChanged = true; break;
            case PrUiOpCode_FontStretch: touchFont(); fontKey.width = floatOf(op); fontKeyChanged = true; break;
            case PrUiOpCode_FontItalic: touchFont(); fontKey.italic = uint8_t(op.a); fontKeyChanged = true; break;
            case PrUiOpCode_FontVariation: {
                touchFont();
                // A later value for an axis replaces an earlier one, where it stood among them.
                PrFontVariation variation{.tag = op.a, .value = secondFloatOf(op)};
                uint32_t slot = 0;
                while (slot < fontKey.variationCount && fontKey.variations[slot].tag != variation.tag)
                    ++slot;
                if (slot < kPrUiMaxFontVariations) {
                    fontKey.variations[slot] = variation;
                    fontKey.variationCount = uint8_t(max<uint32_t>(fontKey.variationCount, slot + 1));
                }
                fontKeyChanged = true;
                break;
            }
            case PrUiOpCode_Language: touchFont(); fontKey.locale = PrLocale(op.a); fontKeyChanged = true; break;
            case PrUiOpCode_FontFeature: {
                UiFeatureKey& key = touchFeatures();
                uint32_t slot = 0;
                while (slot < key.featureCount && key.features[slot].tag != op.a)
                    ++slot;
                if (slot < kPrUiMaxFontFeatures) {
                    key.features[slot] = UiFeatureKey::Feature{.tag = op.a, .value = op.b};
                    key.featureCount = uint16_t(max<uint32_t>(key.featureCount, slot + 1));
                }
                break;
            }
            case PrUiOpCode_FontVariantCaps: touchFeatures().caps = PrTextCaps(op.a); break;
            case PrUiOpCode_FontVariantPosition: touchFeatures().position = PrTextVariantPosition(op.a); break;
            case PrUiOpCode_FontKerning: touchFeatures().kerning = PrTextKerning(op.a); break;
            case PrUiOpCode_FontSynthesis:
                touchFeatures().noSynthesis = PrTextSynthesisFlags(
                    ~op.a & (PrTextSynthesisFlag_SmallCaps | PrTextSynthesisFlag_Position));
                break;
            case PrUiOpCode_NumericOrdinal: setNumeric(0, 1, op.a != 0); break;
            case PrUiOpCode_NumericSlashedZero: setNumeric(1, 1, op.a != 0); break;
            case PrUiOpCode_NumericFigure: setNumeric(kNumericFigureShift, 3, op.a & 3); break;
            case PrUiOpCode_NumericSpacing: setNumeric(kNumericSpacingShift, 3, op.a & 3); break;
            case PrUiOpCode_NumericFraction: setNumeric(kNumericFractionShift, 3, op.a & 3); break;
            case PrUiOpCode_LetterSpacing:
                touchFont();
                letterSpacing = floatOf(op);
                letterSpacingEm = op.aux != 0;
                letterSpacingSet = true;
                break;
            case PrUiOpCode_WordSpacing:
                touchFont();
                wordSpacing = floatOf(op);
                wordSpacingEm = op.aux != 0;
                wordSpacingSet = true;
                break;
            case PrUiOpCode_LineHeight:
                touchFont();
                if (op.aux != 0)
                    font.lineHeight = prLayoutLineHeightNumber(floatOf(op));
                else
                    font.lineHeight = prLayoutLineHeightPx(floatOf(op));
                break;
            case PrUiOpCode_TextAlign: touchFont(); font.textAlign = PrLayoutTextAlign(op.a); break;
            case PrUiOpCode_TextAlignLast: touchFont(); font.textAlignLast = PrLayoutTextAlign(op.a); break;
            case PrUiOpCode_TextJustify: touchFont(); font.textJustify = PrLayoutTextJustify(op.a); break;
            case PrUiOpCode_TextColor: touchColor(); color.color = colorOf(op); break;
            case PrUiOpCode_TextDecorationLine:
                decoration.textDecorationLine = PrLayoutTextDecorationLines(op.a);
                decorationSet = true;
                break;
            case PrUiOpCode_TextDecorationColor:
                decoration.textDecorationColor = colorOf(op);
                decorationColorSet = true;
                decorationSet = true;
                break;
            case PrUiOpCode_TextDecorationStyle:
                decoration.textDecorationStyle = PrDrawDecorationStyle(op.a);
                decorationSet = true;
                break;
            case PrUiOpCode_TextDecorationThickness:
                decoration.textDecorationThickness = prLayoutUnitFromPx(floatOf(op));
                decorationSet = true;
                break;
            case PrUiOpCode_TextUnderlineOffset:
                decoration.textUnderlineOffset = prLayoutUnitFromPx(floatOf(op));
                decoration.textUnderline |= PrLayoutTextUnderlineFlag_Offset;
                decorationSet = true;
                break;
            case PrUiOpCode_TextDecorationInset:
                decoration.textDecorationInset[0] = lengthOf(op);
                decoration.textDecorationInset[1] = secondLengthOf(op);
                decorationSet = true;
                break;
            case PrUiOpCode_TextTransform: touchFont(); font.textTransform = PrTextTransform(op.a); break;
            case PrUiOpCode_TextOverflow: box.textOverflow = PrLayoutTextOverflow(op.a); break;
            case PrUiOpCode_TextWrapMode: touchFont(); font.textWrapMode = PrLayoutTextWrapMode(op.a); break;
            case PrUiOpCode_TextIndent:
                touchFont();
                font.textIndent = lengthOf(op);
                font.textIndentFlags = PrLayoutTextIndentFlags(op.aux);
                break;
            case PrUiOpCode_AlignmentBaseline: box.alignmentBaseline = PrLayoutAlignmentBaseline(op.a); break;
            case PrUiOpCode_BaselineShift: box.baselineShift = PrLayoutBaselineShift{op.a}; break;
            case PrUiOpCode_BaselineSource: box.baselineSource = PrLayoutBaselineSource(op.a); break;
            case PrUiOpCode_DominantBaseline:
                touchFont();
                font.dominantBaseline = PrLayoutDominantBaseline(op.a);
                break;
            case PrUiOpCode_WhiteSpaceCollapse:
                touchFont();
                font.whiteSpaceCollapse = PrLayoutWhiteSpaceCollapse(op.a);
                break;
            case PrUiOpCode_WordBreak: touchFont(); font.wordBreak = PrTextWordBreak(op.a); break;
            case PrUiOpCode_OverflowWrap: touchFont(); font.overflowWrap = PrTextOverflowWrap(op.a); break;
            case PrUiOpCode_Direction: touchFont(); font.direction = PrTextDirection(op.a); break;
            case PrUiOpCode_UnicodeBidi: box.unicodeBidi = PrTextBidi(op.a); break;
            case PrUiOpCode_WritingMode: touchFont(); font.writingMode = PrLayoutWritingMode(op.a); break;
            case PrUiOpCode_TextOrientation:
                touchFont();
                font.textOrientation = PrLayoutTextOrientation(op.a);
                break;
            case PrUiOpCode_Orphans: touchFont(); font.orphans = uint8_t(clamp<uint32_t>(op.a, 1, 255)); break;
            case PrUiOpCode_Widows: touchFont(); font.widows = uint8_t(clamp<uint32_t>(op.a, 1, 255)); break;
            // As CSS's line-clamp sets continue, max-lines and block-ellipsis (css-overflow-4/#line-clamp).
            case PrUiOpCode_LineClamp:
                touchFont();
                box.continueMode = op.a != 0 ? PrLayoutContinue_Collapse : PrLayoutContinue_Normal;
                box.maxLines = uint16_t(op.a < 65535 ? op.a : 65535);
                font.blockEllipsis = op.a != 0 ? prLayoutStringIntern(b.tree, "\u2026") : kPrLayoutStringNone;
                break;
            case PrUiOpCode_TextWrapStyle: touchFont(); font.textWrapStyle = PrLayoutTextWrapStyle(op.a); break;
            case PrUiOpCode_Hyphens: touchFont(); font.hyphens = PrTextHyphens(op.a); break;

            // Backgrounds
            case PrUiOpCode_BackgroundColor: decoration.background = colorOf(op); decorationSet = true; break;
            case PrUiOpCode_BackgroundLayer: background.next(); break;
            case PrUiOpCode_BackgroundImage: layerImage(background.current(), op); break;
            case PrUiOpCode_BackgroundGradient: layerGradient(background.current(), op); break;
            case PrUiOpCode_BackgroundAttachment:
                background.current().layer.attachment = PrLayoutBackgroundAttachment(op.a);
                decoration.backgroundAttachment = PrLayoutBackgroundAttachment(op.a);
                decorationSet = true;
                break;
            case PrUiOpCode_BackgroundClip:
                background.current().layer.clip = PrLayoutBackgroundClip(op.a);
                decoration.backgroundClip = PrLayoutBackgroundClip(op.a);
                decorationSet = true;
                break;
            case PrUiOpCode_BackgroundOrigin: background.current().layer.origin = PrLayoutVisualBox(op.a); break;
            case PrUiOpCode_BackgroundPosition:
                background.current().layer.positionX = lengthOf(op);
                background.current().layer.positionY = secondLengthOf(op);
                break;
            case PrUiOpCode_BackgroundRepeat:
                background.current().layer.repeatX = PrLayoutBackgroundRepeat(op.a);
                background.current().layer.repeatY = PrLayoutBackgroundRepeat(op.b);
                break;
            case PrUiOpCode_BackgroundSize:
                background.current().layer.size = PrLayoutBackgroundSize(op.aux);
                background.current().layer.sizeX = lengthOf(op);
                background.current().layer.sizeY = secondLengthOf(op);
                break;
            case PrUiOpCode_BackgroundBlend: background.current().layer.blendMode = PrDrawBlendMode(op.a); break;

            // Gradients
            case PrUiOpCode_GradientStop:
                layerStop((op.aux >> 15) == PrUiGradientTarget_Mask ? mask.current() : background.current(), op);
                break;
            case PrUiOpCode_GradientHint: layerHint(gradientLayer(op), op); break;
            case PrUiOpCode_GradientInterpolation:
                gradientLayer(op).shape.space = PrColorSpace(op.a);
                gradientLayer(op).shape.hueMethod = PrColorHueMethod(op.b);
                break;
            case PrUiOpCode_GradientShape:
                gradientLayer(op).shape.shape = PrLayoutRadialShape(op.a);
                gradientLayer(op).shape.extent = PrLayoutRadialExtent(op.b);
                break;
            case PrUiOpCode_GradientRadii:
                gradientLayer(op).shape.extent = PrLayoutRadialExtent_Radii;
                gradientLayer(op).shape.radiusX = lengthOf(op);
                gradientLayer(op).shape.radiusY = secondLengthOf(op);
                break;
            case PrUiOpCode_GradientCenter:
                gradientLayer(op).shape.centerX = lengthOf(op);
                gradientLayer(op).shape.centerY = secondLengthOf(op);
                break;

            // Borders
            case PrUiOpCode_BorderRadius: {
                uint32_t corners = physicalCorners(op.aux, rtl);
                for (uint32_t corner = 0; corner < PrRectCorner_Count; ++corner) {
                    if (corners & (1u << corner)) {
                        decoration.radii[corner * 2] = prLayoutLengthPx(floatOf(op));
                        decoration.radii[corner * 2 + 1] = prLayoutLengthPx(floatOf(op));
                    }
                }
                decorationSet = true;
                break;
            }
            case PrUiOpCode_CornerShape: {
                uint32_t corners = physicalCorners(op.aux, rtl);
                for (uint32_t corner = 0; corner < PrRectCorner_Count; ++corner) {
                    if (corners & (1u << corner))
                        decoration.cornerShapes[corner] = floatOf(op);
                }
                decorationSet = true;
                break;
            }
            case PrUiOpCode_BorderWidth:
                setSides(box.border, physicalSides(op.aux, rtl), prLayoutUnitFromPx(floatOf(op)));
                decorationSet = true;
                break;
            case PrUiOpCode_BorderColor:
                setSides(decoration.borderColor, physicalSides(op.aux, rtl), colorOf(op));
                borderColorSet = true;
                decorationSet = true;
                break;
            case PrUiOpCode_BorderStyle:
                setSides(borderStyles, physicalSides(op.aux, rtl), PrDrawBorderStyle(op.a));
                decorationSet = true;
                break;
            case PrUiOpCode_DivideX:
            case PrUiOpCode_DivideY:
            case PrUiOpCode_DivideColor:
            case PrUiOpCode_DivideStyle: break;
            case PrUiOpCode_OutlineWidth:
                decoration.outlineWidth = prLayoutUnitFromPx(floatOf(op));
                decoration.outlineOffset = prLayoutUnitFromPx(secondFloatOf(op));
                decorationSet = true;
                break;
            case PrUiOpCode_OutlineColor: decoration.outlineColor = colorOf(op); decorationSet = true; break;
            case PrUiOpCode_OutlineStyle:
                decoration.outlineStyle = PrDrawBorderStyle(op.a);
                outlineStyleSet = true;
                decorationSet = true;
                break;

            // Effects
            case PrUiOpCode_ShadowOffset:
                if (shadowCount < kMaxShadows) {
                    shadows[shadowCount++] = PrLayoutShadow{
                        .offset = PrVec2{floatOf(op), secondFloatOf(op)},
                        .inset = op.aux != 0,
                    };
                }
                decorationSet = true;
                break;
            case PrUiOpCode_ShadowBlur:
                if (shadowCount != 0) {
                    shadows[shadowCount - 1].blur = floatOf(op);
                    shadows[shadowCount - 1].spread = secondFloatOf(op);
                }
                break;
            case PrUiOpCode_ShadowColor:
                if (shadowCount != 0)
                    shadows[shadowCount - 1].color = colorOf(op);
                break;
            // TODO: layout draws no text shadows.
            case PrUiOpCode_TextShadowOffset:
            case PrUiOpCode_TextShadowBlur:
            case PrUiOpCode_TextShadowColor: break;
            case PrUiOpCode_Opacity: effect.opacity = floatOf(op); effectSet = true; break;
            case PrUiOpCode_MixBlend:
                compositing.blendMode = PrDrawBlendMode(op.a);
                compositing.composite = PrDrawComposite(op.aux);
                compositingSet = true;
                break;
            case PrUiOpCode_MaskLayer: mask.next(); break;
            case PrUiOpCode_MaskImage: layerImage(mask.current(), op); break;
            case PrUiOpCode_MaskGradient: layerGradient(mask.current(), op); break;
            case PrUiOpCode_MaskMode: mask.current().mode = PrLayoutMaskMode(op.a); break;
            case PrUiOpCode_MaskComposite: mask.current().composite = PrDrawComposite(op.a); break;
            case PrUiOpCode_MaskClip:
                mask.current().unclipped = op.aux != 0;
                mask.current().layer.clip = PrLayoutBackgroundClip(op.a);
                break;
            case PrUiOpCode_MaskOrigin: mask.current().layer.origin = PrLayoutVisualBox(op.a); break;
            case PrUiOpCode_MaskPosition:
                mask.current().layer.positionX = lengthOf(op);
                mask.current().layer.positionY = secondLengthOf(op);
                break;
            case PrUiOpCode_MaskRepeat:
                mask.current().layer.repeatX = PrLayoutBackgroundRepeat(op.a);
                mask.current().layer.repeatY = PrLayoutBackgroundRepeat(op.b);
                break;
            case PrUiOpCode_MaskSize:
                mask.current().layer.size = PrLayoutBackgroundSize(op.aux);
                mask.current().layer.sizeX = lengthOf(op);
                mask.current().layer.sizeY = secondLengthOf(op);
                break;

            // Filters
            case PrUiOpCode_Blur:
            case PrUiOpCode_Brightness:
            case PrUiOpCode_Contrast:
            case PrUiOpCode_Grayscale:
            case PrUiOpCode_HueRotate:
            case PrUiOpCode_Invert:
            case PrUiOpCode_Saturate:
            case PrUiOpCode_Sepia: filterAmounts[filterSlot(op.code)] = floatOf(op); break;
            case PrUiOpCode_DropShadowOffset:
                dropShadow = PrLayoutFilter{
                    .kind = PrLayoutFilterKind_DropShadow,
                    .offset = PrVec2{floatOf(op), secondFloatOf(op)},
                };
                dropShadowSet = true;
                dropShadowColorSet = false;
                break;
            case PrUiOpCode_DropShadowBlur: dropShadow.sigma = floatOf(op); break;
            case PrUiOpCode_DropShadowColor:
                dropShadow.color = colorOf(op);
                dropShadowColorSet = true;
                break;
            case PrUiOpCode_BackdropBlur:
            case PrUiOpCode_BackdropBrightness:
            case PrUiOpCode_BackdropContrast:
            case PrUiOpCode_BackdropGrayscale:
            case PrUiOpCode_BackdropHueRotate:
            case PrUiOpCode_BackdropInvert:
            case PrUiOpCode_BackdropOpacity:
            case PrUiOpCode_BackdropSaturate:
            case PrUiOpCode_BackdropSepia: backdropAmounts[op.code - PrUiOpCode_BackdropBlur] = floatOf(op); break;

            // Tables
            case PrUiOpCode_BorderCollapse:
                table.borderCollapse = PrLayoutBorderCollapse(op.a);
                tableSet = true;
                break;
            case PrUiOpCode_BorderSpacing:
                table.borderSpacing[0] = prLayoutUnitFromPx(floatOf(op));
                table.borderSpacing[1] = prLayoutUnitFromPx(secondFloatOf(op));
                tableSet = true;
                break;
            case PrUiOpCode_TableLayout: table.tableLayout = PrLayoutTableLayout(op.a); tableSet = true; break;
            case PrUiOpCode_CaptionSide: table.captionSide = PrLayoutCaptionSide(op.a); tableSet = true; break;
            case PrUiOpCode_TableSpan:
                PR_ASSERT(op.a >= 1 && op.a <= kPrLayoutTableMaxColumnSpan && op.b <= kPrLayoutTableMaxRowSpan);
                table.columnSpan = uint16_t(op.a);
                table.rowSpan = uint16_t(op.b);
                tableSet = true;
                break;
            case PrUiOpCode_EmptyCells: touchColor(); color.emptyCells = PrLayoutEmptyCells(op.a); break;

            // Transitions, which closing the element reads
            case PrUiOpCode_TransitionProperty:
            case PrUiOpCode_TransitionDuration:
            case PrUiOpCode_TransitionEase:
            case PrUiOpCode_TransitionDelay:

            // Transforms
            case PrUiOpCode_BackfaceHidden: effect.backfaceHidden = op.a != 0; effectSet = true; break;
            case PrUiOpCode_Perspective:
                effect.perspective = floatOf(op);
                box.transformed = 1;
                effectSet = true;
                break;
            case PrUiOpCode_PerspectiveOrigin:
                effect.perspectiveOriginX = lengthOf(op);
                effect.perspectiveOriginY = secondLengthOf(op);
                effectSet = true;
                break;
            case PrUiOpCode_TransformOrigin:
                effect.originX = lengthOf(op);
                effect.originY = secondLengthOf(op);
                effectSet = true;
                break;
            case PrUiOpCode_TransformBox: effect.transformBox = PrLayoutTransformBox(op.a); effectSet = true; break;
            // TODO: layout flattens every child into its parent's plane; it has no preserve-3d.
            case PrUiOpCode_TransformStyle: break;
            case PrUiOpCode_Rotate: parts.rotate = floatOf(op); transformSet = true; break;
            case PrUiOpCode_RotateX:
            case PrUiOpCode_RotateY:
            case PrUiOpCode_RotateZ:
                parts.rotateAxes[op.code - PrUiOpCode_RotateX] = floatOf(op);
                transformSet = true;
                break;
            case PrUiOpCode_ScaleX:
            case PrUiOpCode_ScaleY:
            case PrUiOpCode_ScaleZ:
                parts.scale[op.code - PrUiOpCode_ScaleX] = floatOf(op);
                transformSet = true;
                break;
            case PrUiOpCode_SkewX: parts.skewX = floatOf(op); transformSet = true; break;
            case PrUiOpCode_SkewY: parts.skewY = floatOf(op); transformSet = true; break;
            case PrUiOpCode_TranslateX: parts.translateX = lengthOf(op); transformSet = true; break;
            case PrUiOpCode_TranslateY: parts.translateY = lengthOf(op); transformSet = true; break;
            case PrUiOpCode_TranslateZ: parts.translateZ = floatOf(op); transformSet = true; break;

            // Interactivity
            case PrUiOpCode_PointerEvents: touchColor(); color.pointerEvents = PrLayoutPointerEvents(op.a); break;
            case PrUiOpCode_ScrollMargin:
                setSides(scroll.margin, physicalSides(op.aux, rtl), lengthOf(op));
                scrollSet = true;
                break;
            case PrUiOpCode_ScrollPadding:
                setSides(scroll.padding, physicalSides(op.aux, rtl), lengthOf(op));
                scrollSet = true;
                break;
            // TODO: neither layout nor the scroller snaps.
            case PrUiOpCode_ScrollSnapType:
            case PrUiOpCode_ScrollSnapAlign:
            case PrUiOpCode_ScrollSnapStop: break;
            case PrUiOpCode_OverflowAnchor: box.overflowAnchor = PrLayoutOverflowAnchor(op.a); break;
            case PrUiOpCode_ScrollbarWidth: box.scrollbarWidth = PrLayoutScrollbarWidth(op.a); break;
            case PrUiOpCode_ScrollbarGutter: box.scrollbarGutter = PrLayoutScrollbarGutter(op.a); break;
            case PrUiOpCode_ScrollbarThumbColor:
                scroll.scrollbarColors[PrLayoutScrollbarColor_Thumb] = colorOf(op);
                scrollSet = true;
                break;
            case PrUiOpCode_ScrollbarTrackColor:
                // The track's color fills its edges too, as scrollbar-color's does.
                scroll.scrollbarColors[PrLayoutScrollbarColor_Track] = colorOf(op);
                scroll.scrollbarColors[PrLayoutScrollbarColor_InnerEdge] = colorOf(op);
                scroll.scrollbarColors[PrLayoutScrollbarColor_OuterEdge] = colorOf(op);
                scrollSet = true;
                break;
            case PrUiOpCode_WillChange: effect.layer = op.a != 0; effectSet = true; break;
            // The context holds the cursor, what the user may select and the color of the selection (closeElement), and
            // a text input reads its colors from its ops (prUiBuilderEdit).
            case PrUiOpCode_UserSelect:
            case PrUiOpCode_Cursor:
            case PrUiOpCode_CaretColor:
            case PrUiOpCode_SelectionColor: break;
            default: PR_ASSERT(false); break;
        }
    }

    // What takes the text's color without a color of its own, as CSS's currentcolor does: borders, decorating lines,
    // outlines, and drop shadows.
    PrColor16 current = colorRead ? color.color : prLayoutColorStyleRecord(b.tree, inherited.color).color;
    if (decorationSet) {
        if (!borderColorSet) {
            for (PrColor16& side : decoration.borderColor)
                side = current;
        }
        if (!decorationColorSet)
            decoration.textDecorationColor = current;
        // A border of no style takes no room, and one that takes no room draws nothing.
        for (uint32_t side = 0; side < PrRectSide_Count; ++side) {
            PrDrawBorderStyle style = borderStyles[side];
            if (style == PrDrawBorderStyle_None || style == PrDrawBorderStyle_Hidden)
                box.border[side] = PrLayoutUnit{0};
            decoration.borderStyle[side] = box.border[side].raw > 0 ? style : PrDrawBorderStyle_None;
        }
        if (decoration.outlineWidth.raw > 0 && !outlineStyleSet)
            decoration.outlineStyle = PrDrawBorderStyle_Solid;
        if (!columnRuleColorSet)
            decoration.columnRuleColor = current;
        if (decoration.columnRuleWidth.raw > 0 && !columnRuleStyleSet)
            decoration.columnRuleStyle = PrDrawBorderStyle_Solid;
    }
    if (shadowCount != 0)
        decoration.shadows = prLayoutShadowIntern(b.tree, shadows, shadowCount);
    PrLayoutBackgroundLayer layers[kPrUiMaxLayers];
    uint32_t backgroundCount = paintingLayers(background, layers);
    if (backgroundCount != 0) {
        decoration.backgroundLayers = prLayoutBackgroundIntern(b.tree, layers, backgroundCount);
        decorationSet = true;
    }
    PrLayoutMaskLayer maskLayers[kPrUiMaxLayers];
    uint32_t maskCount = 0;
    for (uint32_t i = 0; i < mask.count; ++i) {
        LayerParts& part = mask.parts[i];
        if (!layerPaints(part))
            continue;
        PrLayoutMaskLayer& layer = maskLayers[maskCount++];
        layer = prLayoutMaskLayerDefault();
        layer.image = part.layer;
        layer.mode = part.mode;
        layer.composite = part.composite;
        layer.unclipped = part.unclipped;
    }
    if (maskCount != 0) {
        PrLayoutMask whole{.layerCount = maskCount, .layers = maskLayers, .border = prLayoutMaskBorderDefault()};
        compositing.mask = prLayoutMaskIntern(b.tree, &whole);
        compositingSet = true;
    }
    // Containment, which a container that queries read takes as its type says.
    if (containerType == PrLayoutContainerType_InlineSize)
        contain |= PrUiContainFlag_InlineSize;
    else if (containerType == PrLayoutContainerType_Size)
        contain |= PrUiContainFlag_Size;
    box.containerType = containerType;
    box.containInline |= (contain & PrUiContainFlag_InlineSize) != 0;
    box.containBlock = (contain & PrUiContainFlag_BlockSize) != 0;
    box.containLayout = (contain & PrUiContainFlag_Layout) != 0;
    box.containPaint = (contain & PrUiContainFlag_Paint) != 0;
    if (columns != 0)
        grid.templateColumns = tracksOf(b, columns, explicitTrack(columnTrack));
    if (rows != 0)
        grid.templateRows = tracksOf(b, rows, explicitTrack(rowTrack));
    PrLayoutFilter filters[kFilterCount + 1];
    uint32_t filterCount = filtersOf(kFilterOrder, filterAmounts, kFilterCount, filters);
    if (dropShadowSet) {
        if (!dropShadowColorSet)
            dropShadow.color = current;
        filters[filterCount++] = dropShadow;
    }
    if (filterCount > 0) {
        compositing.filter = prLayoutFilterIntern(b.tree, filters, filterCount);
        box.filtered = 1;
        compositingSet = true;
    }
    PrLayoutFilter backdrop[kBackdropCount];
    uint32_t backdropCount = filtersOf(kBackdropOrder, backdropAmounts, kBackdropCount, backdrop);
    if (backdropCount > 0) {
        compositing.backdrop = prLayoutFilterIntern(b.tree, backdrop, backdropCount);
        box.filtered = 1;
        compositingSet = true;
    }
    if (transformSet) {
        effect.transform = transformOf(parts);
        box.transformed = 1;
        effectSet = true;
    }
    if (fontRead) {
        if (featuresChanged && b.fonts != nullptr)
            font.features = featuresFor(*b.fonts, featureKey);
        if (letterSpacingSet)
            font.letterSpacing = letterSpacingEm ? letterSpacing * fontKey.size : letterSpacing;
        if (wordSpacingSet)
            font.wordSpacing = wordSpacingEm ? wordSpacing * fontKey.size : wordSpacing;
    }

    PrLayoutStyle record = prLayoutStyleDefault();
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(b.tree, &box);
    if (flexSet)
        record.groups[PrLayoutGroup_Flex] = prLayoutFlexStyleIntern(b.tree, &flex);
    if (gridSet)
        record.groups[PrLayoutGroup_Grid] = prLayoutGridStyleIntern(b.tree, &grid);
    if (tableSet)
        record.groups[PrLayoutGroup_Table] = prLayoutTableStyleIntern(b.tree, &table);
    if (decorationSet)
        record.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(b.tree, &decoration);
    if (effectSet)
        record.groups[PrLayoutGroup_Effect] = prLayoutEffectStyleIntern(b.tree, &effect);
    if (compositingSet)
        record.groups[PrLayoutGroup_Compositing] = prLayoutCompositingStyleIntern(b.tree, &compositing);
    if (scrollSet)
        record.groups[PrLayoutGroup_Scroll] = prLayoutScrollStyleIntern(b.tree, &scroll);
    if (fontRead) {
        if (fontKeyChanged)
            font.font = fontFor(b, fontKey);
        record.groups[PrLayoutGroup_Font] = prLayoutFontStyleIntern(b.tree, &font);
    } else {
        record.groups[PrLayoutGroup_Font] = inherited.font;
    }
    record.groups[PrLayoutGroup_Color] = colorRead ? prLayoutColorStyleIntern(b.tree, &color) : inherited.color;
    return prLayoutStyleIntern(b.tree, &record);
}

// Returns what the builds hold of `node`, which is nothing of the round at its start.
UiBuilderState::Element& elementOf(UiBuilderState& b, PrLayoutNode node) {
    uint32_t slot = prLayoutNodeSlot(node);
    if (slot >= b.elements.count) {
        uint32_t count = b.elements.count;
        b.elements.resize(prLayoutTreeSlotCount(b.tree));
        prMemZero(b.elements.data + count, (b.elements.count - count) * sizeof(UiBuilderState::Element));
    }
    UiBuilderState::Element& e = b.elements.data[slot];
    if (e.build != b.build || e.node != node) {
        bool same = e.node == node;
        e = UiBuilderState::Element{
            .node = node,
            .lastChild = kPrLayoutNodeNone,
            .previousLast = same ? e.lastChild : kPrLayoutNodeNone,
            .build = b.build,
            .closed = kArrayMissing,
            .closedBefore = same && e.build + 1 == b.build ? e.closed : kArrayMissing,
            .rule = kNoRule,
        };
    }
    return e;
}

// Returns what an element created under `node` inherits: what the node gives if the build closed it, or else the groups
// of its record, which is another library's, or the builder's defaults at the root and for a group that the node leaves
// at layout's default.
Inherited inheritedFrom(UiBuilderState& b, const UiBuilderState::Element* PR_NULLABLE parent) {
    if (parent == nullptr)
        return Inherited{.font = b.defaultFont, .color = b.defaultColor};
    if (parent->closed != kArrayMissing)
        return b.now.closed.data[parent->closed].gives;
    PrLayoutStyle record = prLayoutStyleRecord(b.tree, prLayoutTreeFrameStyle(b.tree, parent->node));
    PrLayoutGroupIndex font = record.groups[PrLayoutGroup_Font];
    PrLayoutGroupIndex color = record.groups[PrLayoutGroup_Color];
    return Inherited{.font = font != 0 ? font : b.defaultFont, .color = color != 0 ? color : b.defaultColor};
}

// Returns the rule that the children of `parent` take, or null if they take none.
const UiBuilderState::ChildRule* PR_NULLABLE ruleOf(UiBuilderState& b, PrLayoutNode parent) {
    if (parent == kPrLayoutNodeNone)
        return nullptr;
    uint32_t rule = elementOf(b, parent).rule;
    return rule != kNoRule ? &b.childRules.data[rule] : nullptr;
}

// Returns what an op of `code` needs, wherever it applies.
constexpr StyleNeeds needOf(uint32_t code) {
    switch (code) {
        case PrUiOpCode_SpaceX:
        case PrUiOpCode_SpaceY:
        case PrUiOpCode_DivideX:
        case PrUiOpCode_DivideY: return StyleNeed_ChildRule;
        case PrUiOpCode_TransitionProperty: return StyleNeed_Transition;
        case PrUiOpCode_OverflowX:
        case PrUiOpCode_OverflowY:
        case PrUiOpCode_Cursor:
        case PrUiOpCode_UserSelect: return StyleNeed_Context;
        case PrUiOpCode_SelectionColor: return StyleNeed_Context | StyleNeed_Selection;
        default: return 0;
    }
}

// Returns what the `count` ops at `ops` need.
StyleNeeds needsOf(const PrUiOp* PR_NULLABLE ops, uint32_t count) {
    static constexpr struct Table {
        StyleNeeds needs[PrUiOpCode_Count] = {};

        constexpr Table() {
            for (uint32_t code = 0; code < PrUiOpCode_Count; ++code)
                needs[code] = needOf(code);
        }
    } kTable;
    StyleNeeds needs = 0;
    PrUiWhere where = 0;
    for (uint32_t i = 0; i < count; ++i) {
        needs |= kTable.needs[ops[i].code];
        where |= ops[i].where;
    }
    if (where != PrUiWhere_Always)
        needs |= StyleNeed_Place;
    if ((where & PrUiWhere_Children) != 0)
        needs |= StyleNeed_ChildRule;
    return needs;
}

// Appends to the build's ops the style that the open element has where it is: those of its own ops, the `count` from
// the start of its style, that apply to it at its place among its parent's children, then those of `rule`, its parent's
// for its children, that do, which override its own. Returns whether an op waits on whether the element is the last
// child.
bool placeOps(UiBuilderState& b, uint32_t count, const UiBuilderState::ChildRule* PR_NULLABLE rule) {
    bool waits = false;
    auto keep = [&](PrUiOp op) {
        waits = waits || forLast(op.where);
        if (applies(op.where, b.openIndex, b.openLast))
            b.now.ops.push(op);
    };
    for (uint32_t i = 0; i < count; ++i) {
        PrUiOp op = b.now.ops.data[b.openFirst + i];
        if ((op.where & PrUiWhere_Children) == 0)
            keep(op);
    }
    for (uint32_t i = 0; rule != nullptr && i < rule->tailCount; ++i)
        keep(b.tailOps.data[rule->tailFirst + i]);
    return waits;
}

// Keeps what the children of the open element take from its style, for the round's children of it that follow: from the
// space and divide ops of its style where it is, the `count` ops at `ops`, and from those of the `given` ops that its
// build gave it that are for its children.
void keepChildRule(UiBuilderState& b, const PrUiOp* ops, uint32_t count, uint32_t given) {
    PrLayoutLength space[2] = {prLayoutLengthPx(0), prLayoutLengthPx(0)};
    float divide[2] = {0, 0};
    bool spaced[2] = {false, false};
    bool divided[2] = {false, false};
    PrColor16 divideColor{};
    bool colorSet = false;
    PrDrawBorderStyle divideStyle = PrDrawBorderStyle_Solid;
    bool styleSet = false;
    for (uint32_t i = 0; i < count; ++i) {
        const PrUiOp& op = ops[i];
        switch (op.code) {
            case PrUiOpCode_SpaceX:
            case PrUiOpCode_SpaceY:
                space[op.code - PrUiOpCode_SpaceX] = lengthOf(op);
                spaced[op.code - PrUiOpCode_SpaceX] = true;
                break;
            case PrUiOpCode_DivideX:
            case PrUiOpCode_DivideY:
                divide[op.code - PrUiOpCode_DivideX] = floatOf(op);
                divided[op.code - PrUiOpCode_DivideX] = true;
                break;
            case PrUiOpCode_DivideColor: divideColor = colorOf(op); colorSet = true; break;
            case PrUiOpCode_DivideStyle: divideStyle = PrDrawBorderStyle(op.a); styleSet = true; break;
            default: break;
        }
    }
    UiBuilderState::ChildRule rule{.parent = b.open};
    constexpr PrUiSideFlags kBefore[2] = {PrUiSideFlag_Start, PrUiSideFlag_Top};
    for (uint32_t axis = 0; axis < 2; ++axis) {
        if (spaced[axis])
            rule.ops[rule.opCount++] = prUiOpMargin(kBefore[axis], space[axis]);
        if (!divided[axis])
            continue;
        rule.ops[rule.opCount++] = prUiOpBorderWidth(kBefore[axis], divide[axis]);
        if (colorSet) {
            PrUiOp border = prUiOpFromWords(PrUiOpCode_BorderColor, 0, 0, kBefore[axis]);
            setColor(border, divideColor);
            rule.ops[rule.opCount++] = border;
        }
        if (styleSet)
            rule.ops[rule.opCount++] = prUiOpBorderStyle(kBefore[axis], divideStyle);
    }
    PR_ASSERT(rule.opCount <= kMaxChildOps);
    rule.tailFirst = b.tailOps.count;
    for (uint32_t i = 0; i < given; ++i) {
        PrUiOp op = b.now.ops.data[b.openFirst + i];
        if ((op.where & PrUiWhere_Children) == 0)
            continue;
        op.where = PrUiWhere(op.where & ~PrUiWhere_Children);
        b.tailOps.push(op);
        ++rule.tailCount;
    }
    UiBuilderState::Element& element = elementOf(b, b.open);
    if (element.rule != kNoRule) {
        b.childRules.data[element.rule] = rule;
    } else if (rule.opCount != 0 || rule.tailCount != 0) {
        element.rule = b.childRules.count;
        b.childRules.push(rule);
    }
}

// Sets the content of the open element, a replaced one, if it is a path element, in the color that its record resolves
// to if its path is in the current color.
void setPathContent(UiBuilderState& b, PrLayoutStyleIndex record) {
    for (uint32_t i = b.paths.count; i-- > 0;) {
        const UiBuilderState::PathElement& element = b.paths.data[i];
        if (element.node != b.open)
            continue;
        PrLayoutContent content{};
        content.kind = PrLayoutContentKind_Path;
        content.path = element.path;
        content.path.parts = b.pathParts.data + element.firstPart;
        if (element.currentColor) {
            PrLayoutGroupIndex color = prLayoutStyleRecord(b.tree, record).groups[PrLayoutGroup_Color];
            content.path.color = prLayoutColorStyleRecord(b.tree, color).color;
        }
        prLayoutTreeFrameSetContent(b.tree, b.open, &content);
        return;
    }
}

// Keeps in `closed` what its ops at `ops` set in the context: whether it scrolls, its cursor, and what of its text the
// user may select.
void contextOf(UiBuilderState::Closed& closed, const PrUiOp* PR_NULLABLE ops, uint32_t count) {
    PrLayoutOverflow overflow[2] = {PrLayoutOverflow_Visible, PrLayoutOverflow_Visible};
    for (uint32_t i = 0; i < count; ++i) {
        const PrUiOp& op = ops[i];
        switch (op.code) {
            case PrUiOpCode_OverflowX: overflow[0] = PrLayoutOverflow(op.a); break;
            case PrUiOpCode_OverflowY: overflow[1] = PrLayoutOverflow(op.a); break;
            case PrUiOpCode_Cursor: closed.cursor = PrAppCursor(op.a); break;
            case PrUiOpCode_UserSelect: closed.select = PrUiUserSelect(op.a); break;
            default: break;
        }
    }
    for (PrLayoutOverflow axis : overflow) {
        if (axis == PrLayoutOverflow_Scroll || axis == PrLayoutOverflow_Auto)
            closed.needs |= StyleNeed_Scroll;
    }
}

// Sets the context's state of the open element, which closes as `closed` with the ops at `ops`.
void setContextState(UiBuilderState& b, const UiBuilderState::Closed& closed, const PrUiOp* PR_NULLABLE ops) {
    if ((closed.needs & StyleNeed_Scroll) != 0)
        prUiAddFlags(b.ui, b.open, PrUiFlag_Scrollable);
    if (closed.cursor != kNotSet)
        prUiSetCursor(b.ui, b.open, closed.cursor);
    if (closed.select != kNotSet)
        prUiSetUserSelect(b.ui, b.open, closed.select);
    if ((closed.needs & StyleNeed_Selection) == 0)
        return;
    for (uint32_t i = closed.placedCount; i-- > 0;) {
        if (ops[i].code == PrUiOpCode_SelectionColor)
            return prUiSetSelectionColor(b.ui, b.open, prColorFromColor16(colorOf(ops[i])));
    }
}

// Returns whether `was`, the open element in the build before, had the style of the `count` ops at `ops`, and inherited
// what it does now.
bool hadStyle(const UiBuilderState& b, const UiBuilderState::Closed& was, const PrUiOp* ops, uint32_t count) {
    return was.placedCount == count && was.kind == b.openKind && was.inherited == b.openInherits &&
        prMemEquals(b.last.ops.data + was.placedFirst, ops, count * sizeof(PrUiOp));
}

// Takes the ops that the open element's setters stored into the build's count of its ops.
void takeOps(UiBuilderState& b) {
    if (b.open != kPrLayoutNodeNone)
        b.now.ops.count = uint32_t(b.next - b.now.ops.data);
}

// Makes room in the build's ops for `count` more of the open element's, and some after them.
void giveRoom(UiBuilderState& b, uint32_t count) {
    constexpr uint32_t kRoom = 32;
    RawArray<PrUiOp>& ops = b.now.ops;
    if (ops.capacity - ops.count < count + kRoom)
        ops.reserve(ops.count + count + kRoom);
    b.next = ops.data + ops.count;
    b.end = ops.data + ops.capacity;
}

// Closes the open element as `closed`, with its record.
void closeWith(UiBuilderState& b, UiBuilderState::Element& element, const UiBuilderState::Closed& closed) {
    element.closed = b.now.closed.count;
    b.now.closed.push(closed);
    prLayoutTreeFrameSetStyle(b.tree, b.open, closed.record);
    if (closed.kind == UiKind_Replaced)
        setPathContent(b, closed.record);
    b.open = kPrLayoutNodeNone;
    b.next = b.end = nullptr;
}

// Closes the open element, whose style is not simply the one that it had in the build before, `was`: styles it where it
// is among its parent's children, keeps what its children take, and makes its record, or takes the one that it had if
// what applies to it is the same and no transition moves it. The parent of an element whose ops wait on whether it is
// the last child is settled at the build's end (settleLast).
PR_NOINLINE void closeChanged(UiBuilderState& b, const UiBuilderState::Closed* PR_NULLABLE was) {
    PrLayoutNode parent = b.openParent;
    Inherited inherited = b.openInherits;
    const UiBuilderState::ChildRule* rule = b.openRule != kNoRule ? &b.childRules.data[b.openRule] : nullptr;
    uint32_t given = b.now.ops.count - b.openFirst;
    uint32_t first = b.openFirst;
    uint32_t count = given;
    const PrUiOp* ops = b.now.ops.data + first;
    StyleNeeds needs = needsOf(ops, count);
    if (rule != nullptr || (needs & StyleNeed_Place) != 0) {
        first = b.now.ops.count;
        bool waits = placeOps(b, given, rule);
        count = b.now.ops.count - first;
        ops = b.now.ops.data + first;
        needs |= needsOf(ops, count) | StyleNeed_Place;
        if (waits && parent != kPrLayoutNodeNone && !elementOf(b, parent).settles) {
            elementOf(b, parent).settles = true;
            b.settling.push(prLayoutNodeSlot(parent));
        }
    }
    bool had = was != nullptr && hadStyle(b, *was, ops, count);
    // An element that is open again may have had a rule that its style no longer gives.
    if ((needs & StyleNeed_ChildRule) != 0 || elementOf(b, b.open).rule != kNoRule)
        keepChildRule(b, ops, count, given);

    UiBuilderState::Closed closed{
        .node = b.open,
        .kind = b.openKind,
        .needs = needs,
        .cursor = kNotSet,
        .select = kNotSet,
        .index = b.openIndex,
        .first = b.openFirst,
        .count = given,
        .placedFirst = first,
        .placedCount = count,
        .tweenFirst = b.now.tweens.count,
        .inherited = inherited,
    };
    if ((needs & StyleNeed_Context) != 0) {
        contextOf(closed, ops, count);
        setContextState(b, closed, ops);
    }
    if (had && was->tweenCount == 0) {
        closed.record = was->record;
        closed.gives = was->gives;
    } else {
        // The build keeps the values that the transition moves toward.
        if (was != nullptr && (needs & StyleNeed_Transition) != 0) {
            b.tweened.clear();
            b.tweened.append(ops, count);
            tweenOps(b, b.tweened.data, count, transitionOf(ops, count), was);
            ops = b.tweened.data;
            closed.tweenCount = b.now.tweens.count - closed.tweenFirst;
        }
        closed.record = recordOf(b, ops, count, inherited);
        PrLayoutStyle record = prLayoutStyleRecord(b.tree, closed.record);
        closed.gives = Inherited{
            .font = record.groups[PrLayoutGroup_Font],
            .color = record.groups[PrLayoutGroup_Color],
        };
    }
    closeWith(b, elementOf(b, b.open), closed);
}

// Closes the open element, and gives it its record. An element with the style that it had in the build before takes the
// record that it had, without a look at its ops, unless its place decides some of them or a transition moves it.
void closeElement(UiBuilderState& b) {
    if (b.open == kPrLayoutNodeNone)
        return;
    takeOps(b);
    UiBuilderState::Element& element = elementOf(b, b.open);
    const UiBuilderState::Closed* was =
        element.closedBefore != kArrayMissing ? &b.last.closed.data[element.closedBefore] : nullptr;
    uint32_t count = b.now.ops.count - b.openFirst;
    const PrUiOp* ops = b.now.ops.data + b.openFirst;
    constexpr StyleNeeds kStyled = StyleNeed_Place | StyleNeed_ChildRule;
    if (was == nullptr || (was->needs & kStyled) != 0 || was->tweenCount != 0 || b.openRule != kNoRule ||
            element.closed != kArrayMissing || !hadStyle(b, *was, ops, count))
        return closeChanged(b, was);
    if ((was->needs & StyleNeed_Context) != 0)
        setContextState(b, *was, ops);
    UiBuilderState::Closed closed = *was;
    closed.index = b.openIndex;
    closed.first = closed.placedFirst = b.openFirst;
    closeWith(b, element, closed);
}

// Makes `node` the open element, with an empty style, at `index` among the children of `parent`, or a root.
void openStyle(UiBuilderState& b, const UiBuilderState::Element* PR_NULLABLE parent, PrLayoutNode node, UiKind kind,
        uint32_t index) {
    PR_ASSERT(b.open == kPrLayoutNodeNone);
    b.open = node;
    b.openParent = parent != nullptr ? parent->node : kPrLayoutNodeNone;
    b.openKind = kind;
    b.openIndex = index;
    b.openFirst = b.now.ops.count;
    b.openInherits = inheritedFrom(b, parent);
    b.openLast = parent == nullptr || parent->previousLast == node;
    bool tail = parent != nullptr && parent->rule != kNoRule && b.childRules.data[parent->rule].tailCount != 0;
    b.openRule = tail ? parent->rule : kNoRule;
    giveRoom(b, 0);
}

// Opens the build's closed element at `at` again, with the style that its build gave it. No element is open.
void reopenAt(UiBuilderState& b, uint32_t at) {
    UiBuilderState::Closed c = b.now.closed.data[at];
    b.now.closed.data[at].node = kPrLayoutNodeNone;
    PrLayoutNode parent = prLayoutTreeFrameParent(b.tree, c.node);
    openStyle(b, parent != kPrLayoutNodeNone ? &elementOf(b, parent) : nullptr, c.node, c.kind, c.index);
    giveRoom(b, c.count);
    prMemCopy(b.next, b.now.ops.data + c.first, c.count * sizeof(PrUiOp));
    b.next += c.count;
}

// Closes the open element, and opens `node` again, an element that the round closed, with the style that it had.
void reopen(UiBuilderState& b, PrLayoutNode node) {
    closeElement(b);
    uint32_t at = elementOf(b, node).closed;
    PR_ASSERT(at != kArrayMissing);
    reopenAt(b, at);
}

// Styles `node` again where it is now, as the last child of its parent if `last`, if the round closed it and its style,
// or `tail`, the ops of its parent's rule, waits on whether it is. The round built what is under it on what it gave, so
// if that changes, the build runs again in another round of the frame.
void restyle(UiBuilderState& b, PrLayoutNode node, bool last, bool tail) {
    if (node == kPrLayoutNodeNone)
        return;
    uint32_t slot = prLayoutNodeSlot(node);
    if (slot >= b.elements.count || b.elements.data[slot].node != node || b.elements.data[slot].build != b.build)
        return;
    uint32_t at = b.elements.data[slot].closed;
    if (at == kArrayMissing)
        return;
    UiBuilderState::Closed closed = b.now.closed.data[at];
    if (!tail && !readsLast(b.now.ops.data + closed.first, closed.count))
        return;
    reopenAt(b, at);
    b.openLast = last;
    closeElement(b);
    if (b.now.closed.last().gives != closed.gives)
        prUiRequestRound(b.ui, PrUiRoundTiming_ThisFrame);
}

// Settles which child is the last of each parent whose children have ops that wait on whether a child is the last, each
// of which closed as the last if it was the last that the parent's children had before. If another child is the last
// now, the child that is and the child that was are styled again where they are (restyle).
void settleLast(UiBuilderState& b) {
    for (uint32_t slot : b.settling) {
        UiBuilderState::Element parent = b.elements.data[slot];
        if (parent.lastChild == parent.previousLast)
            continue;
        const UiBuilderState::ChildRule* rule = ruleOf(b, parent.node);
        bool tail = rule != nullptr && readsLast(b.tailOps.data + rule->tailFirst, rule->tailCount);
        restyle(b, parent.lastChild, true, tail);
        restyle(b, parent.previousLast, false, tail);
    }
    b.settling.clear();
}

// Ends the round's build, after the calls that the build deferred later, which may open its elements again: closes the
// last element, collects the paths that the round's elements no longer draw, if it created paths, and makes the build
// the one before the next.
void endBuild(void* PR_NULLABLE context, PrUi*) {
    UiBuilderState& b = *static_cast<UiBuilderState*>(context);
    closeElement(b);
    settleLast(b);
    // The tree keeps clones of the parts' paths, so once the round's elements have their content, a collection keeps
    // the paths in use and frees those whose content changed, as a wire's does when its data changes in every frame.
    if (b.paths.count != 0 && b.fonts != nullptr)
        prPathCacheCollect(b.fonts->paths);
    UiBuilderState::Build before = b.last;
    b.last = b.now;
    b.now = before;
    b.now.closed.clear();
    b.now.ops.clear();
    b.now.tweens.clear();
    b.childRules.clear();
    b.tailOps.clear();
    ++b.build;
    b.paths.clear();
    b.pathParts.clear();
    b.ending = false;
}

// Defers the end of the round's build, unless the round deferred it already.
void deferEnd(UiBuilderState& b) {
    if (b.ending)
        return;
    b.ending = true;
    prUiDefer(b.ui, endBuild, &b);
}

// Returns the record of a scrim of `color`, which covers what is beneath a modal dialog: a block that draws `color`.
PrLayoutStyleIndex scrimRecord(UiBuilderState& b, PrColor color) {
    PrLayoutDecorationStyle decoration = prLayoutDecorationStyleDefault();
    decoration.background = prColor16FromColor(color);
    PrLayoutStyle record = prLayoutStyleDefault();
    record.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(b.tree, &decoration);
    return prLayoutStyleIntern(b.tree, &record);
}

// Opens `node`, an element that the round created under `parent`, with the ops that it takes for the space and the
// divide between it and the child before it. The build's end closes it if nothing else does first.
void openChild(UiBuilderState& b, PrLayoutNode parent, PrLayoutNode node, UiKind kind) {
    deferEnd(b);
    if (parent == kPrLayoutNodeNone)
        return openStyle(b, nullptr, node, kind, 0);
    UiBuilderState::Element& p = elementOf(b, parent);
    uint32_t index = p.childCount++;
    p.lastChild = node;
    openStyle(b, &p, node, kind, index);
    if (index != 0 && p.rule != kNoRule) {
        const UiBuilderState::ChildRule& r = b.childRules.data[p.rule];
        prMemCopy(b.next, r.ops, r.opCount * sizeof(PrUiOp));
        b.next += r.opCount;
    }
}

// Closes the open element, and creates an element of `kind` under `parent`, and opens it.
PrLayoutNode openElement(UiBuilderState& b, PrLayoutNode parent, PrUiKey key, UiKind kind, bool movable) {
    closeElement(b);
    PrLayoutNode node = movable ? prUiMovableElement(b.ui, parent, key, 0, 0) : prUiElement(b.ui, parent, key, 0, 0);
    openChild(b, parent, node, kind);
    return node;
}

// Creates the round's portal of `desc` with input `flags`, and returns the element that holds its content, which a
// press focuses, and which takes focus as the portal opens unless `keepFocus` (PrUiPortalDesc::takesFocus), so that the
// keys that it claims, such as Escape, reach it whatever had focus before.
PrLayoutNode portalContent(UiBuilderState& b, PrUiKey key, PrUiPortalDesc desc, PrUiFlags flags, bool keepFocus) {
    closeElement(b);
    desc.takesFocus = !keepFocus;
    PrLayoutNode portal = prUiPortal(b.ui, key, &desc, flags);
    PrLayoutNode content = openElement(b, portal, 0, UiKind_Div, false);
    if (!keepFocus)
        prUiAddFlags(b.ui, content, PrUiFlag_PressFocus);
    return content;
}

// Adds `family` to the resources' families, with a copy of its name that stays in place until the resources are freed.
void addFamily(UiResourcesState& r, PrFontFamily family) {
    PrStringView name = family.name;
    if (name.size != 0)
        family.name = PrStringView{r.names.copy(name.data, uint32_t(name.size)), name.size};
    else
        family.name = PrStringView{};
    r.families.push(family);
}

// Returns the index of `family` among the resources' families, which it joins on its first use.
uint16_t familyIndex(UiResourcesState& r, PrFontFamily family) {
    for (uint32_t i = 0; i < r.families.count; ++i) {
        const PrFontFamily& f = r.families.data[i];
        if (f.generic == family.generic && f.name == family.name)
            return uint16_t(i);
    }
    addFamily(r, family);
    return uint16_t(r.families.count - 1);
}

// Frees the paths of the resources' cache that no content holds (prPathCacheCollect), as a round that builds path
// elements ends. Returns the easing along the cubic Bézier curve through (x1, y1) and (x2, y2).
PrLayoutEasing bezier(double x1, double y1, double x2, double y2) {
    return PrLayoutEasing{.x1 = x1, .y1 = y1, .x2 = x2, .y2 = y2, .kind = PrLayoutEasingKind_CubicBezier};
}

// Returns the transform list of a rotation by `radians` about the z axis.
PrLayoutTransformList rotation(float radians) {
    PrLayoutTransformList list{.count = 1};
    list.functions[0] = PrLayoutTransformFunction{.values = {0, 0, 1, radians}, .kind = PrLayoutTransformKind_Rotate};
    return list;
}

// Returns the transform list of a scale by `factor` along x and y.
PrLayoutTransformList scaling(float factor) {
    PrLayoutTransformList list{.count = 1};
    list.functions[0] = PrLayoutTransformFunction{.values = {factor, factor, 1}, .kind = PrLayoutTransformKind_Scale};
    return list;
}

// Returns the transform list of a translation down by `height`, a fraction of the reference box's height.
PrLayoutTransformList lowering(float height) {
    PrLayoutTransformList list{.count = 1};
    list.functions[0].kind = PrLayoutTransformKind_Translate;
    list.functions[0].values[4] = height;
    return list;
}

// Returns the transform list of `away`'s translation, then its scale, or of none for `home`, with the same functions,
// so that the two interpolate function by function.
PrLayoutTransformList awayTransform(const PrUiAway& away, bool home) {
    PrLayoutTransformList list{.count = 2};
    list.functions[0].kind = PrLayoutTransformKind_Translate;
    list.functions[1] = PrLayoutTransformFunction{.values = {1, 1, 1}, .kind = PrLayoutTransformKind_Scale};
    if (home)
        return list;
    PrLayoutLength axes[2] = {away.translateX, away.translateY};
    for (uint32_t axis = 0; axis < 2; ++axis) {
        uint32_t word = axes[axis].bits;
        if (prLayoutWordKind(word) == PrLayoutWordKind_Px)
            list.functions[0].values[axis] = prLayoutUnitToPx(prLayoutWordPxValue(word));
        else if (prLayoutWordKind(word) == PrLayoutWordKind_Percent)
            list.functions[0].values[3 + axis] = prLayoutWordPercentValue(word) / 100;
    }
    list.functions[1].values[0] = away.scale;
    list.functions[1].values[1] = away.scale;
    return list;
}

// Animates the open element between `away` and home, from away for `in` and to it otherwise, along `animation`.
void animateAway(PrUiBuilder* builder, const PrUiAnimation& animation, const PrUiAway& away, bool in) {
    PrLayoutEffectTiming timing = prLayoutEffectTimingDefault();
    timing.delay = animation.delay;
    timing.duration = animation.duration;
    timing.iterations = animation.iterations;
    timing.direction = animation.alternate ? PrLayoutPlaybackDirection_Alternate : PrLayoutPlaybackDirection_Normal;
    timing.easing = animation.easing;
    timing.fill = in ? PrLayoutFill_Backwards : PrLayoutFill_Forwards;
    PrClockTime now = prUiCurrentRound(prUiBuilderUi(builder))->time;
    if (in && prLayoutEffectTimingCompute(&timing, now - animation.start, 1, false).phase == PrLayoutEffectPhase_After)
        return;
    PrLayoutTrack track{.playback = prLayoutPlaybackDefault(), .timing = timing, .keyframeCount = 2};
    track.playback.startTime = animation.start - prUiTimelineOrigin(prUiBuilderUi(builder));
    if (away.opacity != 1) {
        const PrLayoutKeyframe frames[] = {
            {.opacity = in ? away.opacity : 1, .easing = prLayoutEasingLinear()},
            {.offset = 1, .opacity = in ? 1 : away.opacity},
        };
        track.effect = PrLayoutEffect_Opacity;
        track.keyframes = frames;
        prUiBuilderAnimate(builder, track);
    }
    uint32_t still = prLayoutLengthPx(0).bits;
    if (away.scale != 1 || away.translateX.bits != still || away.translateY.bits != still) {
        const PrLayoutKeyframe frames[] = {
            {.transform = awayTransform(away, !in), .easing = prLayoutEasingLinear()},
            {.offset = 1, .transform = awayTransform(away, in)},
        };
        track.effect = PrLayoutEffect_Transform;
        track.keyframes = frames;
        prUiBuilderAnimate(builder, track);
    }
}

// Animates `effect` of the open element through `frames`, from zero on the context's timeline, once every
// `milliseconds` forever.
void repeat(PrUiBuilder* builder, PrLayoutEffect effect, const PrLayoutKeyframe* frames, uint32_t count,
        double milliseconds, float frameRate) {
    PrLayoutTrack track{
        .effect = effect,
        .playback = prLayoutPlaybackDefault(),
        .timing = prLayoutEffectTimingDefault(),
        .keyframes = frames,
        .keyframeCount = count,
        .frameRate = frameRate,
    };
    track.playback.startTime = 0;
    track.timing.duration = milliseconds;
    track.timing.iterations = kPrF64Infinity;
    prUiBuilderAnimate(builder, track);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrUiResources : UiResourcesState {};
struct PrUiBuilder : UiBuilderState {};

PrUiResourcesDesc prUiResourcesDescDefault(PrFontSet* PR_NULLABLE fonts) {
    return PrUiResourcesDesc{
        .fonts = fonts,
        .sans = prFontFamilyGeneric(PrFontGeneric_SystemUi),
        .serif = prFontFamilyGeneric(PrFontGeneric_Serif),
        .mono = prFontFamilyGeneric(PrFontGeneric_Monospace),
    };
}

PrUiResources* prUiResourcesCreate(const PrUiResourcesDesc* desc) {
    PrUiResources* resources = allocZeroed<PrUiResources>();
    resources->set = desc->fonts;
    resources->ownsPaths = desc->paths == nullptr;
    resources->paths = desc->paths != nullptr ? desc->paths : prPathCacheCreate();
    // The default, serif and monospaced families are always the first three, even when two of them are the same.
    const PrFontFamily first[] = {desc->sans, desc->serif, desc->mono};
    for (const PrFontFamily& family : first)
        addFamily(*resources, family);
    return resources;
}

void prUiResourcesDestroy(PrUiResources* PR_NULLABLE resources) {
    if (resources == nullptr)
        return;
    for (uint32_t i = 0; i < resources->made.count; ++i)
        prTextFontRelease(resources->made.data[i].font);
    for (uint32_t i = 0; i < resources->features.count; ++i)
        prTextFeatureSetRelease(resources->features.data[i].features);
    resources->made.reset();
    resources->families.reset();
    resources->names.reset();
    resources->features.reset();
    if (resources->ownsPaths)
        prPathCacheDestroy(resources->paths);
    prMemoryFree(resources);
}

const PrPath* prUiResourcesPath(PrUiResources* resources, PrStringView data) {
    return prPathCacheFind(resources->paths, data);
}

PrFontFamily prUiResourcesSans(const PrUiResources* resources) {
    return resources->families.data[0];
}

PrFontFamily prUiResourcesSerif(const PrUiResources* resources) {
    return resources->families.data[1];
}

PrFontFamily prUiResourcesMono(const PrUiResources* resources) {
    return resources->families.data[2];
}

PrUiBuilderDesc prUiBuilderDescDefault(PrUi* ui) {
    return PrUiBuilderDesc{.ui = ui, .textSize = 16, .fontWeight = 400, .textColor = PrColor{0, 0, 0, 1}};
}

PrUiBuilder* prUiBuilderCreate(const PrUiBuilderDesc* desc) {
    PrUiBuilder* b = allocZeroed<PrUiBuilder>();
    b->ui = desc->ui;
    b->tree = prUiTree(desc->ui);
    b->fonts = desc->resources;
    b->defaultKey = UiFontKey{.size = desc->textSize, .weight = desc->fontWeight, .width = kPrFontWidthNormal};
    b->open = kPrLayoutNodeNone;
    b->build = 1;
    PrLayoutFontStyle font = prLayoutFontStyleDefault();
    font.font = fontFor(*b, b->defaultKey);
    b->defaultFont = prLayoutFontStyleIntern(b->tree, &font);
    prLayoutGroupRetain(b->tree, PrLayoutGroup_Font, b->defaultFont);
    PrLayoutColorStyle color = prLayoutColorStyleDefault();
    color.color = prColor16FromColor(desc->textColor);
    b->defaultColor = prLayoutColorStyleIntern(b->tree, &color);
    prLayoutGroupRetain(b->tree, PrLayoutGroup_Color, b->defaultColor);
    return b;
}

void prUiBuilderDestroy(PrUiBuilder* PR_NULLABLE builder) {
    if (builder == nullptr)
        return;
    PR_ASSERT(builder->open == kPrLayoutNodeNone);
    prUiForget(builder->ui, builder);
    prLayoutGroupRelease(builder->tree, PrLayoutGroup_Font, builder->defaultFont);
    prLayoutGroupRelease(builder->tree, PrLayoutGroup_Color, builder->defaultColor);
    UiBuilderState::Build* builds[] = {&builder->now, &builder->last};
    for (UiBuilderState::Build* build : builds) {
        build->closed.reset();
        build->ops.reset();
        build->tweens.reset();
    }
    builder->childRules.reset();
    builder->tailOps.reset();
    builder->elements.reset();
    builder->settling.reset();
    builder->tweened.reset();
    builder->paths.reset();
    builder->pathParts.reset();
    prMemoryFree(builder);
}

PrUi* prUiBuilderUi(const PrUiBuilder* builder) {
    return builder->ui;
}

PrLayoutTree* prUiBuilderTree(const PrUiBuilder* builder) {
    return builder->tree;
}

PrUiResources* PR_NULLABLE prUiBuilderResources(const PrUiBuilder* builder) {
    return static_cast<PrUiResources*>(builder->fonts);
}

PrLayoutNode prUiBuilderDiv(PrUiBuilder* builder, PrLayoutNode parent, PrUiKey key) {
    return openElement(*builder, parent, key, UiKind_Div, false);
}

PrLayoutNode prUiBuilderSpan(PrUiBuilder* builder, PrLayoutNode parent, PrUiKey key) {
    return openElement(*builder, parent, key, UiKind_Span, false);
}

PrLayoutNode prUiBuilderWindow(PrUiBuilder* builder, PrColor background) {
    PrUi* ui = prUiBuilderUi(builder);
    PrAppInsets safe = prUiSafeArea(ui);
    PrLayoutNode root = prUiBuilderDiv(builder, kPrLayoutNodeNone, 0);
    PrUiOp ops[] = {
        prUiOpWidth(prLayoutLengthPercent(100)),
        prUiOpHeight(prLayoutLengthPercent(100)),
        prUiOpPadding(PrUiSideFlag_Top, prLayoutLengthPx(safe.top)),
        prUiOpPadding(PrUiSideFlag_Right, prLayoutLengthPx(safe.right)),
        prUiOpPadding(PrUiSideFlag_Bottom, prLayoutLengthPx(safe.bottom)),
        prUiOpPadding(PrUiSideFlag_Left, prLayoutLengthPx(safe.left)),
    };
    prUiBuilderOps(builder, ops, countOf(ops));
    prUiBuilderOverflow(builder, PrLayoutOverflow_Clip, PrLayoutOverflow_Clip);
    if (prUiBackdrop(ui) == PrAppWindowBackdrop_Opaque)
        prUiBuilderOp(builder, prUiOpBackgroundColor(background));
    return root;
}

PrLayoutNode prUiBuilderMovable(PrUiBuilder* builder, PrLayoutNode parent, PrUiKey key) {
    return openElement(*builder, parent, key, UiKind_Div, true);
}

PrLayoutNode prUiBuilderReplaced(PrUiBuilder* builder, PrLayoutNode parent, PrUiKey key) {
    closeElement(*builder);
    PrLayoutNode node = prLayoutTreeFrameReplaced(builder->tree, parent, prUiLayoutKey(builder->ui, parent, key), 0);
    openChild(*builder, parent, node, UiKind_Replaced);
    return node;
}

PrLayoutNode prUiBuilderPath(PrUiBuilder* builder, PrLayoutNode parent, PrUiPath path, PrUiKey key) {
    PrLayoutNode element = prUiBuilderReplaced(builder, parent, key);
    PrLayoutTree* tree = builder->tree;
    PrLayoutNaturalSize natural{
        .width = prLayoutUnitFromPx(path.viewBox.x),
        .height = prLayoutUnitFromPx(path.viewBox.y),
        .ratio = path.viewBox.y > 0 ? path.viewBox.x / path.viewBox.y : 0,
    };
    prLayoutTreeFrameSetNaturalSize(tree, element, natural);
    PrUiResources* resources = prUiBuilderResources(builder);
    PR_ASSERT(resources != nullptr);
    // Closing the element sets its content, once its style gives the current color.
    RawArray<PrLayoutPathPart>& parts = builder->pathParts;
    uint32_t first = parts.count;
    for (uint32_t i = 0; i < path.partCount; ++i) {
        const PrUiPathPart& part = path.parts[i];
        parts.push(PrLayoutPathPart{.path = prUiResourcesPath(resources, part.data), .strokeWidth = part.strokeWidth});
    }
    builder->paths.push(UiBuilderState::PathElement{
        .node = element,
        .path = PrLayoutPath{
            .partCount = path.partCount,
            .viewBox = path.viewBox,
            .color = prColor16FromColor(path.color),
            .rule = path.rule,
            .join = path.join,
            .cap = path.cap,
        },
        .firstPart = first,
        .currentColor = path.currentColor,
    });
    return element;
}

PrUiImage prUiImageDefault(const PrTextureSource* source) {
    return PrUiImage{
        .source = source,
        .rendering = PrLayoutImageRendering_Auto,
        .priority = PrTextureCachePriority_Normal,
        .upright = true,
    };
}

PrLayoutNode prUiBuilderImage(PrUiBuilder* builder, PrLayoutNode parent, PrUiImage image, PrUiKey key) {
    PrLayoutNode element = prUiBuilderReplaced(builder, parent, key);
    PrLayoutTree* tree = builder->tree;
    const PrTextureDesc* desc = prTextureSourceDesc(image.source);
    PrUVec2 extent = image.upright ? prTextureDescDisplayedExtent(desc) : desc->extent;
    PrLayoutNaturalSize natural{
        .width = prLayoutUnitFromPx(float(extent.x)),
        .height = prLayoutUnitFromPx(float(extent.y)),
        .ratio = extent.y != 0 ? float(extent.x) / float(extent.y) : 0,
    };
    prLayoutTreeFrameSetNaturalSize(tree, element, natural);
    PrLayoutContent content{};
    content.kind = PrLayoutContentKind_Image;
    content.image = image.source;
    content.limit = image.limit;
    content.rendering = image.rendering;
    content.priority = image.priority;
    content.still = image.still;
    content.timeline = image.timeline;
    content.upright = image.upright;
    prLayoutTreeFrameSetContent(tree, element, &content);
    return element;
}

PrLayoutNode prUiBuilderDrawing(PrUiBuilder* builder, PrLayoutNode parent, PrUiDrawing drawing, PrUiKey key) {
    PrLayoutNode element = prUiBuilderReplaced(builder, parent, key);
    PrLayoutTree* tree = builder->tree;
    prLayoutTreeFrameSetNaturalSize(tree, element, prLayoutNaturalSizeNone());
    // An element that the frame continues keeps the content that it holds.
    PrLayoutContent held = prLayoutNodeContent(tree, element);
    if (drawing.revision != 0 && held.kind == PrLayoutContentKind_DrawList && held.revision == drawing.revision)
        return element;
    PrLayoutContent content{};
    content.kind = PrLayoutContentKind_DrawList;
    content.list = prDrawListCreate();
    content.revision = drawing.revision;
    drawing.record(drawing.context, content.list);
    prLayoutTreeFrameSetContent(tree, element, &content);
    prDrawListRelease(content.list);
    return element;
}

PrUiRows prUiBuilderVisibleRows(PrUiBuilder* builder, PrLayoutNode scroll, uint32_t count, float rowHeight,
        uint32_t overscan) {
    // The rows that a window guesses its scrollport holds before the container's first layout.
    constexpr float kUnmeasuredRows = 32;

    PR_ASSERT(rowHeight > 0);
    PrVec2 port{};
    if (!prUiScrollport(builder->ui, scroll, PrUiAxisFlag_Y, &port)) {
        port.y = rowHeight * kUnmeasuredRows;
        prUiRequestFrame(builder->ui);
    }
    float total = rowHeight * float(count);
    float most = total > port.y ? total - port.y : 0;
    float offset = prF32Clamp(float(prLayoutScrollVecToPx(prLayoutNodeScroll(builder->tree, scroll)).y), 0, most);
    uint32_t top = uint32_t(offset / rowHeight);
    uint32_t bottom = uint32_t((offset + port.y) / rowHeight) + 1;
    // The rows past either end of the scrollport that the window holds, so that a short scroll shows rows already made.
    uint32_t first = top > overscan ? top - overscan : 0;
    uint32_t end = bottom + overscan < count ? bottom + overscan : count;
    first = first < end ? first : end;
    // The content's padding stands for the rows outside the window, and moves only its box group as the window moves.
    PrLayoutNode content = prUiBuilderDiv(builder, scroll, 0);
    prUiBuilderDisplay(builder, PrLayoutDisplay_Flex);
    prUiBuilderFlexDirection(builder, PrLayoutFlexDirection_Column);
    prUiBuilderFlexShrink(builder, 0);
    prUiBuilderPadding(builder, PrUiSideFlag_Top, prLayoutLengthPx(rowHeight * float(first)));
    prUiBuilderPadding(builder, PrUiSideFlag_Bottom, prLayoutLengthPx(rowHeight * float(count - end)));
    return PrUiRows{.content = content, .first = first, .count = end - first};
}

PrLayoutNode prUiBuilderPopup(PrUiBuilder* builder, PrUiBuilderPopupDesc desc) {
    PrUiPortalDesc portal{
        .kind = PrUiPortalKind_Popup,
        .parent = prUiNodeViewport(builder->ui, desc.from),
        .placement = desc.placement,
        .anchor = desc.anchor,
        .owner = desc.from,
    };
    return portalContent(*builder, desc.key, portal, desc.flags, desc.keepFocus);
}

PrLayoutNode prUiBuilderDialog(PrUiBuilder* builder, PrUiBuilderDialogDesc desc) {
    PrUiPortalDesc portal{
        .kind = PrUiPortalKind_Dialog,
        .parent = prUiNodeViewport(builder->ui, desc.from),
        .dialog = desc.placement,
        .modal = true,
        .cover = scrimRecord(*builder, desc.scrim),
        .owner = desc.from,
    };
    return portalContent(*builder, desc.key, portal, desc.flags, false);
}

PrLayoutNode prUiBuilderTooltip(PrUiBuilder* builder, PrLayoutNode anchor, PrUiKey key,
        const PrAppPopupPlacement* PR_NULLABLE placement) {
    PrAppPopupPlacement below{
        .side = PrAppPopupSide_Below,
        .align = PrAppPopupAlign_Center,
        .adjust = PrAppPopupAdjustFlag_Flip | PrAppPopupAdjustFlag_Slide,
        .gap = 6,
    };
    closeElement(*builder);
    PrUiPortalDesc desc{
        .kind = PrUiPortalKind_Popup,
        .parent = prUiNodeViewport(builder->ui, anchor),
        .placement = placement != nullptr ? *placement : below,
        .anchor = anchor,
        .owner = anchor,
    };
    PrLayoutNode portal = prUiPortal(builder->ui, key, &desc, PrUiFlag_Transparent | PrUiFlag_SubtreeTransparent);
    return openElement(*builder, portal, 0, UiKind_Div, false);
}

void prUiBuilderOpen(PrUiBuilder* builder, PrLayoutNode node) {
    if (builder->open != node)
        reopen(*builder, node);
}

PrLayoutNode prUiBuilderOpenElement(const PrUiBuilder* builder) {
    return builder->open;
}

PrTextDirection prUiBuilderNodeDirection(PrUiBuilder* builder, PrLayoutNode node) {
    if (node == builder->open)
        closeElement(*builder);
    PrLayoutStyle record = prLayoutStyleRecord(builder->tree, prLayoutTreeFrameStyle(builder->tree, node));
    PrLayoutGroupIndex font = record.groups[PrLayoutGroup_Font];
    return prLayoutFontStyleRecord(builder->tree, font != 0 ? font : builder->defaultFont).direction;
}

void prUiBuilderText(PrUiBuilder* builder, PrLayoutNode node, PrStringView text) {
    prLayoutTreeFrameText(builder->tree, node, 0, text);
}

void prUiBuilderOp(PrUiBuilder* builder, PrUiOp op) {
    prUiBuilderOps(builder, &op, 1);
}

void prUiBuilderOps(PrUiBuilder* builder, const PrUiOp* ops, uint32_t count) {
    PR_ASSERT(builder->open != kPrLayoutNodeNone);
    takeOps(*builder);
    giveRoom(*builder, count);
    prMemCopy(builder->next, ops, count * sizeof(PrUiOp));
    builder->next += count;
}

void prUiBuilderStyle(PrUiBuilder* builder, PrLayoutNode node, PrUiOp op) {
    if (builder->open != node)
        reopen(*builder, node);
    prUiBuilderOps(builder, &op, 1);
}

PrUiOp prUiBuilderFontFamilyOp(PrUiBuilder* builder, PrFontFamily family) {
    uint16_t index = builder->fonts != nullptr ? familyIndex(*builder->fonts, family) : 0;
    return prUiOpFromValue(PrUiOpCode_FontFamily, index, 0);
}

PrUiOp prUiOpTransitionEase(PrLayoutEasing easing) {
    switch (easing.kind) {
        case PrLayoutEasingKind_CubicBezier:
            return prUiOpFromWords(PrUiOpCode_TransitionEase, packEase(easing.x1, easing.y1),
                packEase(easing.x2, easing.y2), easing.kind);
        case PrLayoutEasingKind_Steps:
            return prUiOpFromWords(PrUiOpCode_TransitionEase, easing.steps, easing.position, easing.kind);
        default: return prUiOpFromWords(PrUiOpCode_TransitionEase, 0, 0, PrLayoutEasingKind_Linear);
    }
}

void prUiBuilderAnimate(PrUiBuilder* builder, PrLayoutTrack track) {
    PR_ASSERT(builder->open != kPrLayoutNodeNone);
    prUiBuilderStyle(builder, builder->open, prUiOpWillChange(true));
    prUiAnimate(builder->ui, builder->open, track);
}

void prUiBuilderAnimateSpin(PrUiBuilder* builder, float frameRate) {
    const PrLayoutKeyframe frames[] = {
        {.transform = rotation(0), .easing = prLayoutEasingLinear()},
        {.offset = 1, .transform = rotation(2 * kPrF32Pi)},
    };
    repeat(builder, PrLayoutEffect_Transform, frames, countOf(frames), 1000, frameRate);
}

void prUiBuilderAnimatePing(PrUiBuilder* builder, float frameRate) {
    // It reaches twice the size and no opacity three quarters of the way through, and holds them.
    const PrLayoutKeyframe frames[] = {
        {.opacity = 1, .transform = scaling(1), .easing = bezier(0, 0, 0.2, 1)},
        {.offset = 0.75, .transform = scaling(2)},
        {.offset = 1, .transform = scaling(2)},
    };
    repeat(builder, PrLayoutEffect_Transform, frames, countOf(frames), 1000, frameRate);
    repeat(builder, PrLayoutEffect_Opacity, frames, countOf(frames), 1000, frameRate);
}

void prUiBuilderAnimatePulse(PrUiBuilder* builder, float frameRate) {
    const PrLayoutKeyframe frames[] = {
        {.opacity = 1, .easing = bezier(0.4, 0, 0.6, 1)},
        {.offset = 0.5, .opacity = 0.5f, .easing = bezier(0.4, 0, 0.6, 1)},
        {.offset = 1, .opacity = 1},
    };
    repeat(builder, PrLayoutEffect_Opacity, frames, countOf(frames), 2000, frameRate);
}

void prUiBuilderAnimateBounce(PrUiBuilder* builder, float frameRate) {
    // It falls from a quarter of its height above, faster as it falls, and rises back, slower as it rises.
    const PrLayoutKeyframe frames[] = {
        {.transform = lowering(-0.25f), .easing = bezier(0.8, 0, 1, 1)},
        {.offset = 0.5, .transform = lowering(0), .easing = bezier(0, 0, 0.2, 1)},
        {.offset = 1, .transform = lowering(-0.25f)},
    };
    repeat(builder, PrLayoutEffect_Transform, frames, countOf(frames), 1000, frameRate);
}

PrUiAnimation prUiAnimationDefault(PrClockTime start) {
    return PrUiAnimation{
        .start = start,
        .duration = 300,
        .iterations = 1,
        .easing = PrLayoutEasing{.x1 = 0.4, .y1 = 0, .x2 = 0.2, .y2 = 1, .kind = PrLayoutEasingKind_CubicBezier},
    };
}

PrUiAway prUiAwayNone(void) {
    return PrUiAway{.opacity = 1, .scale = 1, .translateX = prLayoutLengthPx(0), .translateY = prLayoutLengthPx(0)};
}

void prUiBuilderAnimateIn(PrUiBuilder* builder, PrUiAnimation animation, PrUiAway from) {
    PR_ASSERT(builder->open != kPrLayoutNodeNone);
    animateAway(builder, animation, from, true);
}

void prUiBuilderAnimateOut(PrUiBuilder* builder, PrUiAnimation animation, PrUiAway to) {
    PR_ASSERT(builder->open != kPrLayoutNodeNone);
    animateAway(builder, animation, to, false);
}

PrUiBuilderEditDesc prUiBuilderEditDescDefault(PrStringView value) {
    return PrUiBuilderEditDesc{.value = value, .kind = PrAppTextInputKind_Text};
}

bool prUiBuilderEdit(PrUiBuilder* builder, PrLayoutNode node, PrUiBuilderEditDesc desc, PrStringView* changed) {
    PrUi* ui = builder->ui;
    prUiAddFlags(ui, node, PrUiFlag_Focusable | PrUiFlag_Pressable);
    // The text keeps its spaces, as the text of an input does. The space that the edit shows after empty text then
    // holds the line of the caret, and an edit of one line does not wrap.
    prUiBuilderStyle(builder, node, prUiOpWhiteSpaceCollapse(PrLayoutWhiteSpaceCollapse_Preserve));
    // The text that the edit shows is the edit's own to select, and none of the selection of the elements' text.
    prUiBuilderStyle(builder, node, prUiOpUserSelect(PrUiUserSelect_None));
    if ((desc.flags & PrUiTextEditFlag_Multiline) == 0)
        prUiBuilderStyle(builder, node, prUiOpTextWrapMode(PrLayoutTextWrapMode_Nowrap));
    if (!prUiIsDisabled(ui, node))
        prUiSetCursor(ui, node, PrAppCursor_Text);
    // The colors of the caret and the selection are the element's style's, which the style above opened.
    PrColor16 selection = prColor16FromColor(PrColor{0.28f, 0.58f, 1, 0.45f});
    PrColor16 caret = prColor16FromColor(PrColor{1, 1, 1, 1});
    for (const PrUiOp* at = builder->now.ops.data + builder->openFirst; at != builder->next; ++at) {
        const PrUiOp& op = *at;
        if (op.where != PrUiWhere_Always)
            continue;
        if (op.code == PrUiOpCode_SelectionColor)
            selection = colorOf(op);
        else if (op.code == PrUiOpCode_CaretColor)
            caret = colorOf(op);
    }
    // A line that is longer than the element scrolls within its padding as the caret moves. The caret at the line's end
    // has room of its own there.
    PrLayoutNode parent = node;
    if ((desc.flags & PrUiTextEditFlag_Multiline) == 0) {
        parent = prUiBuilderDiv(builder, node, 0);
        prUiBuilderFlexGrow(builder, 1);
        prUiBuilderMinWidth(builder, prLayoutLengthPx(0));
        prUiBuilderPadding(builder, PrUiSideFlag_End, prLayoutLengthPx(1));
        prUiBuilderOp(builder, prUiOpOverflowX(PrLayoutOverflow_Hidden));
        prUiBuilderOp(builder, prUiOpOverflowY(PrLayoutOverflow_Hidden));
    }
    PrUiTextEditDesc edit{
        .control = node,
        .parent = parent,
        .value = desc.value,
        .flags = desc.flags,
        .inputKind = desc.kind,
        .selection = selection,
        .caret = caret,
    };
    prUiTextEdit(ui, &edit);
    return prUiTextEditChanged(ui, node, changed);
}

PrClockTime prUiBuilderTime(PrUiBuilder* builder) {
    return prUiCurrentRound(builder->ui)->time;
}

float prUiBuilderProgress(PrUiBuilder* builder, PrLayoutNode node, PrUiAnimation animation) {
    PrLayoutEffectTiming timing = prLayoutEffectTimingDefault();
    timing.delay = animation.delay;
    timing.duration = animation.duration;
    timing.iterations = animation.iterations;
    timing.direction = animation.alternate ? PrLayoutPlaybackDirection_Alternate : PrLayoutPlaybackDirection_Normal;
    timing.fill = PrLayoutFill_Both;
    timing.easing = animation.easing;
    PrClockTime now = prUiCurrentRound(builder->ui)->time;
    PrLayoutComputedTiming computed = prLayoutEffectTimingCompute(&timing, now - animation.start, 1, false);
    if (computed.phase != PrLayoutEffectPhase_After) {
        PrClockTime begins = animation.start + animation.delay;
        if (now < begins)
            prUiRequestMotionAt(builder->ui, node, begins);
        else
            prUiRequestMotion(builder->ui, node);
    }
    // An unresolved progress has no effect.
    return computed.progress == computed.progress ? float(computed.progress) : 0;
}

PR_ASSUME_NONNULL_END
