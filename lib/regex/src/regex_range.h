// The sets of code points, or of UTF-16 code units, that the classes of both engines hold, as ranges.

#pragma once

#include "pr/raw_array.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A range of code points or code units, both ends included.
struct RegexRange {
    uint32_t low;
    uint32_t high;
};

// Puts ranges in order and joins those that overlap or touch, and returns how many remain.
uint32_t regexRangesMerge(RegexRange* PR_NULLABLE ranges, uint32_t count);
void regexRangesMerge(RawArray<RegexRange>* ranges);

// Whether ranges in order hold a code point.
bool regexRangesHold(const RegexRange* PR_NULLABLE ranges, uint32_t count, uint32_t c);
bool regexRangesHold(const RawArray<RegexRange>& ranges, uint32_t c);

// Writes what two sets of ranges in order both hold, in order.
void regexRangesIntersect(const RawArray<RegexRange>& a, const RawArray<RegexRange>& b, RawArray<RegexRange>* out);

// Writes what ranges in order `a` hold and `b` do not, in order.
void regexRangesSubtract(const RawArray<RegexRange>& a, const RawArray<RegexRange>& b, RawArray<RegexRange>* out);

// Replaces ranges in order with the code points that they do not hold, in order.
void regexRangesComplement(RawArray<RegexRange>* ranges);

// Adds to ranges in order each code point that equals one they hold without regard to case, as simple case folding
// compares them, and leaves them in order.
void regexRangesAddCaseOrbits(RawArray<RegexRange>* ranges);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
