// Cross-fades: the arguments of a computed cross-fade() and their percentages.
//
// css-images-4 - https://drafts.csswg.org/css-images-4/#cross-fade-function

#pragma once

#include "pr/raw_array.h"

#include "css/src/css_value.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// An argument of a computed cross-fade(): its image or color, and its percentage, from 0 to 100, or a negative number
// if it has none.
struct CssCrossFadeArgument {
    CssValueRun image;
    double percentage;
};

// Appends the arguments of `run` to `out` if it is a computed cross-fade() and nothing else, with their percentages as
// they are given. A calculated percentage outside [0%, 100%] is clamped to it. Returns false, appending nothing,
// otherwise.
bool cssCrossFadeArguments(CssValueRun run, RawArray<CssCrossFadeArgument>& out);

// Gives each argument whose percentage is omitted an equal share of what the others leave of 100%, or 0% if they leave
// nothing, as computed-value time does.
void cssCrossFadeResolveOmitted(RawArray<CssCrossFadeArgument>& arguments);

// Gives the arguments the percentages that painting and sizing read: omitted percentages resolved
// (cssCrossFadeResolveOmitted), and percentages that sum to more than 100% scaled to sum to 100%. Those that sum to
// less leave the rest to transparent black.
void cssCrossFadeNormalize(RawArray<CssCrossFadeArgument>& arguments);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
