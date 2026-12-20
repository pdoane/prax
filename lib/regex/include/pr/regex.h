// Regular expressions, in one of two grammars.
//
// RE2's syntax is matched by running every thread of the pattern at once over the text. A match costs at most the
// product of the sizes of the pattern and the text, so no pattern can make a match slow. The syntax is RE2's whole:
// classes, Perl's, ASCII's and Unicode's (re2/#character-class-elements), repetitions (re2/#repetitions), named groups
// and flags (re2/#grouping, re2/#flags), empty strings (re2/#empty-strings) and escapes (re2/#escape-sequences), but
// `\C`, which takes a byte of UTF-8 alone. Without regard to case, code points compare by simple case folding.
//
// ECMAScript's syntax (https://tc39.es/ecma262/#sec-regexp-regular-expression-objects), with Annex B's grammar outside
// Unicode mode, is matched by backtracking, as the language defines its semantics: backreferences, lookahead and
// lookbehind, named groups, which alternatives may repeat, groups that modify the i, m and s flags, property escapes,
// and quantifiers that reset their groups on each repetition and stop at one that matches nothing. A pattern can make
// such a match take time exponential in the text, which a search's interrupt function can stop.
//
// The text is UTF-8, where a match steps by code points and offsets count bytes, or UTF-16, where offsets count code
// units and a match steps by code units, or by code points in an ECMAScript pattern's Unicode mode. A lone surrogate is
// a code point like any other.
//
// A regex is immutable once made, so threads may match with it at once.
//
// re2 - https://github.com/google/re2/wiki/Syntax

#pragma once

#include "pr/base.h"
#include "pr/raw_string.h"
#include "pr/status.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A compiled regular expression.
typedef struct PrRegex PrRegex;

// The grammar of a pattern.
enum {
    PrRegexSyntax_Re2,
    PrRegexSyntax_EcmaScript,
};
typedef uint8_t PrRegexSyntax;

// The flags of a pattern, by the letters of a RegExp's flags, which RE2's pattern sets as `(?ims)` too. The first three
// apply to both syntaxes, and each other to one.
enum {
    PrRegexFlag_IgnoreCase = 1 << 0,    // i: characters compare without regard to case, by their canonical case in
                                        // ECMAScript's syntax and by simple case folding in RE2's
    PrRegexFlag_Multiline = 1 << 1,     // m: ^ and $ also match beside a line terminator, which RE2's syntax takes to
                                        // be a line feed alone
    PrRegexFlag_DotAll = 1 << 2,        // s: . also matches a line terminator
    PrRegexFlag_Unicode = 1 << 3,       // ECMAScript's u: the pattern and the text are code points, and the grammar is
                                        // strict; without it, the text is UTF-16 code units
    PrRegexFlag_UnicodeSets = 1 << 4,   // ECMAScript's v: Unicode mode, whose classes are sets of strings: they nest,
                                        // intersect and subtract, and fold as sets without regard to case
};
typedef uint8_t PrRegexFlags;

// How a pattern is read. Zeroed options are RE2's syntax without flags.
typedef struct PrRegexOptions {
    PrRegexSyntax syntax;
    PrRegexFlags flags;
} PrRegexOptions;

// The bytes of the text that a group matched. Group 0 is the whole match, and group n is the nth group that records
// what it matches, counted by its `(`.
typedef struct PrRegexGroup {
    uint32_t start;
    uint32_t end;
} PrRegexGroup;

// The start and the end of a group that took no part in a match.
PR_CONSTANT uint32_t kPrRegexGroupNone = 0xffffffffu;

// Compiles `pattern`, which is WTF-8, as `options` say, or as RE2's if `options` is null, into a regex with one
// reference for the caller. Returns NotAllowed if a flag does not apply to the syntax, Syntax if the pattern does not
// parse, and Limit if its groups, or an RE2 pattern's groups and repetitions, nest more than 256 deep, an RE2
// repetition counts past 1000, or those nested in each other multiply to more, or its program would pass a million
// steps. On failure, sets `*out` to null.
PrStatus prRegexCreate(PrStringView pattern, const PrRegexOptions* PR_NULLABLE options, PrRegex* PR_NULLABLE* PR_NONNULL out);

// Adds or releases a reference to a regex, which nothing changes once it is compiled, so that what compiles a pattern
// once may share it, from any thread. The last release frees it.
void prRegexRetain(PrRegex* regex);
void prRegexRelease(PrRegex* PR_NULLABLE regex);

// The number of groups, with group 0.
uint32_t prRegexGroupCount(const PrRegex* regex);

// The name of group `index`, as the pattern's (?<name>...), or RE2's (?P<name>...), gives it in WTF-8, or the null view
// if it has none.
PrStringView prRegexGroupName(const PrRegex* regex, uint32_t index);

// Returns true if the regex matches part of `text`, which is WTF-8 and less than 4 GiB. Of the matches, the first to
// start wins, and of those, the one that the pattern prefers: alternatives in order, and quantifiers as many or as few
// as they ask. Writes the groups of the match to `out`, up to `capacity`, if it matched. An ECMAScript pattern without
// the u flag reads `text`, which must then be well formed, by UTF-16 code units: a code point above U+FFFF is two, and
// the offset two bytes into its four lies between them, where a group can start or end.
bool prRegexSearch(const PrRegex* regex, PrStringView text, PrRegexGroup* PR_NULLABLE out, uint32_t capacity);

// Returns true if the regex matches the whole of `text`, and writes its groups as prRegexSearch does.
bool prRegexMatch(const PrRegex* regex, PrStringView text, PrRegexGroup* PR_NULLABLE out, uint32_t capacity);

// The most bytes that a search's places to go back to may take by default, past which it ends Exhausted rather than
// take what the process has: a repetition keeps one for each of its iterations, as many as the text's elements.
PR_CONSTANT size_t kPrRegexMaxBacktrackBytes = (size_t)64 << 20;

// How prRegexSearchFrom runs: the offset where it starts, whether a match must start there, as a sticky RegExp's does,
// what it asks at intervals whether to stop, which may be null, and the most bytes that its places to go back to may
// take, or 0 for kPrRegexMaxBacktrackBytes.
typedef struct PrRegexSearchOptions {
    uint32_t start;
    bool anchored;
    bool (*PR_NULLABLE interruptFn)(void* PR_NULLABLE context);
    void* PR_NULLABLE context;
    size_t maxBacktrackBytes;
} PrRegexSearchOptions;

// What a search found.
enum {
    PrRegexOutcome_NoMatch,
    PrRegexOutcome_Match,
    PrRegexOutcome_Interrupted,         // the interrupt function stopped the search
    PrRegexOutcome_Exhausted,           // the places that the search could go back to took more memory than it may
};
typedef uint8_t PrRegexOutcome;

// Searches `text` from `options`' start, as ECMAScript's RegExpBuiltinExec (ecma262/#sec-regexpbuiltinexec) does, and
// writes the groups of a match to `out`, up to `capacity`, as prRegexSearch does. A start at the end finds a match only
// if the regex matches empty text there. The text before the start is what `^`, `\b` and a lookbehind read there.
PrRegexOutcome prRegexSearchFrom(const PrRegex* regex, PrStringView text, const PrRegexSearchOptions* options,
    PrRegexGroup* PR_NULLABLE out, uint32_t capacity);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
