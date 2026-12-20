// Animation values: easing, the lists of the animation properties, and interpolating computed values.
//
// css-easing-2 - https://drafts.csswg.org/css-easing-2/
// css-values-4 - https://drafts.csswg.org/css-values-4/
// web-animations-1 - https://drafts.csswg.org/web-animations-1/

#pragma once

#include "pr/color.h"
#include "pr/css_animations.h"
#include "pr/layout_animation.h"

#include "css/src/css_style.h"
#include "css/src/css_value.h"
#include "css/src/css_value_def.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The items of a comma-separated list value, given as the index in the run of the first value of each item.
struct CssListItems {
    uint32_t starts[16];
    uint32_t count;                 // at most countOf(starts); items past that limit are left out
};

// Returns the items of `run`, a comma-separated list.
CssListItems cssListItems(CssValueRun run);

// Returns item `index` of a list. The list repeats as many times as it takes to reach `index`
// (css-animations-1/#animation-name).
CssValueRun cssListItem(CssValueRun run, const CssListItems& items, uint32_t index);

// Returns a <time> in milliseconds, or `fallback` if the value is not a <time>.
double cssTimeMilliseconds(CssValueRun run, double fallback);

// Returns the easing function of an <easing-function> value (css-easing-2/#easing-functions). Returns linear for a
// function that the engine does not run, such as linear() with stops.
PrLayoutEasing cssEasing(CssValueRun easing);

// The pair of keyframes that an effect's value at an iteration progress interpolates between
// (web-animations-1/#the-effect-value-of-a-keyframe-animation-effect), by their positions in keyframes in order of
// offset, the first at offset 0 and the last at offset 1, and the progress from one to the other, before easing. A
// progress outside [0, 1] interpolates from the first or the last pair of keyframes at those offsets, and inside from
// the last keyframe at or before it. `last` says that the value is the last keyframe's, of several at offset 1, at a
// progress of 1. A single keyframe at offset 1 is interpolated to, which keeps the form that interpolation gives, such
// as a repeatable list repeated to both lists' lengths.
struct CssKeyframePair {
    uint32_t from;
    uint32_t to;
    double local;
    bool last;
};

// Returns the pair of the keyframes at `offsets` that the value at `progress` interpolates between. There are at least
// two keyframes.
CssKeyframePair cssKeyframePair(const double* offsets, uint32_t count, double progress);

// Returns `local`, a progress between two keyframes, eased by `easing`, the easing of the first keyframe, or by
// `fallback`, the effect's, if it is empty, or linearly if both are.
double cssKeyframeEase(CssValueRun easing, CssValueRun fallback, double local);

// Returns the transform functions of an element's computed translate, rotate, scale and transform, in the order in
// which css-transforms-2/#ctm composes them (css-transforms-2/#transform-functions). The functions are in the engine's
// terms: lengths in px, a percentage as a fraction of the reference box, and angles in radians. Each value may be
// `none`, or empty for none.
PrLayoutTransformList cssTransformFunctions(CssValueRun translate, CssValueRun rotate, CssValueRun scale,
    CssValueRun transform);

// What an element's computed values interpolate and combine in: its colors, its font size in px, which a keyword that
// animates as a length resolves against, and whether its sizing keywords combine with lengths, as its interpolate-size
// allows (css-values-5/#interpolate-size).
struct CssInterpolationContext {
    CssColorContext colors;
    double fontSize;
    bool sizeKeywords;
};

// Returns the context that the values of a computed style interpolate in, with its colors in `environment`.
CssInterpolationContext cssStyleInterpolationContext(const CssComputedStyle* style,
    const CssColorEnvironment& environment);

// Returns true if the computed values `from` and `to` of `property` differ and interpolate other than discretely. A
// transition between them requires both (css-transitions-1/#starting).
bool cssInterpolable(PrCssProperty property, CssValueRun from, CssValueRun to, const CssInterpolationContext& context);

// Appends the computed value of `property` at `progress` between the computed values `from` and `to`
// (css-values-4/#interpolation).
//
// - Values of the same shape interpolate their numbers. A <length-percentage> that is a length on one side and a
//   percentage or a calculation on the other interpolates as a calculation.
// - Colors interpolate premultiplied: in sRGB if both are legacy colors, and in Oklab otherwise.
// - A transform list interpolates with `none`, which stands for the identity of the other list's functions.
// - Ratios interpolate by their logarithms, unless either ratio is degenerate.
// - Filter lists interpolate function by function if their functions pair by name. The shorter list is padded with
//   the initial values of the other list's functions, and none stands for the empty list.
// - Basic shapes interpolate argument by argument if their kinds and reference boxes agree. An inset() interpolates
//   with every inset and radius written out. A circle or ellipse sized by an extent keyword interpolates discretely.
// - A property of one to four sides, and a clip's rect(), interpolate side by side, and a pair of values, as a corner's
//   radii or text-decoration-inset's ends, value by value, with a missing second value the first.
// - text-decoration-inset's auto interpolates with a length as the length that it stands for in the context's font
//   (cssTextDecorationInsetAuto), and with auto stays auto (w3c/csswg-drafts#13036).
// - A value of a property that takes calc-size() interpolates as a calc-size() (cssCalcSizeOf) if either value is a
//   calc-size(), or one is a sizing keyword and the other a <length-percentage> and the context's sizeKeywords allows
//   it (css-values-5/#interpolate-calc-size). It interpolates so only if their bases agree, and otherwise discretely.
//
// Any other pair interpolates discretely, as does every pair of a property whose animation type is discrete
// (kCssPropertyDiscrete): the result is `from` below a progress of one half, and `to` from one half on
// (web-animations-1/#discrete). Colors resolve in the context's, the element's.
void cssInterpolate(CssValuePool* out, PrCssProperty property, CssValueRun from, CssValueRun to, double progress,
    const CssInterpolationContext& context);

// Returns the operation that an item of a computed animation-composition names
// (css-animations-2/#animation-composition).
PrCssComposite cssCompositeFromValue(CssValueRun item);

// Appends the computed value of `property` that `value` gives over `underlying` by `composite`
// (css-values-4/#combining-values). Addition sums numbers, lengths and percentages, adds colors premultiplied in the
// space that they interpolate in, appends a transform list to the underlying list, and composes individual transforms:
// translations add, scales multiply, and rotations compose. A filter list's addition appends it to the underlying list
// (filter-effects-1/#addition). Accumulation differs for scales, transform lists and filter lists. The factors of
// scales add less one. The functions of transform lists accumulate argument by argument if the lists have the same
// shape. The functions of filter lists that pair by name sum argument by argument, one-based for a function that does
// nothing at an amount of one (filter-effects-1/#accumulation). Any other pair, and every pair of a discrete property,
// gives `value`, as replace does. text-decoration-inset's auto combines with a length as it interpolates with one, and
// the value of a property that takes calc-size() combines as a calc-size() as it interpolates as one. Colors resolve in
// the context's.
void cssComposite(CssValuePool* out, PrCssProperty property, CssValueRun underlying, CssValueRun value,
    PrCssComposite composite, const CssInterpolationContext& context);

// Appends the value that accumulates `final`, the value of an effect's last keyframe, onto `value`, a keyframe's value
// of `property`, `iteration` times, as an effect whose iteration composite operation is accumulate does in its current
// iteration (web-animations-2/#the-effect-value-of-a-keyframe-animation-effect). The repeated accumulation of `final`
// doubles, which takes a number of steps that grows with the logarithm of `iteration`.
void cssAccumulateIterations(CssValuePool* out, PrCssProperty property, CssValueRun value, CssValueRun final,
    uint64_t iteration, const CssInterpolationContext& context);

// The values of a data type, which a registered custom property's syntax names
// (css-properties-values-api-1/#animation-behavior-of-custom-properties). Lengths, numbers, integers, percentages,
// <length-percentage>s, angles, times, resolutions and colors interpolate and combine as the values of a property do,
// with no range but an integer's rounding. A transform function or list interpolates and combines as transform's value
// does, but that a transform function adds as it accumulates, to stay one function. The values of any other type do not
// interpolate.

// Returns true if the values of the data type `type` interpolate.
bool cssTypeInterpolates(CssValueDef type);

// Appends the computed value of data type `type` at `progress` between the computed values `from` and `to`. Returns
// false, and appends nothing, if they do not interpolate: the type does not, or the values' shapes differ.
bool cssInterpolateTyped(CssValuePool* out, CssValueDef type, CssValueRun from, CssValueRun to, double progress,
    const CssInterpolationContext& context);

// Appends the computed value of data type `type` that `value` gives over `underlying` by `composite`. Returns false,
// and appends nothing, if the type does not interpolate. A pair whose shapes differ gives `value`, as replace does.
bool cssCompositeTyped(CssValuePool* out, CssValueDef type, CssValueRun underlying, CssValueRun value,
    PrCssComposite composite, const CssInterpolationContext& context);

// Appends the value that accumulates `final` onto `value`, computed values of data type `type`, `iteration` times
// (cssAccumulateIterations). Returns false, and appends nothing, if the type does not interpolate.
bool cssAccumulateTyped(CssValuePool* out, CssValueDef type, CssValueRun value, CssValueRun final, uint64_t iteration,
    const CssInterpolationContext& context);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
