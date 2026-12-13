// Keyframes: the values that a keyframe effect moves through, whether a @keyframes rule gives them or a script does.
//
// css-animations-1 - https://drafts.csswg.org/css-animations-1/
// css-animations-2 - https://drafts.csswg.org/css-animations-2/
// scroll-animations-1 - https://drafts.csswg.org/scroll-animations-1/
// web-animations-1 - https://drafts.csswg.org/web-animations-1/
// web-animations-2 - https://drafts.csswg.org/web-animations-2/
//
// A set of keyframes is the one form that every keyframe effect computes its values from, as a presentation styles the
// effect's target (cssAnimateRestyled). A @keyframes rule compiles into one as its rule set is built. A script's
// keyframes build one from their parsed declarations (web-animations-1/#processing-a-keyframes-argument). Each keyframe
// holds its declarations as blocks of longhands, and the offset, easing and composite operation that apply to them.
//
// A keyframe's offset is a fraction of the effect's iteration, or a point on a named timeline range, a timeline offset
// (scroll-animations-1/#named-range-keyframes), whose fraction of the iteration the effect's animation resolves as its
// timeline and attachment range give it.

#pragma once

#include "pr/css_animations.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/string_view.h"

#include "css/src/css_animation.h"
#include "css/src/css_rule.h"
#include "css/src/css_value.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns the operation that a keyframe's composite gives, with `effect` standing in for Auto.
PrCssComposite cssKeyframeComposite(PrCssComposite composite, PrCssComposite effect);

// A property of a script's keyframe as the script gave it, which getKeyframes reports.
struct CssKeyframeGiven {
    PrRawString name;
    PrRawString value;
};

// A keyframe (web-animations-1/#keyframe). A keyframe of a @keyframes rule refers to the declarations of its keyframe
// rules, which it holds references to: the keyframe rules with the same selector, easing and composite operation are
// one keyframe, whose blocks cascade in the order of the rules (css-animations-2/#keyframes). A script's keyframe owns
// its declarations, and keeps its properties as given.
struct CssKeyframeRecord {
    // As given, in [0, 1], or NaN for a script keyframe that gives none and for a timeline offset.
    double offset;
    double computedOffset;              // the offset, or the offset that spacing gives a keyframe without one, or NaN
    PrCssKeyword range;                 // a timeline offset's <timeline-range-name>, or PrCssKeyword_Normal for none
    double rangeOffset;                 // a timeline offset's percentage of its range, which may be outside [0, 100]
    const CssDeclarationBlock* style;   // longhands, and the animation properties that a keyframe rule may declare
    CssValueList easing;                // the keyframe's easing, which applies from it to the next, or empty for linear
    PrCssComposite composite;
    const CssRuleData* PR_NULLABLE rule; // the keyframe rule that holds `style`, or null if `owned` does
    RawArray<const CssRuleData*> later;  // the keyframe rules whose blocks cascade over `style`, in order
    CssDeclarationBlock owned;
    RawArray<CssKeyframeGiven> given;
};

// A keyframe effect's keyframes, in the order given, which getKeyframes reports
// (web-animations-1/#dom-keyframeeffect-getkeyframes). The effect sorts them by computed offset as it computes their
// values, keeping that order among equal offsets.
struct CssKeyframes {
    uint32_t references;
    RawArray<CssKeyframeRecord> frames;

    // The URL of the style sheet whose @keyframes rule gave the keyframes, which their relative URLs resolve against
    // (css-values-4/#relative-urls), or null for a sheet given as text and for a script's keyframes, whose URLs resolve
    // against the document's base URL.
    PrRawString base;

    // The root of the shadow tree whose sheet's @keyframes rule gave the keyframes, from which their tree-counting
    // functions count, or null for the document's tree and for a script's keyframes.
    const PrDomNode* PR_NULLABLE tree;
};

// Compiles a @keyframes rule of the style sheet at `base` into keyframes, with one reference that the caller holds.
// `base` is the null view for a sheet given as text. A keyframe rule with several selectors gives a keyframe for each,
// at its offset or timeline offset. A keyframe's easing and composite operation are the animation-timing-function and
// animation-composition that it declares (css-animations-1/#keyframes, css-animations-2/#animation-composition). The
// rules with the same selector, easing and composite operation give one keyframe, in the place of the last of them. A
// selector outside [0%, 100%] gives no keyframe. `tree` is the root of the shadow tree whose sheet holds the rule, or
// null for the document's tree.
CssKeyframes* cssKeyframesCompile(const CssRuleData* rule, PrStringView base, const PrDomNode* PR_NULLABLE tree);

// What a script gives for one keyframe (web-animations-1/#processing-a-keyframes-argument): its offset, or NaN for
// none, or its timeline offset, its easing and composite operation, and its properties, each by its CSS name with its
// value as written.
struct CssKeyframeInput {
    double offset;
    double computedOffset;              // NaN to space the keyframe between those around it
    PrCssKeyword range;                 // a timeline offset's range, or PrCssKeyword_Normal for none
    double rangeOffset;                 // a percentage
    PrStringView easing;                // the text of an <easing-function>, or the null view for linear
    PrCssComposite composite;
    const PrCssKeyframeProperty* PR_NULLABLE properties;
    uint32_t propertyCount;
};

// Why script keyframes are refused (web-animations-1/#processing-a-keyframes-argument).
enum {
    CssKeyframesError_None,
    CssKeyframesError_Offset,           // an offset is outside [0, 1], or the offsets decrease
    CssKeyframesError_Easing,           // an easing is not an <easing-function>
};
typedef uint8_t CssKeyframesError;

// Makes keyframes from a script's, with one reference that the caller holds, and spaces the keyframes without offsets
// between those with them (web-animations-1/#compute-missing-keyframe-offsets), as if the keyframes with timeline
// offsets were not there. Writes null, and returns why, if the keyframes are refused.
CssKeyframesError cssKeyframesFromInput(const CssKeyframeInput* inputs, uint32_t count,
    CssKeyframes* PR_NULLABLE* PR_NONNULL out);

// Adds or releases a reference. The last release frees the keyframes and releases the rules they refer to.
void cssKeyframesRetain(CssKeyframes* keyframes);
void cssKeyframesRelease(CssKeyframes* PR_NULLABLE keyframes);

// Returns the number of the keyframe's blocks, and its block at `index`, of which a later one wins over an earlier.
uint32_t cssKeyframeBlockCount(const CssKeyframeRecord& frame);
const CssDeclarationBlock* cssKeyframeBlock(const CssKeyframeRecord& frame, uint32_t index);

// Returns true if a block of the keyframe after the one at `index` sets `property`, which wins over the block's: by a
// declaration of the property, or for a longhand of a shorthand that sets it, or for a custom property, of its `name`.
// Important declarations, which a keyframe ignores, set nothing.
bool cssKeyframeOverridden(const CssKeyframeRecord& frame, uint32_t index, PrCssProperty property, PrStringView name);

// Returns true if any keyframe declares `property`.
bool cssKeyframesDeclare(const CssKeyframes* keyframes, PrCssProperty property);

// Returns true if any keyframe has a timeline offset.
bool cssKeyframesHaveRanges(const CssKeyframes* keyframes);

// Returns true if `keyword` is a <timeline-range-name> (scroll-animations-1/#named-ranges).
bool cssIsTimelineRangeName(PrCssKeyword keyword);

// Reads `text` as a timeline offset, a <timeline-range-name> and a <percentage>, into its range and its percentage of
// the range. Returns false if it is not one.
bool cssParseTimelineOffset(PrStringView text, PrCssKeyword* range, double* percent);

// Parses `text` as one <easing-function> into `out`. Returns false, leaving `out` unchanged, if it is not one.
bool cssParseEasing(PrStringView text, CssValueList* out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
