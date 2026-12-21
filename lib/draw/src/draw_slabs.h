// Slabs: the parts of a large shape's draw that its coverage reaches, so that an executor whose cost grows with the
// pixels whose coverage it evaluates draws a large shape as them; the pixels are the same either way.

#pragma once

#include "pr/draw_plan.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// How the pixels of a slab draw: with the draw's coverage; whole, as a Solid draw does; or, of a shadow, with the
// coverage of its blurred shape alone, as its caster's edge crosses none of them, so that they lie wholly outside a
// drop shadow's caster, or wholly inside an inner shadow's.
enum {
    DrawSlabKind_Coverage,
    DrawSlabKind_Solid,
    DrawSlabKind_Uncut,
};
typedef uint8_t DrawSlabKind;

// A part of a draw's box, in its pass's pixels, that draws as `kind` says.
struct DrawSlab {
    PrIRect box;
    DrawSlabKind kind;
};

// The most slabs of a draw (drawSlabsOf).
constexpr uint32_t kDrawMaxSlabs = 96 * 7;

// Writes to `out` the parts of the box of a draw of `coverage` over `box`, of the coverage record `record`, that its
// coverage reaches, for a CornerRect or Ring draw large enough to divide: bands of whole rows, and along each band the
// pixels that the shape's edges cross, the pixels that it covers whole, which draw Solid, and none over a ring's
// middle. A Shadow draw large enough divides by its caster: a drop shadow into the pixels that the caster's edge
// crosses, those outside it (Uncut), and none within it; an inner shadow into the pixels that the caster's edge
// crosses, those inside it (Uncut), and none where the shape covers all that its Gaussian reaches. Returns their
// number, at most kDrawMaxSlabs, or zero to draw the box whole, as for any other coverage.
uint32_t drawSlabsOf(PrDrawCoverage coverage, const void* record, PrIRect box, DrawSlab* out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
