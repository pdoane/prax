// The color atlas: a frame's cache of the pixels of glyphs that paint themselves, rendered once at a scale and a phase
// into pages of premultiplied color that the frame keeps as Kept surfaces, so that each later plan draws a run of them
// as one draw of its entries instead of playing each glyph's picture.
//
// A page is a Kept surface under a key of its own. A plan draws the entries that it adds into their boxes of the page,
// each cleared first, so that no pass into a page clears it and passes into one page in one plan commute; the frame
// keeps what the page drew, plan after plan (drawKeptAdd). Emptying a page gives it a new key, so a segment that reads
// the old key reads the texels that it was planned with until the frame drops them, and a page that the frame dropped,
// for its budget, for idleness or because the commands that drew it were cancelled, is emptied at the next plan.
//
// An entry is keyed by its glyph's picture (drawGlyphCachePicture), which names the glyph, its font, its palette and
// the text color where it takes it, by the scale that its strike draws it at, and by its phase. Its box is its
// picture's bounds at that scale and phase, a pixel larger on each side, relative to the pixel that holds the glyph's
// origin, as an atlas entry's is (PrDrawPlanAtlasEntry). A glyph whose box is larger than a page is not held.

#pragma once

#include "pr/draw_picture.h"
#include "pr/draw_plan.h"
#include "pr/geom.h"

#include "draw/src/draw_glyph.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The side of a page, in texels, and the most pages that a frame keeps.
constexpr uint32_t kDrawColorPageSize = 512;
constexpr uint32_t kDrawColorMaxPages = 4;

struct DrawColorAtlas;
struct DrawKeptTable;

// Creates an empty atlas, or frees one.
DrawColorAtlas* drawColorAtlasCreate(void);
void drawColorAtlasDestroy(DrawColorAtlas* PR_NULLABLE atlas);

// Begins a plan of the frame whose Kept surfaces are `kept`: empties each page that the frame no longer keeps, or every
// page if `redraw`, as the Redraw reference draws every Kept surface anew.
void drawColorAtlasBegin(DrawColorAtlas* atlas, const DrawKeptTable& kept, bool redraw);

// An entry of the atlas, found or added: where its texels lie on its page, and its box relative to the pixel that holds
// its glyph's origin.
struct DrawColorEntry {
    PrUVec2 texel;
    PrUVec2 extent;
    PrIVec2 origin;
    uint32_t page;
    uint32_t slot;              // the entry's in the atlas
    bool added;                 // added by this call: the caller draws its picture into its box
};

// Finds the entry of `picture`, a glyph's, drawn by `linear` from its ems to target pixels with its origin at `phase`
// within its pixel, or adds it to a page, emptying a page that this plan found no entry on if every page is full.
// Returns false if the glyph is not held: its box is empty, unbounded or larger than a page, or no page has room.
bool drawColorAtlasFind(DrawColorAtlas* atlas, const PrDrawPicture* picture, PrAffine2 linear, DrawPhase phase,
    DrawColorEntry* out);

// Forgets the entry in `slot` (DrawColorEntry::slot), added by this plan, whose texels did not come out as its picture
// draws, such as one whose image has not arrived. Its box stays taken until its page is emptied.
void drawColorAtlasForget(DrawColorAtlas* atlas, uint32_t slot);

// Returns the key of the Kept surface of page `page`.
uint64_t drawColorAtlasPageKey(const DrawColorAtlas* atlas, uint32_t page);

// Returns the transform from a glyph's ems to the pixels of its page under which the entry's picture draws into its
// box, for a glyph drawn by `linear` at `phase`.
PrAffine2 drawColorEntryPlace(const DrawColorEntry& entry, PrAffine2 linear, DrawPhase phase);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
