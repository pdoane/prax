// The translators' decisions: how a format draws an item, which the walk (pr/draw_translate.h) decides from the
// format's capabilities.

#pragma once

#include "pr/draw_items.h"
#include "pr/draw_translate.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// How a translator draws an item.
enum {
    DrawTranslation_Native,
    DrawTranslation_Lowered,
    DrawTranslation_Rasterized,
};
typedef uint8_t DrawTranslation;

// Returns how a format of `caps` draws `item`. Scopes other than layers, and embedded pictures, are native: the walk
// enters them. A native or lowered leaf still rasterizes where what it draws is not at hand when it is drawn, as the
// texels of a texture that the rasterizer's device does not hold in memory, or an image brush whose tile does not hold
// the shape.
DrawTranslation drawTranslateDecide(const PrDrawTranslateCaps& caps, PrDrawItem item);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
