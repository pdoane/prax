// Font palettes: the palettes that a document's @font-palette-values rules define, and the palette that a computed
// font-palette chooses with them (css-fonts-4/#font-palette-values, css-fonts-4/#font-palette-prop).

#pragma once

#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"
#include "pr/text_font.h"

#include "css/src/css_value.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

struct CssRuleData;
struct CssStyleContext;

// The palettes that the rules of a name define: for each family that one of them names, the base palette and the colors
// of the last that names it.
struct CssFontPalette {
    PrRawString name;
    PrTextBuffer families;                      // the names that `values` view
    RawArray<PrTextPaletteValues> values;       // their colors view `colors`
    RawArray<PrFontPaletteColor> colors;
};

// A document's palettes, by name: of the rules of a name that name a family, the last in cascade order gives it its
// palette.
struct CssFontPalettes {
    RawArray<CssFontPalette> palettes;

    // A hash of what the palettes hold, which differs if a rule changed in place or was replaced, at any address.
    uint64_t hash;
};

// Resolves the palettes that the `count` @font-palette-values rules `rules` define, in cascade order, into `out`, in
// place of what it held. A calculation in a descriptor computes in `context`, which has no element: its font is the
// initial font (cssDescriptorInteger).
void cssFontPalettesBuild(CssFontPalettes* out, const CssRuleData* const PR_NONNULL* PR_NULLABLE rules, uint32_t count,
    const CssStyleContext& context);

// Frees what the palettes hold.
void cssFontPalettesReset(CssFontPalettes* palettes);

// A palette as a text font takes it (PrTextPaletteDesc), whose nodes and rules the description views.
struct CssPaletteChoice {
    RawArray<PrTextPaletteNode> nodes;
    RawArray<PrTextPaletteValues> values;
    PrTextPaletteDesc desc;
};

// Writes the palette that the computed font-palette `value` chooses with the document's palettes to `out`, and returns
// its description, or null for normal, which chooses each font's first palette. The description views `palettes`, which
// outlive it.
const PrTextPaletteDesc* PR_NULLABLE cssPaletteChoose(const CssFontPalettes& palettes, CssValueRun value,
    CssPaletteChoice* out);

// Frees what the choice holds.
void cssPaletteChoiceReset(CssPaletteChoice* choice);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
