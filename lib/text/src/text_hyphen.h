// Hyphenation's internals: the tables of a hyphenator, which tools/gen/hyphen_rules.py compiles from a language's rules
// into generated code.

#pragma once

#include "pr/text_hyphen.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// What a pattern gives the places from its first: the numbers of `count` places from `first`, of the places before each
// of its symbols and after its last.
struct TextHyphenOp {
    uint16_t values;            // the offset of the numbers in the hyphenator's values
    uint8_t first;
    uint8_t count;
};

// A word that the patterns hyphenate wrongly, in lowercase, and the places where it breaks.
struct TextHyphenException {
    uint32_t text;              // the offset of the word in the hyphenator's text, as UTF-8
    uint32_t size;
    uint32_t breaks;            // the offset of its breaks in the hyphenator's breaks, each the code points before it
    uint32_t breakCount;
};

// The trie of one level of patterns, packed: the child of the node whose base is b by symbol s is slot b + s, if the
// slot's symbol is s. A slot holds its symbol, the base of its child, or zero if it has none, and one more than the
// index of the op of the pattern that ends at its child, or zero. The root's base is zero.
struct TextHyphenLevel {
    const uint32_t* PR_NULLABLE slots;
    uint32_t count;
};

// One language's rules. Patterns are spelled in symbols: 1 for either end of a word, and from 2 the letters of the
// rules in order of code point.
struct TextHyphenator {
    TextHyphenLevel levels[2];         // the compound level, then the word level
    bool compound;                     // true if the compound level is used
    bool capitalized;
    uint8_t before;
    uint8_t after;
    uint8_t compoundBefore;
    uint8_t compoundAfter;

    // How a slot is divided: its symbol in the low bits, then its link, then its op.
    uint32_t symbolMask;
    uint32_t linkShift;
    uint32_t linkMask;
    uint32_t opShift;

    // The symbols of the letters: `direct` holds the symbol of each code point from `alphabetFirst`, zero for none, or
    // else `sorted` holds the letters' code points in order, each the symbol of its index plus two.
    uint32_t alphabetFirst;
    uint32_t alphabetCount;
    const uint16_t* PR_NULLABLE direct;
    const uint32_t* PR_NULLABLE sorted;

    const TextHyphenOp* PR_NULLABLE ops;
    const uint8_t* PR_NULLABLE values;
    const char* PR_NULLABLE text;           // the exceptions' words, UTF-8

    // The exceptions, sorted by word as bytes.
    const TextHyphenException* PR_NULLABLE exceptions;
    uint32_t exceptionCount;
    const uint8_t* PR_NULLABLE breaks;

    // The strings next to which no word breaks, as code points, each ending where the next starts.
    const uint32_t* PR_NULLABLE noHyphen;
    const uint32_t* PR_NULLABLE noHyphenEnds;
    uint32_t noHyphenEndCount;
};

} // namespace pr_impl

// C opaque types
struct PrTextHyphenator : pr_impl::TextHyphenator {};

PR_ASSUME_NONNULL_END
