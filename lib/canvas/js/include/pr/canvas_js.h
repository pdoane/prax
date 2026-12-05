// The 2D rendering context of a canvas in lib/js: CanvasRenderingContext2D, CanvasGradient, CanvasPattern, Path2D,
// ImageData and TextMetrics.
//
// html - https://html.spec.whatwg.org/multipage/canvas.html

#pragma once

#include "pr/canvas.h"
#include "pr/dom_js.h"
#include "pr/js.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The binding of a realm's canvas interfaces.
typedef struct PrCanvasJs PrCanvasJs;

// Defines the interfaces in the realm of `dom`, which binds DOMMatrix and DOMPoint first.
PrCanvasJs* prCanvasJsCreate(PrDomJs* dom);

// Destroys the binding, before its realm's DOM binding.
void prCanvasJsDestroy(PrCanvasJs* PR_NULLABLE binding);

// Reads the options of getContext("2d") (html/#canvasrenderingcontext2dsettings), whose members are read in Web IDL's
// order. A value that is not an object means the defaults. Returns false with the exception pending if reading threw.
bool prCanvasJsSettingsRead(PrJsRealm* realm, PrJsValue value, PrCanvasSettings* out);

// Returns a new CanvasRenderingContext2D of `context`, in the current scope, which keeps `canvas`, the wrapper of its
// canvas element, and whose canvas attribute returns it. The element owns the context.
PrJsObject* prCanvasJsContext(PrCanvasJs* binding, PrCanvas* context, PrJsObject* canvas);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
