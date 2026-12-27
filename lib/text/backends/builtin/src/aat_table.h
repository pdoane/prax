// The structures that Apple's layout tables share: lookup tables and state tables
// (https://developer.apple.com/fonts/TrueType-Reference-Manual/RM06/Chap6Tables.html).
//
// The tables come in two forms. The extended one, of morx and kerx, has wider fields than the one of mort and kern that
// it replaced.

#pragma once

#include "pr/base.h"

#include "text/backends/builtin/src/ot_table.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// What aatLookup returns for a glyph that a lookup table does not list.
constexpr uint32_t kAatMissing = UINT32_MAX;

// The glyph that stands for one that a substitution deleted. It keeps its place until the state tables are done, which
// have a class for it.
constexpr uint16_t kAatDeletedGlyph = 0xffff;

// Returns the value of `valueSize` bytes, 2 or 4, that a lookup table gives a glyph of a font with `glyphCount` glyphs,
// or kAatMissing. A table may list glyphs past the font's, which the subtables of morx pass between them.
uint32_t aatLookup(OtTable lookup, uint16_t glyph, uint32_t glyphCount, uint32_t valueSize);

// Returns the value of `valueSize` bytes, 1 or 2, that a class table gives a glyph, or kAatMissing. It is the form
// before lookup tables: an array of the values of a range of glyphs.
uint32_t aatClassTableValue(OtTable classes, uint16_t glyph, uint32_t valueSize);

// The entries of a machine's cache of classes, each for the glyphs that are equal in their low bits.
constexpr uint32_t kAatCachedClasses = 128;

// A state table: a machine that reads the glyphs of a run, whose state and the class of each glyph choose what to do
// there.
struct AatMachine {
    OtTable table;                          // from the start of the state table
    OtTable classes;
    uint64_t states;                        // the byte offset of the first state, which is the one to start in
    uint64_t entries;                       // and that of the entries
    uint32_t classCount;
    uint32_t glyphCount;                    // the glyphs of the font
    uint32_t* PR_NULLABLE cachedClasses;    // one more than the glyph in the high bits, and its class
    uint8_t valueCount;                     // the 16-bit values that each entry ends in
    bool isExtended;
};

// The classes that every state table has.
enum {
    AatClass_EndOfText,
    AatClass_OutOfBounds,       // a glyph that the class table does not list
    AatClass_DeletedGlyph,
    AatClass_EndOfLine,
    AatClass_Count,
};
typedef uint32_t AatClass;

// An entry of a state table: what to do at a glyph, and the state that follows, as the byte offset of its row.
struct AatEntry {
    uint64_t state;
    uint16_t flags;
    uint16_t values[2];
};

// The flags that every kind of entry has: to do what the kind marks a glyph for, and to stay at the glyph for the next
// state.
constexpr uint16_t kAatMark = 0x8000;
constexpr uint16_t kAatDontAdvance = 0x4000;

// Opens a state table that starts at the start of `table`, and whose entries end in `valueCount` values, into `out`.
// Returns false for one that is no state table.
bool aatMachineOpen(OtTable table, bool isExtended, uint8_t valueCount, uint32_t glyphCount, AatMachine* out);

// Frees what a machine holds.
void aatMachineReset(AatMachine* machine);

// Returns the class of a glyph, read from the table, or through the machine's cache.
uint32_t aatMachineFindClass(const AatMachine* machine, uint16_t glyph);
uint32_t aatMachineClass(AatMachine* machine, uint16_t glyph);

// Returns the entry for a class in a state.
AatEntry aatMachineEntry(const AatMachine* machine, uint64_t state, uint32_t classIndex);

// Returns true if a glyph may do anything in the machine's first state but move on to the next.
bool aatMachineStartsAt(const AatMachine* machine, uint16_t glyph);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
