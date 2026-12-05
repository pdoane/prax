// SVG in lib/js: the element interfaces, whose wrappers the DOM's binding makes in classes derived from Element's, the
// SVG DOM's types over pr/svg_dom.h, TimeEvent, and Document's rootElement.
//
// SVG2 - https://svgwg.org/svg2-draft/

#pragma once

#include "pr/css_js.h"
#include "pr/dom_js.h"
#include "pr/js.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The binding of a realm's SVG.
typedef struct PrSvgJs PrSvgJs;

// Defines the interfaces in the realm of `dom`, whose CSSOM's binding is `css`. The members that SVG elements share
// with HTML's and MathML's (HTMLOrSVGElement, GlobalEventHandlers), and the hyperlink members of SVGAElement
// (HTMLHyperlinkElementUtils), are the binding of HTML's to add.
PrSvgJs* prSvgJsCreate(PrDomJs* dom, PrCssJs* css);

// Destroys the binding, before its realm's DOM binding.
void prSvgJsDestroy(PrSvgJs* PR_NULLABLE binding);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
