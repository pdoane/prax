// The atlas: the planner's cache of the coverage of glyphs and small paths, on pages of 8-bit coverage in memory, which
// a plan's Atlas draws read (PrDrawPlanAtlasEntry, PrDrawPlanPage), and of the stroked outlines of the glyphs and paths
// that it does not hold, which a plan draws as paths.
//
// An entry is rasterized the first time its glyph or path is drawn, filled or stroked, at a scale and at one of
// kDrawGlyphPhases positions within a pixel along each axis, with the coverage that the uncached fill would have:
// flattened, or stroked and aligned (drawStrokeLower), at the planner's tolerance, nonzero area coverage. It lands on
// the pixel grid, so an executor reads its texels one for one, and its texels hold exactly its coverage, with no
// gutter.
//
// A plan's use of the atlas runs from drawAtlasBegin to drawAtlasEnd. An entry found or added during a plan, and every
// page that drawAtlasKeep keeps, keeps its texels until the plan after it ends, so the draws that read them see them
// unchanged. When the atlas is full, it empties a page that holds none of those entries, and none that the caller keeps
// for other frames' plans.

#pragma once

#include "pr/draw.h"
#include "pr/draw_plan.h"
#include "pr/font.h"
#include "pr/geom.h"
#include "pr/path.h"

#include "draw/src/draw_glyph.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The most pages an atlas has, so that a mask of pages fits a uint64_t.
constexpr uint32_t kDrawAtlasMaxPages = 64;

// How an atlas lays out its pages and rasterizes its entries.
struct DrawAtlasOptions {
    uint32_t size;              // a page is `size` by `size` texels
    uint32_t maxPages;          // at most kDrawAtlasMaxPages
    float tolerance;            // how far a flattened outline may lie from its curves, in target pixels
};

// What an atlas holds and has done since it was created.
struct DrawAtlasInfo {
    uint32_t entryCount;
    uint32_t pageCount;
    uint64_t rasterizations;    // entries rasterized
    uint64_t clears;            // pages emptied to make room
};

struct DrawAtlas;

// Creates an empty atlas, or frees one.
DrawAtlas* drawAtlasCreate(const DrawAtlasOptions& options);
void drawAtlasDestroy(DrawAtlas* PR_NULLABLE atlas);

// Begins a plan's use of the atlas. The entries found by the last plan may move from now on, except those on the pages
// of `keep`, a mask of page indices, such as the pages that other frames' live plans read (drawAtlasEnd).
void drawAtlasBegin(DrawAtlas* atlas, uint64_t keep);

// Returns the atlas's count of emptied pages: a stamp that a segment records once its entries are found, with the mask
// of the pages they lie on, to give to drawAtlasKeep when it is reused.
uint64_t drawAtlasStamp(const DrawAtlas* atlas);

// Keeps the texels of the pages of `pages` for this plan, as if an entry on each had been found, for a segment planned
// at `stamp` whose entries lie on them. Returns false, and keeps nothing, if one of them has been emptied since: the
// segment's entries are gone, and it must be planned anew.
bool drawAtlasKeep(DrawAtlas* atlas, uint64_t pages, uint64_t stamp);

// Finds glyphs `first` to `first + count` of the run, which share `strike` (drawGlyphStrike) under `toTarget`, which
// maps the run's space to target pixels, each at its phase (drawGlyphLanded), filled, or stroked by `stroke` in the
// run's space (drawStrokeLower), and rasterizes each on first use. Writes the entries of the glyphs that have texels to
// `out`, which has room for `count`, in order, and their number to `written`: a glyph with no outline, such as a space,
// draws nothing and has no entry. Returns the number of glyphs found, which stops short of `count` at a glyph that is
// not drawn from the atlas, because the strike is not phased, its stroke reaches too far, or it fits on no page. The
// caller draws that glyph's outline and goes on from the glyph after it.
uint32_t drawAtlasGlyphs(DrawAtlas* atlas, const PrFontGlyphRun* run, uint32_t first, uint32_t count,
    const DrawGlyphStrike& strike, PrAffine2 toTarget, const PrDrawStroke* PR_NULLABLE stroke,
    PrDrawPlanAtlasEntry* out, uint32_t* written);

// Finds the coverage of `path` filled by `rule`, or stroked by `stroke` (drawStrokeLower), which `toTarget` maps to
// target pixels, at a phase: its translation moved to the nearest of kDrawGlyphPhases positions within a pixel
// (drawPhaseOf). Rasterizes it on first use, and writes its entry to `out`, which has no texels if the path covers
// nothing. The entry is keyed on the path's id, the rule or the stroke's shape and alignment, the scale and the phase.
// Returns false if the path is not drawn from the atlas: it is rotated, skewed, mirrored or larger than the atlas
// takes, or it fits on no page.
bool drawAtlasPath(DrawAtlas* atlas, const PrPath* path, PrPathFillRule rule, const PrDrawStroke* PR_NULLABLE stroke,
    PrAffine2 toTarget, PrDrawPlanAtlasEntry* out);

// Returns the outline of `glyph` of the strike stroked by `stroke` in the run's space (drawStrokeLower): in target
// pixels from the glyph's origin, for a glyph that the atlas does not hold. Each outline is lowered once for the glyph,
// the strike's transforms and the stroke, and kept while plans ask for it. It stays valid until the next call.
const PrPathPolyline* drawAtlasGlyphStroke(DrawAtlas* atlas, const DrawGlyphStrike& strike, uint16_t glyph,
    const PrDrawStroke* stroke);

// Returns the outline of `path` stroked by `stroke` (drawStrokeLower) under `toTarget`, less its translation, for a
// path that the atlas does not hold, kept as drawAtlasGlyphStroke keeps a glyph's, by the path's id.
const PrPathPolyline* drawAtlasPathStroke(DrawAtlas* atlas, const PrPath* path, PrAffine2 toTarget, const PrDrawStroke* stroke);

// Ends a plan's use of the atlas. Writes each of the atlas's pages (DrawAtlasInfo::pageCount) to `out`, in the order of
// their indices, which the entries name: its texels, and the region that changed since the last plan ended. Returns the
// mask of the pages that this plan read: those that its entries lie on and those it kept. The pages' texels stay
// unchanged until the next drawAtlasBegin.
uint64_t drawAtlasEnd(DrawAtlas* atlas, PrDrawPlanPage* out);

// Returns what the atlas holds and has done.
DrawAtlasInfo drawAtlasInfo(const DrawAtlas* atlas);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
