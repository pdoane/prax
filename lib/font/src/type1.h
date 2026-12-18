// Type 1 fonts, converted to the bare CFF font that a font reads by way of an sfnt (cff_sfnt.h).
//
// Type 1 - Adobe Type 1 Font Format CIDFont - Adobe CMap and CIDFont Files Specification

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/raw_array.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns true if the bytes begin as a Type 1 font does: a PFB segment, or the cleartext of a PFA or of a font that PDF
// embeds.
bool fontIsType1(PrByteView bytes);

// Appends to `out` the bare CFF font of the Type 1 font in `bytes`: a PFB file, a PFA file, or the cleartext and the
// eexec-encrypted part that PDF embeds, which may be binary or hexadecimal; or of the CID-keyed font (CIDFontType 0) in
// `bytes`, whose data after StartData may be binary or hexadecimal too, as a CID-keyed CFF font with its CIDs, and its
// registry and ordering. The glyphs keep their names or CIDs, the encoding the font's own, and the outlines their
// coordinates, those of a CID-keyed font's glyphs in the matrix of its first font dictionary, with seac's accents
// composed and flex drawn as its curves; hints are dropped. Returns false if the font does not parse.
bool fontCffFromType1(PrByteView bytes, RawArray<uint8_t>& out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
