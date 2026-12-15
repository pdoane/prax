// Front matter (PrMarkdownExtensionFlag_FrontMatter): a leading block of YAML between fences, found at the start of a
// source, and the few keys of it that a document reads.

#pragma once

#include "pr/base.h"
#include "pr/raw_array.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// What the start of a source holds, as front matter.
enum {
    MarkdownFrontMatter_None,       // no front matter
    MarkdownFrontMatter_Found,
    MarkdownFrontMatter_Pending,    // a source that is open may yet start with front matter
};
typedef uint8_t MarkdownFrontMatter;

// Finds the front matter at the start of `source`: a line of three hyphens, and the lines up to one of three hyphens or
// three periods. If it is found, writes to `*outContent` the lines between its fences, and to `*outEnd` the offset
// after its closing fence. `ended` is true if the source has ended.
MarkdownFrontMatter markdownFindFrontMatter(PrStringView source, bool ended, PrStringView* outContent, size_t* outEnd);

// Appends to `out` the value of the top-level `key` of the YAML `content`, and returns true if the YAML gives it one.
// The value is a scalar that starts on the key's line: plain, which may continue on more indented lines, or in single
// or double quotes on that line. A key that YAML leaves empty or null, or whose value is a block scalar, a collection,
// an alias, or an anchored or tagged node, gives no value. A key that the YAML repeats gives its first value.
bool markdownFrontMatterValue(PrStringView content, PrStringView key, RawArray<char>* out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
