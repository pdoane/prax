// Grapheme clusters.
//
// The rules and their numbering are those of UAX #29. They are applied between each code point and the next, using
// state left by earlier code points of the cluster.

#include "pr/unicode_grapheme.h"

#include "pr/unicode.h"
#include "pr/utf8.h"

namespace pr_impl {
namespace {

bool isControl(PrUnicodeGraphemeBreak b) {
    return b == PrUnicodeGraphemeBreak_Control || b == PrUnicodeGraphemeBreak_CR || b == PrUnicodeGraphemeBreak_LF;
}

// Returns true if the rules keep `next` in the cluster that `look` ends.
bool keeps(const PrUnicodeGraphemeState& look, PrUnicodeGraphemeBreak next, uint32_t nextCodePoint) {
    PrUnicodeGraphemeBreak before = look.before;
    if (before == PrUnicodeGraphemeBreak_CR && next == PrUnicodeGraphemeBreak_LF)
        return true;                                                // GB3
    if (isControl(before) || isControl(next))
        return false;                                               // GB4, GB5
    if (before == PrUnicodeGraphemeBreak_L &&
            (next == PrUnicodeGraphemeBreak_L || next == PrUnicodeGraphemeBreak_V || next == PrUnicodeGraphemeBreak_LV ||
                next == PrUnicodeGraphemeBreak_LVT))
        return true;                                                // GB6
    if ((before == PrUnicodeGraphemeBreak_LV || before == PrUnicodeGraphemeBreak_V) &&
            (next == PrUnicodeGraphemeBreak_V || next == PrUnicodeGraphemeBreak_T))
        return true;                                                // GB7
    if ((before == PrUnicodeGraphemeBreak_LVT || before == PrUnicodeGraphemeBreak_T) &&
            next == PrUnicodeGraphemeBreak_T)
        return true;                                                // GB8
    if (next == PrUnicodeGraphemeBreak_Extend || next == PrUnicodeGraphemeBreak_ZWJ)
        return true;                                                // GB9
    if (next == PrUnicodeGraphemeBreak_SpacingMark)
        return true;                                                // GB9a
    if (before == PrUnicodeGraphemeBreak_Prepend)
        return true;                                                // GB9b
    if (look.linked && prUnicodeIndicConjunctBreak(nextCodePoint) == PrUnicodeIndicConjunctBreak_Consonant)
        return true;                                                // GB9c
    if (look.pictographicZwj && (prUnicodeFlags(nextCodePoint) & PrUnicodeFlag_ExtendedPictographic))
        return true;                                                // GB11
    if (before == PrUnicodeGraphemeBreak_RegionalIndicator && next == PrUnicodeGraphemeBreak_RegionalIndicator)
        return look.regional % 2 == 1;                              // GB12, GB13
    return false;                                                   // GB999
}

// Adds `codePoint`, whose Grapheme_Cluster_Break is `b`, to the end of the cluster that `look` ends.
void advance(PrUnicodeGraphemeState& look, uint32_t codePoint, PrUnicodeGraphemeBreak b) {
    look.before = b;
    look.regional = b == PrUnicodeGraphemeBreak_RegionalIndicator ? look.regional + 1 : 0;
    bool pictographic = (prUnicodeFlags(codePoint) & PrUnicodeFlag_ExtendedPictographic) != 0;
    look.pictographicZwj = look.pictographic && b == PrUnicodeGraphemeBreak_ZWJ;
    look.pictographic = pictographic || (look.pictographic && b == PrUnicodeGraphemeBreak_Extend);
    PrUnicodeIndicConjunctBreak incb = prUnicodeIndicConjunctBreak(codePoint);
    look.linked =
        incb == PrUnicodeIndicConjunctBreak_Linker || (look.linked && incb == PrUnicodeIndicConjunctBreak_Extend);
}

// The first byte of the code points from U+0300 on, before which no code point extends a cluster but a line feed.
constexpr uint8_t kFirstExtending = 0xcc;

// The first code point that joins an Indic conjunct.
constexpr uint32_t kFirstConjoining = 0x900;

// Returns true if a cluster always ends before the code point at `at`, which follows `before`: neither is past U+02FF,
// where the characters that join others start, and they are not a carriage return and a line feed.
bool separates(uint32_t before, PrStringView text, size_t at) {
    return before < 0x300 && uint8_t(text.data[at]) < kFirstExtending && !(before == '\r' && text.data[at] == '\n');
}

bool isLetter(PrUnicodeWordBreak b) {
    return b == PrUnicodeWordBreak_ALetter || b == PrUnicodeWordBreak_HebrewLetter;
}

bool isMidLetter(PrUnicodeWordBreak b) {
    return b == PrUnicodeWordBreak_MidLetter || b == PrUnicodeWordBreak_MidNumLet ||
        b == PrUnicodeWordBreak_SingleQuote;
}

bool isMidNumber(PrUnicodeWordBreak b) {
    return b == PrUnicodeWordBreak_MidNum || b == PrUnicodeWordBreak_MidNumLet || b == PrUnicodeWordBreak_SingleQuote;
}

bool isIgnored(PrUnicodeWordBreak b) {
    return b == PrUnicodeWordBreak_Extend || b == PrUnicodeWordBreak_Format || b == PrUnicodeWordBreak_ZWJ;
}

bool isNewline(PrUnicodeWordBreak b) {
    return b == PrUnicodeWordBreak_CR || b == PrUnicodeWordBreak_LF || b == PrUnicodeWordBreak_Newline;
}

// Returns the class of the first code point at or after `at` that WB4 does not ignore, or Other at the end of the text.
PrUnicodeWordBreak wordClassAfter(PrStringView text, size_t at) {
    while (at < text.size) {
        uint32_t codePoint = 0;
        at += prWtf8Decode(text, at, &codePoint);
        PrUnicodeWordBreak b = prUnicodeWordBreak(codePoint);
        if (!isIgnored(b))
            return b;
    }
    return PrUnicodeWordBreak_Other;
}

// Returns true if the rules keep `next` in the same segment as `before`, which follows `earlier`. `after` is the class
// that follows `next`. WB4 has removed what it ignores from all of them.
bool wordKeeps(PrUnicodeWordBreak earlier, PrUnicodeWordBreak before, PrUnicodeWordBreak next, PrUnicodeWordBreak after,
        uint32_t regional) {
    typedef PrUnicodeWordBreak B;
    const B hebrew = PrUnicodeWordBreak_HebrewLetter;
    const B number = PrUnicodeWordBreak_Numeric;
    const B katakana = PrUnicodeWordBreak_Katakana;
    const B connector = PrUnicodeWordBreak_ExtendNumLet;
    if (isLetter(before) && isLetter(next))
        return true;                                                // WB5
    if (isLetter(before) && isMidLetter(next) && isLetter(after))
        return true;                                                // WB6
    if (isLetter(earlier) && isMidLetter(before) && isLetter(next))
        return true;                                                // WB7
    if (before == hebrew && next == PrUnicodeWordBreak_SingleQuote)
        return true;                                                // WB7a
    if (before == hebrew && next == PrUnicodeWordBreak_DoubleQuote && after == hebrew)
        return true;                                                // WB7b
    if (earlier == hebrew && before == PrUnicodeWordBreak_DoubleQuote && next == hebrew)
        return true;                                                // WB7c
    if ((before == number || isLetter(before)) && next == number)
        return true;                                                // WB8, WB9
    if (before == number && isLetter(next))
        return true;                                                // WB10
    if (earlier == number && isMidNumber(before) && next == number)
        return true;                                                // WB11
    if (before == number && isMidNumber(next) && after == number)
        return true;                                                // WB12
    if (before == katakana && next == katakana)
        return true;                                                // WB13
    if ((isLetter(before) || before == number || before == katakana || before == connector) && next == connector)
        return true;                                                // WB13a
    if (before == connector && (isLetter(next) || next == number || next == katakana))
        return true;                                                // WB13b
    if (before == PrUnicodeWordBreak_RegionalIndicator && next == before && regional % 2 == 1)
        return true;                                                // WB15, WB16
    return false;                                                   // WB999
}

bool isParagraphSeparator(PrUnicodeSentenceBreak b) {
    return b == PrUnicodeSentenceBreak_Sep || b == PrUnicodeSentenceBreak_CR || b == PrUnicodeSentenceBreak_LF;
}

bool isTerm(PrUnicodeSentenceBreak b) {
    return b == PrUnicodeSentenceBreak_ATerm || b == PrUnicodeSentenceBreak_STerm;
}

// Returns whether a lowercase letter follows from byte `at` of `text`, past the code points that are no letter, no
// paragraph separator and no terminal (SB8).
bool lowerFollows(PrStringView text, size_t at) {
    while (at < text.size) {
        uint32_t codePoint = 0;
        at += prUtf8Decode(text, at, &codePoint);
        PrUnicodeSentenceBreak b = prUnicodeSentenceBreak(codePoint);
        if (b == PrUnicodeSentenceBreak_Lower)
            return true;
        if (b == PrUnicodeSentenceBreak_OLetter || b == PrUnicodeSentenceBreak_Upper || isParagraphSeparator(b) || isTerm(b))
            return false;
    }
    return false;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrUnicodeGraphemeState prUnicodeGraphemeStateBegin(uint32_t codePoint) {
    PrUnicodeGraphemeState state{};
    advance(state, codePoint, prUnicodeGraphemeBreak(codePoint));
    return state;
}

bool prUnicodeGraphemeStatePush(PrUnicodeGraphemeState* state, uint32_t codePoint) {
    PrUnicodeGraphemeBreak b = prUnicodeGraphemeBreak(codePoint);
    if (keeps(*state, b, codePoint)) {
        advance(*state, codePoint, b);
        return true;
    }
    *state = PrUnicodeGraphemeState{};
    advance(*state, codePoint, b);
    return false;
}

size_t prUnicodeGraphemeNext(PrStringView text, size_t at) {
    if (at >= text.size)
        return text.size;
    uint32_t codePoint = 0;
    at += prWtf8Decode(text, at, &codePoint);
    if (at < text.size && separates(codePoint, text, at))
        return at;
    PrUnicodeGraphemeState state = prUnicodeGraphemeStateBegin(codePoint);
    while (at < text.size) {
        uint32_t next = 0;
        uint32_t length = prWtf8Decode(text, at, &next);
        if (!prUnicodeGraphemeStatePush(&state, next))
            break;
        at += length;
    }
    return at;
}

bool prUnicodeGraphemeStartsAt(PrStringView text, size_t at, PrUnicodeGraphemeCursor* cursor) {
    if (at >= text.size) {
        cursor->boundary = text.size;
        return true;
    }
    uint32_t before = cursor->codePoint;
    PrUnicodeGraphemeState look{.before = cursor->before};
    if (at != 0 && cursor->end != at) {
        size_t start = at - 1;
        while (start > 0 && (uint8_t(text.data[start]) & 0xc0) == 0x80)
            --start;
        prWtf8Decode(text, start, &before);
        look.before = prUnicodeGraphemeBreak(before);
    }
    uint32_t next = 0;
    cursor->end = at + prWtf8Decode(text, at, &next);
    PrUnicodeGraphemeBreak b = prUnicodeGraphemeBreak(next);
    cursor->codePoint = next;
    cursor->before = b;
    // Two letters of the scripts without conjuncts.
    bool isPlain = look.before == PrUnicodeGraphemeBreak_Other && b == PrUnicodeGraphemeBreak_Other;
    if (at == 0 || (isPlain && next < kFirstConjoining)) {
        cursor->boundary = at;
        return true;
    }
    if (!isPlain && keeps(look, b, next))
        return false;
    // The rules that look back past one code point: those of flags, of pictographs that a joiner joins, and of Indic
    // conjuncts, whose linkers may be of any class.
    bool looksBack = look.before == PrUnicodeGraphemeBreak_RegionalIndicator && b == look.before;
    bool extends = look.before == PrUnicodeGraphemeBreak_Extend || look.before == PrUnicodeGraphemeBreak_ZWJ;
    if (extends && b == PrUnicodeGraphemeBreak_Other)
        looksBack = (prUnicodeFlags(next) & PrUnicodeFlag_ExtendedPictographic) != 0;
    if (prUnicodeIndicConjunctBreak(next) == PrUnicodeIndicConjunctBreak_Consonant)
        looksBack = prUnicodeIndicConjunctBreak(before) != PrUnicodeIndicConjunctBreak_None;
    while (looksBack && cursor->boundary < at)
        cursor->boundary = prUnicodeGraphemeNext(text, cursor->boundary);
    if (looksBack && cursor->boundary != at)
        return false;
    cursor->boundary = at;
    return true;
}

size_t prUnicodeWordNext(PrStringView text, size_t at) {
    if (at >= text.size)
        return text.size;
    uint32_t codePoint = 0;
    at += prWtf8Decode(text, at, &codePoint);
    PrUnicodeWordBreak raw = prUnicodeWordBreak(codePoint);
    if (raw == PrUnicodeWordBreak_CR && at < text.size && text.data[at] == '\n')
        return at + 1;                                              // WB3
    if (isNewline(raw))
        return at;                                                  // WB3a
    PrUnicodeWordBreak before = raw;
    PrUnicodeWordBreak earlier = PrUnicodeWordBreak_Other;
    uint32_t regional = raw == PrUnicodeWordBreak_RegionalIndicator ? 1 : 0;
    while (at < text.size) {
        uint32_t next = 0;
        uint32_t length = prWtf8Decode(text, at, &next);
        PrUnicodeWordBreak b = prUnicodeWordBreak(next);
        if (isNewline(b))
            break;                                                  // WB3b
        bool joined = raw == PrUnicodeWordBreak_ZWJ && (prUnicodeFlags(next) & PrUnicodeFlag_ExtendedPictographic) != 0;
        bool spaces = raw == PrUnicodeWordBreak_WSegSpace && b == PrUnicodeWordBreak_WSegSpace;
        if (isIgnored(b)) {
            raw = b;                                                // WB4
            at += length;
            continue;
        }
        if (!joined && !spaces &&                                   // WB3c, WB3d
                !wordKeeps(earlier, before, b, wordClassAfter(text, at + length), regional))
            break;
        regional = b == PrUnicodeWordBreak_RegionalIndicator ? regional + 1 : 0;
        earlier = before;
        before = b;
        raw = b;
        at += length;
    }
    return at;
}

// ---------------------------------------------------------------------------------------------------------------------
// Sentences

size_t prUnicodeSentenceNext(PrStringView text, size_t at) {
    if (at >= text.size)
        return text.size;
    uint32_t codePoint = 0;
    at += prUtf8Decode(text, at, &codePoint);
    PrUnicodeSentenceBreak raw = prUnicodeSentenceBreak(codePoint);
    // The last class that is no Extend or Format, the class before the terminal that ends the text so far, the terminal
    // of the suffix SATerm Close* Sp*, if the text so far ends in one, and whether its spaces have begun.
    PrUnicodeSentenceBreak before = raw;
    PrUnicodeSentenceBreak beforeTerm = PrUnicodeSentenceBreak_Other;
    PrUnicodeSentenceBreak term = isTerm(raw) ? raw : PrUnicodeSentenceBreak_Other;
    bool spaces = false;
    while (at < text.size) {
        uint32_t next = 0;
        uint32_t length = prUtf8Decode(text, at, &next);
        PrUnicodeSentenceBreak b = prUnicodeSentenceBreak(next);
        if (raw == PrUnicodeSentenceBreak_CR && b == PrUnicodeSentenceBreak_LF) {
            raw = b;                                                // SB3
            at += length;
            continue;
        }
        if (isParagraphSeparator(raw))
            break;                                                  // SB4
        if (b == PrUnicodeSentenceBreak_Extend || b == PrUnicodeSentenceBreak_Format) {
            raw = b;                                                // SB5
            at += length;
            continue;
        }
        bool keep = true;
        if (before == PrUnicodeSentenceBreak_ATerm && b == PrUnicodeSentenceBreak_Numeric) {
            keep = true;                                            // SB6
        } else if (before == PrUnicodeSentenceBreak_ATerm && b == PrUnicodeSentenceBreak_Upper &&
                (beforeTerm == PrUnicodeSentenceBreak_Upper || beforeTerm == PrUnicodeSentenceBreak_Lower)) {
            keep = true;                                            // SB7
        } else if (term == PrUnicodeSentenceBreak_ATerm && lowerFollows(text, at)) {
            keep = true;                                            // SB8
        } else if (isTerm(term) && (b == PrUnicodeSentenceBreak_SContinue || isTerm(b))) {
            keep = true;                                            // SB8a
        } else if (isTerm(term) && !spaces && (b == PrUnicodeSentenceBreak_Close || b == PrUnicodeSentenceBreak_Sp ||
                isParagraphSeparator(b))) {
            keep = true;                                            // SB9
        } else if (isTerm(term) && (b == PrUnicodeSentenceBreak_Sp || isParagraphSeparator(b))) {
            keep = true;                                            // SB10
        } else if (isTerm(term)) {
            keep = false;                                           // SB11
        }
        if (!keep)
            break;
        if (isTerm(b)) {
            beforeTerm = before;
            term = b;
            spaces = false;
        } else if (isTerm(term) && b == PrUnicodeSentenceBreak_Close && !spaces) {
            // The suffix goes on with its closing punctuation.
        } else if (isTerm(term) && b == PrUnicodeSentenceBreak_Sp) {
            spaces = true;
        } else if (!(isTerm(term) && isParagraphSeparator(b))) {
            term = PrUnicodeSentenceBreak_Other;
        }
        before = b;
        raw = b;
        at += length;
    }
    return at;
}
