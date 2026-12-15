// The predefined data of CFF, and the standard Macintosh glyph order that post tables refer to.

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The number of the standard strings, of the glyphs of the Expert and ExpertSubset charsets, and of the standard
// Macintosh glyph names.
constexpr uint32_t kCffStandardStringCount = 391;
constexpr uint32_t kCffExpertCharsetCount = 166;
constexpr uint32_t kCffExpertSubsetCharsetCount = 87;
constexpr uint32_t kMacGlyphNameCount = 258;

// The standard strings, by SID.
extern const char* PR_NONNULL const kCffStandardStrings[kCffStandardStringCount];

// The SIDs of the glyphs that the Standard and Expert encodings give each code, or 0 for none.
extern const uint16_t kCffStandardEncoding[256];
extern const uint16_t kCffExpertEncoding[256];

// The SIDs of the glyphs of the Expert and ExpertSubset charsets, by glyph.
extern const uint16_t kCffExpertCharset[kCffExpertCharsetCount];
extern const uint16_t kCffExpertSubsetCharset[kCffExpertSubsetCharsetCount];

// The names of the standard Macintosh glyph order, which a post table of version 1 or 2 names glyphs by.
extern const char* PR_NONNULL const kMacGlyphNames[kMacGlyphNameCount];

} // namespace pr_impl

PR_ASSUME_NONNULL_END
