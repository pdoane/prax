// The rules of MIME type sniffing (mimesniff) that format identification shares.

#pragma once

#include "pr/byte_view.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns true if `header` matches one of the HTML patterns of the rules for identifying an unknown MIME type
// (mimesniff/#rules-for-identifying-an-unknown-mime-type): a tag such as `<html` or `<!--`, after any whitespace bytes,
// that a tag-terminating byte follows.
bool mimeSniffMatchesHtml(PrByteView header);

// Returns true if the rules for distinguishing whether a resource is text or binary find text
// (mimesniff/#rules-for-text-or-binary): `header` begins with a byte order mark or holds no binary data byte.
bool mimeSniffIsText(PrByteView header);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
