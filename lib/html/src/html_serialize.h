// Serializing HTML fragments
//
// html - https://html.spec.whatwg.org/multipage/parsing.html#serialising-html-fragments

#pragma once

#include "pr/dom.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Appends the serialization of `node` itself to `text`. For an element, this is the serialization that
// html/#dom-element-outerhtml gives. Returns PrStatus_Limit for a serialization that would grow past what a buffer
// holds, which leaves `text` partly written.
PrStatus htmlSerializeNode(PrTextBuffer* text, const PrDomNode* node);

// Appends the serialization of the children of `node` to `text` (html/#html-fragment-serialisation-algorithm). For a
// template, those are the children of its contents. Returns PrStatus_Limit as htmlSerializeNode does.
PrStatus htmlSerializeChildren(PrTextBuffer* text, const PrDomNode* node);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
