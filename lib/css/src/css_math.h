// Math Functions
//
// css-values-4 - https://drafts.csswg.org/css-values-4/
// css-values-5 - https://drafts.csswg.org/css-values-5/
// css-typed-om-1 - https://drafts.css-houdini.org/css-typed-om-1/
//
// A math function in place of a numeric value is stored as its calculation tree (css-values-4/#calc-internal): a
// PrCssValueKind_Math value over the tree's root, in preorder like every value. The matcher matches a math function by
// the grammar that webref gives it. The functions here turn that match into a tree, check its type against the place
// where it stands, and simplify it as a specified value.

#pragma once

#include "pr/css.h"
#include "pr/raw_array.h"
#include "pr/string_view.h"

#include "css/src/css_unit.h"
#include "css/src/css_value.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The place where a math function appears (css-values-4/#calc-type-checking).
struct CssMathSlot {
    // The type that the function's value resolves to. CssUnitCategory_Number also stands for an <integer> (`integer`),
    // and CssUnitCategory_Percent for a <percentage>. CssUnitCategory_Unknown accepts any type, and a percentage is
    // then its own type (css-typed-om-1/#dom-cssnumericvalue-parse).
    CssUnitCategory category;

    // What a percentage in the function resolves against: a dimension's category, CssUnitCategory_Percent if it stays a
    // percentage, or CssUnitCategory_Unknown if no percentage may appear.
    CssUnitCategory percentages;

    // True for an <integer>, whose value rounds to the nearest integer (css-values-4/#integers).
    bool integer;
};

// One node of a calculation tree while it is built and simplified.
struct CssMathNode {
    // A numeric value, a calc-operator node, a math function, or a value kept as written.
    CssValueNode value;

    uint32_t child;     // the first child, or kCssMathNone
    uint32_t sibling;   // the next child of the parent, or kCssMathNone

    // For a value kept as written, its start in CssMathScratch::leaves. kCssMathNone for every other node.
    uint32_t leaf;
};

// The index that refers to no node.
constexpr uint32_t kCssMathNone = ~0u;

// The maximum nesting of parentheses and functions in a calculation. Beyond it, the calculation is invalid
// (css-values-4/#calc-syntax).
constexpr uint32_t kCssMathMaxDepth = 64;

// Scratch memory for building a calculation tree, kept across math functions.
struct CssMathScratch {
    RawArray<CssMathNode> nodes;

    // The values kept as written: functions that are not math functions, and the keywords and commas among the
    // arguments.
    RawArray<CssValueNode> leaves;
};

// Frees the scratch's memory.
void cssMathScratchReset(CssMathScratch* scratch);

// Replaces the values from `first` to the end of the pool with a PrCssValueKind_Math value. The values are a math
// function as its grammar matched it. The new value holds the function's calculation tree
// (css-values-4/#parse-a-calculation), simplified (css-values-4/#calc-simplification). A function that is not a math
// function is a leaf of the tree and is kept whole. Returns false, leaving the pool unmodified, if the function's type
// is failure or does not resolve to what `slot` accepts.
bool cssMathReplace(CssValuePool* pool, uint32_t first, CssMathSlot slot, CssMathScratch* scratch);

// Simplifies the PrCssValueKind_Math value at `first` as cssMathReplace does. The value is the last in the pool, and
// its tree was built by a caller rather than written. Returns false, leaving the pool unmodified, if the tree is not a
// calculation or its type does not resolve to what `slot` accepts.
bool cssMathAdopt(CssValuePool* pool, uint32_t first, CssMathSlot slot, CssMathScratch* scratch);

// Writes to `out` the two values of calc(`value`) for a numeric value, simplified.
void cssMathWrap(CssValueNode value, CssValueNode out[PR_NONNULL 2]);

// Adds the values of calc(`value`) for a numeric value, simplified.
void cssMathAddValue(CssValuePool* pool, CssValueNode value);

// ---------------------------------------------------------------------------------------------------------------------
// Numeric values of any type (css-typed-om-1/#numeric-value)
//
// A numeric value is a number, a percentage, a dimension, a PrCssValueKind_Math value, or a node of a calculation tree.
// Its unit is a PrCssUnit.

// Sets `out` to the unit of a number, a percentage, or a dimension in a unit that the tables name. Returns false for
// any other value.
bool cssNumericUnit(const CssValueNode* value, PrCssUnit* out);

// Returns a number, a percentage or a dimension with the value `number` in `unit`.
CssValueNode cssNumericValue(double number, PrCssUnit unit);

// Returns the name of `unit` in the form that a numeric value's unit uses (css-typed-om-1/#dom-cssunitvalue-unit):
// "number", "percent", or the unit lowercased.
PrStringView cssNumericUnitName(PrCssUnit unit);

// Sets `out` to the unit that `name` names, compared ASCII case-insensitively. Returns false if there is none.
bool cssNumericUnitFromName(PrStringView name, PrCssUnit* out);

// Sets `out` to the type of the numeric value at `index` (css-typed-om-1/#cssnumericvalue-type). A percentage has the
// percentage type. Returns false for a value whose type is failure.
bool cssMathType(CssValueRun run, uint32_t index, PrCssNumericType* out);

// Returns the category that a value of `type` measures, or CssUnitCategory_Unknown if the type is not one that a math
// function resolves to.
CssUnitCategory cssMathCategory(const PrCssNumericType& type);

// Sets `out` to the type of a value in `unit` (css-typed-om-1/#cssnumericvalue-create-a-type). Returns false for a unit
// that measures no base type.
bool cssNumericTypeOfUnit(PrCssUnit unit, PrCssNumericType* out);

// Sets `out` to the type of a sum of `a` and `b` (css-typed-om-1/#cssnumericvalue-add-two-types). Returns false if the
// types cannot be added.
bool cssNumericTypeAdd(const PrCssNumericType& a, const PrCssNumericType& b, PrCssNumericType* out);

// Sets `out` to the type of a product of `a` and `b` (css-typed-om-1/#cssnumericvalue-multiply-two-types). Returns
// false if the types cannot be multiplied.
bool cssNumericTypeMultiply(const PrCssNumericType& a, const PrCssNumericType& b, PrCssNumericType* out);

// Returns the type of the inverse of a value of `type` (css-typed-om-1/#cssnumericvalue-invert-a-type).
PrCssNumericType cssNumericTypeInvert(const PrCssNumericType& type);

// Converts the numeric value at `index` to a number in `unit` (css-typed-om-1/#dom-cssnumericvalue-to). Returns false
// if the value cannot be converted.
bool cssMathTo(CssValueRun run, uint32_t index, PrCssUnit unit, double* out);

// Returns the integer that a calculation that resolves to `number` gives an <integer>: the nearest, with a tie toward
// positive infinity (css-values-4/#integers), clamped to the range of 32 bits that the engine supports
// (css-values-4/#numeric-ranges). NaN gives 0 (css-values-4/#calc-ieee).
double cssIntegerOf(double number);

// Converts the calculation at `index`, of lengths and percentages, to px, each percentage resolving to that percentage
// of `basis` px. Unlike cssMathTo, the percentages may be anywhere in the calculation, such as in min() or random().
// Returns false if the value is not such a calculation, or does not simplify to one length.
bool cssMathToPx(CssValueRun run, uint32_t index, double basis, double* out);

// Adds a PrCssValueKind_Math value over a Sum of numeric values in `units`, or in the value's own units if `count` is
// zero (css-typed-om-1/#dom-cssnumericvalue-tosum). Returns false, adding nothing, if the value at `index` cannot be
// expressed in those units.
bool cssMathToSum(CssValueRun run, uint32_t index, const PrCssUnit* PR_NULLABLE units, uint32_t count, CssValuePool* out);

// ---------------------------------------------------------------------------------------------------------------------
// Tree-counting functions (css-values-5/#tree-counting)

// What the tree-counting functions of a value give for the element whose value is computed: `count` returns its
// sibling-index() or its sibling-count(), by `function`. Where the value cannot see the element's tree, it returns 0.
struct CssTreeCounting {
    uint32_t (*count)(void* PR_NULLABLE state, PrCssKeyword function);
    void* PR_NULLABLE state;
};

// Returns true if `run` holds a tree-counting function.
bool cssHoldsTreeCounting(CssValueRun run);

// Appends `run` to `out` with each tree-counting function replaced by the integer that `counting` gives for it. Each
// container is given the size of its copy, and each calculation that held one is simplified again, in the place where
// it was parsed.
void cssResolveTreeCounting(CssValuePool* out, CssValueRun run, const CssTreeCounting& counting);

// ---------------------------------------------------------------------------------------------------------------------
// calc-size() (css-values-5/#calc-size)
//
// A computed calc-size() is a PrCssValueKind_Function value over its basis, a comma and its calculation. Its basis is a
// <size-keyword>, `any`, a calc-size() or a PrCssValueKind_Math value, and its calculation is a PrCssValueKind_Math
// value. A prepared calc-size() (css-values-5/#simplifying-calc-size) has a basis of a <size-keyword>, `any` or 100%,
// into whose calculation what the basis was is substituted: its calculation is the size that it resolves to, as a
// length of `size`, the size that its basis gives.

// The places in the run of a prepared calc-size() of its basis, which is one value, and of its calculation, after the
// comma that follows the basis.
constexpr uint32_t kCssCalcSizeBasis = 1;
constexpr uint32_t kCssCalcSizeCalculation = 3;

// The most values that a prepared calc-size() may have. Each nesting of calc-size() in a basis can multiply the values
// of its calculation, so the limit guards against an exponential value, as the limit on variable substitution does
// (css-values-5/#substitute-into-a-calc-size-calculation).
constexpr uint32_t kCssCalcSizeValuesMax = 4096;

// Appends `value`, one computed value of a property that takes calc-size(), as a prepared calc-size(): a calc-size() in
// its simplified form (css-values-5/#simplifying-calc-size), a <size-keyword> as calc-size(keyword, size), and a
// <length-percentage> as calc-size(any, value) (css-values-5/#interpolate-calc-size). Returns false, appending nothing,
// if `value` is none of those, or its preparation fails: it would have more than kCssCalcSizeValuesMax values, or its
// calculation would nest deeper than kCssMathMaxDepth.
bool cssCalcSizeOf(CssValuePool* out, CssValueRun value, CssMathScratch* scratch);

// Appends the prepared calc-size() whose calculation is the sum of the calculations of the prepared calc-size()s `a`
// and `b`, each multiplied by its weight in `weights` if given, which interpolates them, or else as they are, which
// adds them. Its basis is the basis that they share, or that of one if the other's is `any`
// (css-values-5/#interpolate-calc-size). Returns false, appending nothing, if their bases differ otherwise.
bool cssCalcSizeCombine(CssValuePool* out, CssValueRun a, CssValueRun b, const double* PR_NULLABLE weights,
    CssMathScratch* scratch);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
