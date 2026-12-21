// Wrapping styles: the breaks that text-wrap-style balance and pretty choose for the lines of a paragraph
// (css-text-4/#text-wrap-style).
//
// css-text-4 - https://drafts.csswg.org/css-text-4/
//
// A paragraph is the lines of an inline formatting context from its start or a forced break to the next forced break or
// its end. The host breaks its lines greedily, each at the last soft wrap opportunity that fits, and records where each
// ends and the inline size it had to fill. Balance and pretty then choose other opportunities for the same number of
// lines, each line no longer than its size, which keeps the height of its block.
//
// - Balance evens out the space that the lines leave (css-text-4/#valdef-text-wrap-style-balance). It narrows every
//   line by the same amount, the most that keeps the number of lines, and breaks them greedily in what remains. css-
//   text-4 leaves the method to the user agent. Narrowing keeps the shape that floats and an indent give the lines, so
//   lines beside a float stay as much narrower than the others, and the earlier lines are the fuller. Balance applies
//   to a paragraph of at most ten lines: css-text-4 lets a user agent treat balance as auto past ten. That covers the
//   headings and captions that balance is for, and bounds its cost.
// - Pretty chooses the breaks of least cost, the sum of the costs of its lines; of choices that cost the same, the one
//   whose earlier lines are fuller. It applies if the greedy last line is short, narrower than a third of its size. It
//   rebreaks the last four lines. Each line before the last costs the square of the space it leaves, and each short
//   line costs more than any such space. It fixes the short last line it is known for unless that leaves another line
//   as short, for the cost of four lines, and leaves every other paragraph as auto breaks it, so that body text can
//   afford it.
//
// Lines end only at soft wrap opportunities, hyphenation opportunities among them (css-text-3/#hyphenation). A line
// that ends at one ends with its hyphen, and the hyphen counts in its width. Such a line is held to the limits that the
// host's greedy lines are (css-text-4/#hyphenation): it may not where its host says, it is one of at most the most
// lines in a row that end in a hyphen, and it ends there only if the last other opportunity that fits leaves more than
// its hyphenation zone unfilled. A paragraph whose greedy lines end elsewhere, at an emergency break, or overflow their
// sizes, keeps its greedy breaks.

#pragma once

#include "pr/layout_style.h"
#include "pr/raw_array.h"
#include "pr/text_shaping.h"
#include "pr/unicode_line_break.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The text of a paragraph measured along one unbroken line in one shaping.
struct LayoutWrapMeasure {
    const float* positions;           // by byte: the width of what precedes it (prTextShapingPositions)
    const float* advances;            // by byte: the advance of its glyphs
    const PrTextShapingInfo* shaping; // its hyphenation opportunities, and the hyphens that end lines there
};

// A paragraph, and the lines that a greedy break made of it. Its advances do not depend on where its lines start, as a
// preserved tab's would.
struct LayoutWrapParagraph {
    PrLayoutTextWrapStyle style;
    const PrUnicodeLineBreak* breaks;   // by byte and one past the last (PrTextShapingInfo::breaks)
    const PrTextSpaceFlags* spaces;     // by byte

    // The measure of its first line, which may be set in the records of the first formatted line, and of the others.
    LayoutWrapMeasure first;
    LayoutWrapMeasure rest;

    uint32_t start;                 // where its first line starts
    const uint32_t* ends;           // by line: where the greedy break ends it; the last is the paragraph's end
    const float* sizes;             // by line: the inline size that it has to fill, after its indent, in px
    uint32_t lines;

    // How lines may end in a hyphen: by line, whether it may not, and the zone that it leaves unfilled without the
    // hyphen at or below which it may not, in px, or null for none; at most `hyphenLimit` lines in a row, or any number
    // for 255, after `hyphenated` lines in a row that end in one before the paragraph.
    const bool* noHyphen;
    const float* PR_NULLABLE hyphenZones;
    uint8_t hyphenLimit;
    uint8_t hyphenated;
};

// Scratch memory for choosing breaks.
struct LayoutWrapScratch {
    RawArray<uint32_t> candidates;  // the opportunities the chosen lines may end at, in order, the paragraph's end last
    RawArray<float> starts;         // by candidate: where a line that starts there starts, in `rest`
    RawArray<float> ends;           // by candidate: where a line that ends there ends, in `rest`
    RawArray<float> firstEnds;      // by candidate: where the first line that is rebroken ends there, in its measure
    RawArray<bool> hyphens;         // by candidate: whether it is a hyphenation opportunity

    // By line rebroken, then candidate, then lines in a row that end in a hyphen up to it, if those are limited: the
    // least cost of the lines to one ending there, and where that line starts, as candidate * runs + run.
    RawArray<float> scores;
    RawArray<uint32_t> from;
    RawArray<uint32_t> chosen;      // by line rebroken: the candidate where the chosen break ends it
};

// Frees the memory that the scratch holds.
void layoutWrapScratchReset(LayoutWrapScratch& scratch);

// Returns the most greedy lines of a paragraph that `style` rebreaks: none for auto. A host need not break a paragraph
// past them to plan it.
uint32_t layoutWrapLineLimit(PrLayoutTextWrapStyle style);

// Chooses the breaks of the lines of `paragraph` for its style. Sets `plan` to the start of the first line rebroken,
// then the end of each line from there. Leaves `plan` empty if the greedy breaks stand.
void layoutWrapPlan(LayoutWrapScratch& scratch, const LayoutWrapParagraph& paragraph, RawArray<uint32_t>& plan);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
