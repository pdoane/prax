// ECMAScript's regular expressions: a parser of the pattern, a compiler of it to steps, and a matcher that backtracks
// through them as the language's semantics do.
//
// ecma262 - https://tc39.es/ecma262/#sec-regexp-regular-expression-objects

#pragma once

#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/regex.h"

#include "regex/src/regex_text.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A step of an ECMAScript program.
struct RegexEcmaStep {
    uint8_t op;
    bool backward;          // the step reads the text before its position, as a lookbehind does
    bool greedy;            // a repetition's test prefers another repetition
    PrRegexFlags flags;     // the i, m and s flags that the step reads, as the pattern's flags and the modifiers of the
                            // groups around it set them
    uint32_t a;
    uint32_t b;
    uint32_t c;
    uint32_t d;
};

// A range of code points or code units, both ends included.
struct RegexEcmaRange {
    uint32_t low;
    uint32_t high;
};

// A class: a range of the program's ranges, and the white space of \s or of \S, which the class may also hold.
struct RegexEcmaClass {
    uint32_t first;
    uint32_t count;
    bool negated;
    bool space;
    bool notSpace;
};

// What a pattern compiles to. The state of a match is the groups' two slots each, then the registers that repetitions
// count in.
struct RegexEcmaProgram {
    RawArray<RegexEcmaStep> steps;
    RawArray<RegexEcmaRange> ranges;
    RawArray<RegexEcmaClass> classes;
    RawArray<PrRawString> names;    // each group's name, or the null string
    RawArray<uint32_t> sameName;    // for each group, the next group of its name, in a ring, which a named
                                    // backreference reads: alternatives may repeat a name, though at most one of its
                                    // groups takes part in a match
    uint32_t groups;                // with group 0
    uint32_t registers;
    PrRegexFlags flags;

    // The elements that a match can start with, where they are known, so that a search skips the positions where none
    // is: the ASCII ones by bit, and any other in `firstRanges`, in order and apart.
    bool hasFirst;
    uint64_t firstAscii[2];
    RawArray<RegexEcmaRange> firstRanges;
};

// Compiles a pattern into `program`, which is zeroed. On failure, the program holds nothing that needs freeing.
PrStatus regexEcmaCompile(PrStringView pattern, PrRegexFlags flags, RegexEcmaProgram* program);
void regexEcmaReset(RegexEcmaProgram* program);

// Searches text from `start`, or only there if `anchored`, and for a match that ends at the end of the text if `whole`.
// Writes the groups of a match to `out`, up to `capacity`.
PrRegexOutcome regexEcmaSearch(const RegexEcmaProgram* program, const RegexUtf8Text& text, uint32_t start, bool anchored,
    bool whole, const PrRegexSearchOptions* PR_NULLABLE options, PrRegexGroup* PR_NULLABLE out, uint32_t capacity);
PrRegexOutcome regexEcmaSearch(const RegexEcmaProgram* program, const RegexWtf8UnitText& text, uint32_t start, bool anchored,
    bool whole, const PrRegexSearchOptions* PR_NULLABLE options, PrRegexGroup* PR_NULLABLE out, uint32_t capacity);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
