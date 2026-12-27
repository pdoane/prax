// The glyphs of a run, the passes that replace them, and where lookups may start among them.

#pragma once

#include "pr/base.h"
#include "pr/integer.h"
#include "pr/raw_array.h"

#include "text/backends/builtin/src/ot_face.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A character of the run, and the glyph that it becomes.
struct OtGlyph {
    uint64_t lookups;           // OtPlanGlyph::lookups of the table being applied
    uint32_t codePoint;
    uint32_t cluster;           // the first byte in the run of the characters that the glyph is from
    uint32_t mask;              // the features that apply to the glyph
    uint16_t id;
    OtGlyphFlags flags;
    OtTraits traits;

    // The ligature that the glyph is, or that it is a mark on: the ligature's number in the high three bits, zero for
    // none, then kOtLigatureSelf and its count of components, or the component that the mark is on. A glyph that a
    // substitution made one of several has its position among them as the component, with no number.
    uint8_t ligature;

    uint8_t combining;          // the combining class that orders the glyph among the marks of its base
    uint8_t form;               // OtForm or OtJamo, by the rules of the plan

    // In a script whose syllables are reordered: the class of the glyph by the rules of the plan, an OtUniversal or an
    // OtAksara, where it goes in its syllable, and its syllable. A syllable is a number that differs from those of the
    // syllables beside it, in the high four bits, and its OtSyllable.
    uint8_t category;
    uint8_t place;
    uint8_t syllable;
};

// Set in OtGlyph::ligature for the ligature itself, rather than a mark on one.
constexpr uint8_t kOtLigatureSelf = 0x10;

// The glyphs of a run, while a pass replaces them. The glyphs before `done` are the pass's output, and those from
// `next` to `end` its input. The gap between them holds what the pass has removed. Outside of a pass, `done` and `next`
// are zero.
struct OtGlyphs {
    RawArray<OtGlyph> storage;
    uint32_t done;
    uint32_t next;
    uint32_t end;

    uint32_t remaining() const { return end - next; }
};

// Where the lookups of a table may start in a run: for each bit of OtGlyph::lookups, a set of the glyphs that have it.
// Most lookups may start at few of a run's glyphs, and find those here without reading the others. A set may hold a
// glyph that has since changed, so a lookup checks what it finds.
struct OtStarts {
    RawArray<uint64_t> sets;            // by lookup bit, `words` words each, of a bit for each glyph
    uint32_t words;
    uint64_t rows;                      // the lookup bits whose sets hold something. Those of others are not cleared
    bool isValid;                       // false once a glyph has been added or removed, which moves those after it
};

// Starts a pass, or ends it, leaving its output as the glyphs.
void otGlyphsBegin(OtGlyphs* glyphs);
void otGlyphsFinish(OtGlyphs* glyphs);

// Moves the next `count` glyphs to the output unchanged.
void otGlyphsKeep(OtGlyphs* glyphs, uint32_t count);

// Moves glyphs between the input and the output until the output has `count`, or the input is empty.
void otGlyphsMoveTo(OtGlyphs* glyphs, uint32_t count);

// Makes room for `count` glyphs to be output beside those that the gap holds. Moves the input, but not the output.
void otGlyphsReserve(OtGlyphs* glyphs, uint32_t count);

// Drops the next glyph. Its characters join the cluster of a neighbor.
void otGlyphsDrop(OtGlyphs* glyphs);

// Merges the clusters of the input glyphs [start, end), or of the output glyphs, into one.
void otGlyphsMergeInput(OtGlyphs* glyphs, uint32_t start, uint32_t end);
void otGlyphsMergeOutput(OtGlyphs* glyphs, uint32_t start, uint32_t end);

// The fewest glyphs whose starts are worth finding. Every lookup reads all the glyphs of a shorter run.
constexpr uint32_t kOtStartsMin = 48;

// Finds the starts of those of the lookups `kinds` that `count` glyphs have, or adds the starts of a glyph whose
// lookups have changed to `lookups`.
void otStartsOpen(OtStarts* starts, const OtGlyph* glyphs, uint32_t count, uint64_t kinds);
void otStartsAdd(OtStarts* starts, uint32_t glyph, uint64_t lookups);

// Returns the first glyph from `from` on where a lookup whose bit is `bit` may start, or UINT32_MAX for none.
inline uint32_t otStartsNext(const OtStarts& starts, uint64_t bit, uint32_t from) {
    uint32_t word = from / 64;
    if ((starts.rows & bit) == 0 || word >= starts.words)
        return UINT32_MAX;
    const uint64_t* set = starts.sets.data + size_t(prU64LowestBit(bit)) * starts.words;
    uint64_t bits = set[word] >> from % 64 << from % 64;
    while (bits == 0) {
        if (++word == starts.words)
            return UINT32_MAX;
        bits = set[word];
    }
    return word * 64 + prU64LowestBit(bits);
}

// Sets the character of a glyph, with its traits and glyph in the face.
void otGlyphSetCharacter(OtGlyph* glyph, OtFace* face, uint32_t codePoint);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
