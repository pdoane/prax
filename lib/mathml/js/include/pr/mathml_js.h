// MathML's elements in lib/js: MathMLElement and MathMLAnchorElement, whose wrappers the DOM's binding makes in classes
// derived from Element's.
//
// mathml-core - https://w3c.github.io/mathml-core/

#pragma once

#include "pr/dom_js.h"
#include "pr/js.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Defines the interfaces in the realm of `dom`, and makes the DOM's binding wrap MathML elements in their classes. The
// members that MathML elements share with HTML's and SVG's (HTMLOrSVGElement, GlobalEventHandlers) are the binding of
// HTML's to add.
void prMathMlJsDefine(PrDomJs* dom);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
