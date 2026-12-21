// Glyphs as the planner draws them: where a glyph lands at a phase of a target pixel, as an atlas holds it, and the
// pictures that a decoder records of glyphs that paint themselves.

#pragma once

#include "pr/color.h"
#include "pr/draw_glyph.h"
#include "pr/font.h"
#include "pr/geom.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The positions within a target pixel, along each axis, at which an upright glyph is drawn, and the largest em, in
// target pixels, of a glyph drawn at them.
constexpr uint32_t kDrawGlyphPhases = 4;
constexpr float kDrawGlyphMaxPhasedEm = 160;

// Returns the size in target pixels of the em that the font hints under `toTarget`, which maps a glyph's ems to target
// pixels: its scale if it is a plain scale and the font hints, and zero for the design outline otherwise.
float drawGlyphHintedEm(const PrFont* font, PrAffine2 toTarget);

// Where a point lands at a phase: the pixel that holds it, and the nearest of kDrawGlyphPhases positions within the
// pixel along each axis, or the pixel's top left along an axis that lands on whole pixels.
struct DrawPhase {
    PrIVec2 pixel;
    uint8_t x;                  // in kDrawGlyphPhases
    uint8_t y;
};

// Returns where `point`, in target pixels, lands, on whole pixels along x if `wholeX` and along y if `wholeY`. Returns
// false for a point that is not finite or lies too far away to land on a pixel.
bool drawPhaseOf(PrVec2 point, bool wholeX, bool wholeY, DrawPhase* out);

// Returns the point within its pixel at which a phase lands.
PrVec2 drawPhaseOffset(DrawPhase phase);

// How glyphs of a run are drawn at one scale, which every glyph of a run without transforms of its own shares, and
// which a glyph with a transform of its own has alone: what its ems map to in target pixels, less where its origin
// lands, and how its origin lands.
struct DrawGlyphStrike {
    const PrFont* font;
    PrAffine2 fromEms;          // the glyph's ems to the run's space, less its translation (prDrawGlyphTransform)
    PrAffine2 toTarget;         // the run's space to target pixels, less its translation
    PrAffine2 linear;           // `fromEms`, then `toTarget`: the glyph's ems to target pixels, less translation

    // The size in target pixels of the em that the font hints, or zero for the design outline (prDrawGlyphPath).
    float pixelsPerEm;

    // True if the glyph is drawn upright, unskewed and unmirrored, at an em of at most kDrawGlyphMaxPhasedEm: its
    // origin lands at a phase (drawPhaseOf). A glyph that is not draws where its run puts it.
    bool phased;

    // True if a hinted glyph's origin lands on whole pixels along the axis, as its outline is fitted: along x for a
    // font hinted fully, and along y for one hinted fully or lightly.
    bool wholeX;
    bool wholeY;
};

// Returns the strike of glyph `index` of the run under `toTarget`, which maps the run's space to target pixels, which
// each glyph of the run shares if it has no transforms of its own.
DrawGlyphStrike drawGlyphStrike(const PrFontGlyphRun* run, uint32_t index, PrAffine2 toTarget);

// Returns where the origin of glyph `index` of the run lies in target pixels under `toTarget`.
PrVec2 drawGlyphOrigin(const PrFontGlyphRun* run, uint32_t index, PrAffine2 toTarget);

// Returns the transform from the run's space to target pixels under which glyph `index`, of `strike`, draws: `toTarget`
// moved so that the glyph's origin lands at its phase if the strike is phased, and `toTarget` otherwise. A consumer
// that draws glyphs at phases draws each there, from an atlas or from its outline, so that a glyph lands the same
// however the glyphs around it are split into runs.
PrAffine2 drawGlyphLanded(const DrawGlyphStrike& strike, const PrFontGlyphRun* run, uint32_t index, PrAffine2 toTarget);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
