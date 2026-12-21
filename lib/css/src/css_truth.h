// Three-valued logic
//
// css-values-5 - https://drafts.csswg.org/css-values-5/
// mediaqueries-5 - https://drafts.csswg.org/mediaqueries-5/
//
// Conditions evaluate in Kleene's three-valued logic (css-values-5/#boolean-logic): a test that the engine cannot
// answer, such as <general-enclosed>, is unknown, and an unknown condition is false where a result is used
// (mediaqueries-5/#evaluating).

#pragma once

#include "css/src/css_value.h"

#include <stdint.h>

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A truth, ordered so that `and` is the least of its operands, `or` the greatest, and `not` the mirror.
enum {
    CssTruth_False,
    CssTruth_Unknown,
    CssTruth_True,
};
typedef uint8_t CssTruth;

// The truth of `value`, and the negation, conjunction and disjunction of truths.
inline CssTruth cssTruthOf(bool value) {
    return value ? CssTruth_True : CssTruth_False;
}
inline CssTruth cssTruthNot(CssTruth truth) {
    return CssTruth(CssTruth_True - truth);
}
inline CssTruth cssTruthAnd(CssTruth a, CssTruth b) {
    return a < b ? a : b;
}
inline CssTruth cssTruthOr(CssTruth a, CssTruth b) {
    return a > b ? a : b;
}

// Returns the truth of the node at `index` of `run`, whose children are `not` and an operand, or operands joined by
// `and` or by `or`, as <boolean-expr> (css-values-5/#typedef-boolean-expr) and the conditions written like it are.
// `operand` returns the truth of the child at the index that it is given.
template <typename Operand>
CssTruth cssTruthCombine(CssValueRun run, uint32_t index, Operand operand) {
    uint32_t end = index + run.values[index].next;
    bool negate = false;
    bool any = false;
    CssTruth least = CssTruth_True;
    CssTruth greatest = CssTruth_False;
    for (uint32_t at = index + 1; at < end; at += run.values[at].next) {
        const CssValueNode* value = &run.values[at];
        if (value->kind == PrCssValueKind_Keyword) {
            PrCssKeyword keyword = cssValueKeyword(value);
            negate = negate || keyword == PrCssKeyword_Not;
            any = any || keyword == PrCssKeyword_Or;
            continue;
        }
        CssTruth truth = operand(at);
        least = cssTruthAnd(least, truth);
        greatest = cssTruthOr(greatest, truth);
    }
    CssTruth truth = any ? greatest : least;
    return negate ? cssTruthNot(truth) : truth;
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
