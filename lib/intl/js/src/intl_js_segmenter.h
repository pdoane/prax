// The Intl binding's segmentation of text (intl_js_segmenter.cpp).

#pragma once

#include "intl/js/src/intl_js_shared.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Defines Intl.Segmenter on `intl`, and the classes of its segments and their iterators.
void intlBindSegmenters(PrJsRealm* realm, IntlRealm* data, PrJsObject* intl);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
