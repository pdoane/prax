// The effects that will-change requests ahead of a change.

#include "css/src/css_will_change.h"

#include "css/src/css_property.h"

namespace pr_impl {

CssWillChangeFlags cssWillChangeFromProperty(PrCssProperty property) {
    PrCssProperty aliased = kCssPropertyAlias[property];
    CssPropertySpan longhands = kCssPropertyLonghands[aliased];
    if (longhands.count != 0) {
        CssWillChangeFlags flags = 0;
        for (uint32_t l = 0; l < longhands.count; ++l)
            flags |= cssWillChangeFromProperty(kCssPropertyRuns[longhands.start + l]);
        return flags;
    }
    switch (aliased) {
        case PrCssProperty_Transform:
        case PrCssProperty_Translate:
        case PrCssProperty_Rotate:
        case PrCssProperty_Scale:
        case PrCssProperty_Perspective:
        case PrCssProperty_OffsetPath:
            return CssWillChangeFlag_Transforms;
        // preserve-3d creates a stacking context and a containing block for all descendants
        // (css-transforms-2/#transform-style-property).
        case PrCssProperty_TransformStyle:
            return CssWillChangeFlag_Transforms | CssWillChangeFlag_Isolates;
        case PrCssProperty_Opacity:
            return CssWillChangeFlag_Composites;
        case PrCssProperty_Filter:
        case PrCssProperty_BackdropFilter:
            return CssWillChangeFlag_Filters;
        case PrCssProperty_ClipPath:
        case PrCssProperty_MaskImage:
        case PrCssProperty_MaskBorderSource:
        case PrCssProperty_MixBlendMode:
        case PrCssProperty_ViewTransitionName:
            return CssWillChangeFlag_Groups;
        case PrCssProperty_Position:
            return CssWillChangeFlag_Positions;
        case PrCssProperty_Isolation:
            return CssWillChangeFlag_Isolates;
        case PrCssProperty_Contain:
            return CssWillChangeFlag_Contains;
        case PrCssProperty_ZIndex:
            return CssWillChangeFlag_Levels;
        default:
            return 0;
    }
}

CssWillChangeFlags cssWillChangeFromValue(CssValueRun run) {
    CssWillChangeFlags flags = 0;
    for (uint32_t i = 0; i < run.count; i += run.values[i].next) {
        if (run.values[i].kind == PrCssValueKind_Property)
            flags |= cssWillChangeFromProperty(cssValueProperty(&run.values[i]));
    }
    return flags;
}

} // namespace pr_impl
