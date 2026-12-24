// CSS styles: the user agent's sheet that CSS itself gives, for elements of every namespace.
//
// css-lists-3 - https://drafts.csswg.org/css-lists-3/

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The rules that the CSS specs give the user agent's sheet, which a host combines with the sheets of the languages that
// its documents hold (PrCssUserAgentSheet): the markers' styles (css-lists-3/#marker-properties). The sheet declares no
// default namespace, so its selectors match elements of any namespace.
constexpr char kCssUserAgentStyle[] =
    "::marker, ::before::marker, ::after::marker { unicode-bidi: isolate; font-variant-numeric: tabular-nums;"
    " white-space: pre; text-transform: none; }\n";

} // namespace pr_impl

PR_ASSUME_NONNULL_END
