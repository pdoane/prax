// The Geometry Interfaces in lib/js, which the DOM's binding defines in its realm.

#pragma once

#include "pr/dom_geometry.h"
#include "pr/dom_js.h"
#include "pr/js.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// What the interfaces read from the binding, which they keep as their context.
struct DomJsGeometry {
    PrDomJsMatrixParseFn PR_NULLABLE parse;     // the parser of DOMMatrix's strings (prDomJsSetMatrixParser)
};

// Defines DOMPoint, DOMRect, DOMQuad, DOMMatrix and their read-only interfaces, and DOMRectList, in the realm.
// DOMMatrix's constructor parses its strings with the parser that `parse` holds, which the binding keeps and CSS sets
// (prDomJsSetMatrixParser), and describes no matrix with a string while it is null.
void domJsDefineGeometry(PrJsRealm* realm, DomJsGeometry* geometry);

// Returns a new DOMRect, a new DOMRectReadOnly, a new DOMRectList, a new DOMMatrix and a new DOMPoint, in the current
// scope (prDomJsRect, prDomJsMatrix, prDomJsPoint).
PrJsObject* domJsRect(PrJsRealm* realm, PrDomRect rect);
PrJsObject* domJsRectReadOnly(PrJsRealm* realm, PrDomRect rect);
PrJsObject* domJsRectList(PrJsRealm* realm, const PrDomRect* PR_NULLABLE rects, uint32_t count);
PrJsObject* domJsMatrix(PrJsRealm* realm, PrDomMatrix matrix);
PrJsObject* domJsPoint(PrJsRealm* realm, PrDomPoint point);

// The matrix of a DOMMatrix, or of a DOMMatrixReadOnly too unless `mutableOnly`, or null (prDomJsMatrixFromValue).
PrDomMatrix* PR_NULLABLE domJsMatrixFromValue(PrJsValue value, bool mutableOnly);

// The point of a DOMPointReadOnly and the rectangle of a DOMRectReadOnly (prDomJsPointFromValue, prDomJsRectFromValue).
bool domJsPointFromValue(PrJsValue value, PrDomPoint* out);
bool domJsRectFromValue(PrJsValue value, PrDomRect* out);

// The reflecting objects of a value that another module keeps, and the value of such an object (prDomJsPointReflecting
// and the others).
PrJsObject* domJsPointReflecting(PrJsRealm* realm, PrDomReflected* reflected);
PrJsObject* domJsRectReflecting(PrJsRealm* realm, PrDomReflected* reflected);
PrJsObject* domJsMatrixReflecting(PrJsRealm* realm, PrDomReflected* reflected);
PrDomReflected* PR_NULLABLE domJsReflectedFromValue(PrJsValue value);

// Stores a change to a reflecting DOMMatrix's value (prDomJsMatrixCommit).
bool domJsMatrixCommit(PrJsRealm* realm, PrJsValue value);

// Read a DOMPointInit and a DOMMatrix2DInit (prDomJsPointInitRead, prDomJsMatrix2DInitRead).
bool domJsPointInitRead(PrJsRealm* realm, PrJsValue value, PrDomPoint* out);
bool domJsMatrix2DInitRead(PrJsRealm* realm, PrJsValue value, PrDomMatrix* out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
