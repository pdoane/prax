// The shaping of one run: its glyphs, and the state that the steps share. The steps turn its characters into positioned
// glyphs, which stay in the order of the text throughout.

#pragma once

#include "pr/base.h"
#include "pr/raw_array.h"
#include "pr/text.h"

#include "text/backends/builtin/src/ot_glyphs.h"
#include "text/backends/builtin/src/ot_plan.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// How a glyph is attached to another.
enum {
    OtAttachment_None,
    OtAttachment_Mark,          // at an anchor of its base
    OtAttachment_Cursive,       // to its neighbor in a joined line of glyphs, which move across the line together
};
typedef uint8_t OtAttachment;

// The position of a glyph, in font units with y up.
struct OtPosition {
    int32_t xOffset;
    int32_t yOffset;
    int32_t xAdvance;
    int32_t yAdvance;
    int32_t parent;             // the glyph that this one is attached to, relative to it
    OtAttachment attachment;
};

// The most characters of context on either side of a run that joining looks through for a letter.
constexpr uint32_t kOtMaxContext = 5;

// The most glyphs that a rule matches.
constexpr uint32_t kOtMaxMatch = 64;

// The deepest that contextual lookups nest.
constexpr uint32_t kOtMaxNesting = 64;

// The run being shaped, and the memory that shaping reuses.
struct OtShape {
    OtFace* face;
    OtFont* font;
    OtPlan* plan;
    const PrTextRun* run;

    OtGlyphs glyphs;
    RawArray<OtPosition> positions;     // by glyph
    OtStarts starts;                    // of the table being applied
    RawArray<OtFeature> features;       // what the run asks for, for the key of its plan

    PrTextDirection direction;          // the direction of the glyphs, which is the script's own
    bool isReversed;                    // the run goes against the direction of its script
    bool isVertical;
    OtTraits traits;                    // those of any character of the run
    OtGlyphFlags flags;                 // those of any glyph of the run as it is positioned
    uint64_t lookups;                   // those of any glyph of the run, of the table being applied
    uint32_t ligatureCount;             // the ligatures made, which number them
    uint32_t random;                    // the state of the choice among random alternates
    bool hasAttachments;
    bool hasStretch;                    // some glyphs are the pieces of a sign that stretches
    bool hasDeleted;                    // some glyphs are kAatDeletedGlyph

    // The ranges of the run with features of their own, for the chains of morx: the first byte of each, and the flags
    // of each chain in each range.
    RawArray<uint32_t> ranges;
    RawArray<uint32_t> rangeFlags;

    // The work left before shaping gives up on applying lookups, and the most glyphs that it makes, so that a font
    // cannot make a short text take unbounded time or memory.
    int32_t budget;
    uint32_t maxGlyphs;
};

// Reads the characters of the run, finds its direction and its plan.
void otShapeOpen(OtShape* shape, OtFace* face, OtFont* font, const PrTextRun* run);

// Gives glyphs what the lookups of GSUB do to them, once their characters are settled.
void otShapeReadGlyphs(OtShape* shape, OtGlyph* glyphs, uint32_t count);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
