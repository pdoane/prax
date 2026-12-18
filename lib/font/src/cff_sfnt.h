// A bare CFF font, as PDF embeds one, wrapped in the sfnt that a font reads.
//
// CFF - Adobe Technical Note #5176, The Compact Font Format Specification

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/raw_array.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns true if the bytes begin as a bare CFF font does: the header of major version 1.
bool fontIsCff(PrByteView bytes);

// Appends to `out` an sfnt of CFF outlines whose CFF table is the bare CFF font in `bytes`, and whose other tables are
// derived from it: its em from the FontMatrix, its advances from the charstrings, its names from the Name INDEX, and a
// Unicode cmap from its glyph names by the Adobe Glyph List, or `cmap` if it is not empty: the cmap table of an
// OpenType font that the CFF font came from. Returns false if the font does not parse.
bool fontSfntFromCff(PrByteView bytes, PrByteView cmap, RawArray<uint8_t>& out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
