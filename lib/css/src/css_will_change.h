// The effects that will-change requests ahead of a change (css-will-change-1/#will-change).
//
// css-will-change-1 - https://drafts.csswg.org/css-will-change-1/
// web-animations-1 - https://drafts.csswg.org/web-animations-1/
//
// Naming a property creates the stacking context and the containing block that a value of the property other than its
// initial value would create. An animation requests the same for each property that it animates while it is current or
// in effect (web-animations-1/#side-effects-section).

#pragma once

#include "pr/css.h"

#include "css/src/css_value.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The effects that will-change can request.
enum {
    // A transform, a perspective or an offset path: a containing block for all descendants.
    CssWillChangeFlag_Transforms = 1u << 0,

    // Opacity: a stacking context that composites as a layer, and a backdrop root.
    CssWillChangeFlag_Composites = 1u << 1,

    // A filter or a backdrop filter: a containing block for all descendants, and a backdrop root.
    CssWillChangeFlag_Filters = 1u << 2,

    // A clip path, a mask, a blend mode or a view transition name: a backdrop root.
    CssWillChangeFlag_Groups = 1u << 3,

    // Position: a stacking context, as fixed and sticky create, and a containing block for absolutely positioned
    // descendants, as every value other than static creates.
    CssWillChangeFlag_Positions = 1u << 4,

    // Isolation: a stacking context.
    CssWillChangeFlag_Isolates = 1u << 5,

    // Contain: a stacking context and a containing block for all descendants, as layout and paint containment create
    // (css-contain-2/#containment-layout).
    CssWillChangeFlag_Contains = 1u << 6,

    // Z-index: a stack level, which creates a stacking context wherever z-index applies.
    CssWillChangeFlag_Levels = 1u << 7,
};
typedef uint8_t CssWillChangeFlags;

// Returns the effects that will-change requests if it names `property`. A shorthand requests what its longhands
// request, and an alias what the property that it aliases requests.
CssWillChangeFlags cssWillChangeFromProperty(PrCssProperty property);

// Returns the effects that a computed will-change requests. A name that is not a property requests nothing.
CssWillChangeFlags cssWillChangeFromValue(CssValueRun run);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
