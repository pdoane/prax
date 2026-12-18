// The units of a text's bytes that a caret moves by and a selection takes: code points, grapheme clusters, words and
// paragraphs. Every reader and editor of a text shares these, so that a word means one thing everywhere.

#pragma once

#include "pr/base.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// `at` is clamped to the text. A paragraph ends at a line feed, which is its last byte. Words are the word segments of
// UAX #29 that hold a letter or a number, with a run of Han or of Hiragana taken as one.

// Returns `at` moved back to the start of the code point that it is in.
uint32_t prTextCodePointStart(PrStringView text, uint32_t at);

// Returns the start of the paragraph that holds `at`, after the line feed before it, or its end, at the line feed after
// it.
uint32_t prTextParagraphStart(PrStringView text, uint32_t at);
uint32_t prTextParagraphEnd(PrStringView text, uint32_t at);

// Returns the boundary of the grapheme cluster after or before `at`, or the end of the text.
uint32_t prTextClusterAfter(PrStringView text, uint32_t at);
uint32_t prTextClusterBefore(PrStringView text, uint32_t at);

// Returns where a word motion from `at` ends: past what is not a word, and then past the word.
uint32_t prTextWordAfter(PrStringView text, uint32_t at);
uint32_t prTextWordBefore(PrStringView text, uint32_t at);

// The unit that a run of presses selects, and that a drag after it keeps whole.
enum {
    PrTextUnit_Character,
    PrTextUnit_Word,                // a word segment, within its paragraph
    PrTextUnit_Line,                // a line as it shows; text that is not shown has its paragraphs for lines
    PrTextUnit_Paragraph,
    PrTextUnit_All,
};
typedef uint8_t PrTextUnit;

// Writes the bytes of `unit` around `at`. At the end of a paragraph, a word is the segment before it.
void prTextUnitAround(PrStringView text, uint32_t at, PrTextUnit unit, uint32_t* low, uint32_t* high);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
