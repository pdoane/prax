// Hyphenation: where the words of a language may break with a hyphen, by the patterns of that language.
//
// Liang - Word Hy-phen-a-tion by Com-put-er (Stanford, 1983)
// libhyphen - https://github.com/hunspell/hyphen/blob/master/README.hyphen
//
// A hyphenator holds one language's rules: patterns, each a few letters with numbers between them, where a word may
// break if the largest number that a matching pattern gives a place is odd, and the words that the patterns get wrong,
// listed whole as exceptions. Rules come as TeX's patterns and exceptions, as hyph-utf8 publishes them, or as a
// libhyphen dictionary, as LibreOffice and other programs ship them. A dictionary may find the parts of a compound word
// with one set of patterns before it breaks the parts with another. A word breaks without changing its spelling: a
// dictionary whose patterns change it does not compile.
//
// The build generates a hyphenator's tables from its language's rules (tools/gen/gen_hyphen.py): a packed trie of each
// set of patterns, with everything else that hyphenating reads.
//
// Prax builds in the rules of the languages whose patterns hyph-utf8 publishes under permissive licenses, each for the
// locales of its language that it is made for (prTextHyphenatorFromLocale). A build may keep some of them alone
// (PR_TEXT_HYPHEN_LANGUAGES).
//
// A hyphenator may be used from any number of threads at once.

#pragma once

#include "pr/base.h"
#include "pr/locale.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// One language's rules, which live as long as the program.
typedef struct PrTextHyphenator PrTextHyphenator;

// Returns the fewest code points that the patterns are made to leave before a break, and after it.
uint32_t prTextHyphenatorBefore(const PrTextHyphenator* hyphenator);
uint32_t prTextHyphenatorAfter(const PrTextHyphenator* hyphenator);

// Returns true if a word that starts with a capital letter hyphenates. A language that capitalizes only proper nouns
// leaves them whole, as typesetting usually does, and one that capitalizes common nouns, as German does, hyphenates
// them.
bool prTextHyphenatorCapitalized(const PrTextHyphenator* hyphenator);

// Finds where the `count` code points of `word` may break, by its exception if it has one, and by the patterns
// otherwise, and writes each break to `out` in order, as the code points of the word before it: at least one and fewer
// than all. Returns their number, which is less than `count`, and so is at most `count - 1` (and zero for an empty
// word). The patterns read the word in lowercase. A code point that lowercases to more than one, or that the patterns
// do not know, is a place that no pattern matches across, and an ASCII digit ends a word part as a word's ends do. A
// break leaves at least `before` code points before it and `after` after it, or the hyphenator's own minimums for zero.
uint32_t prTextHyphenatorFind(const PrTextHyphenator* hyphenator, const uint32_t* word, uint32_t count,
    uint32_t before, uint32_t after, uint32_t* out);

// Returns the built-in rules for text in `locale`: those of its language that match its script and region, then its
// region alone, then its script alone, then neither, as `en` and `en-GB` for English, `sr-Latn` and `sr-Cyrl` for
// Serbian, and `de` for German. Returns null for zero, and for a language that the build has no rules for. Rules that
// only a variant of a language names, such as German's traditional spelling (`de-1901`), are found by their tag alone.
const PrTextHyphenator* PR_NULLABLE prTextHyphenatorFromLocale(PrLocale locale);

// Returns the built-in rules of the hyph-utf8 tag `tag`, such as `de-1901`, matched ASCII case-insensitively, or null
// if the build leaves them out.
const PrTextHyphenator* PR_NULLABLE prTextHyphenatorFromTag(PrStringView tag);

// Returns the number of built-in rules that the build keeps, and the hyph-utf8 tag of each, in lowercase and in order,
// or the empty view past the last.
uint32_t prTextHyphenBuiltInCount(void);
PrStringView prTextHyphenBuiltInTag(uint32_t index);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
