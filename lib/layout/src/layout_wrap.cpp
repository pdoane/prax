// Wrapping styles: the breaks that text-wrap-style balance and pretty choose (css-text-4/#text-wrap-style).

#include "layout/src/layout_wrap.h"

#include "pr/float.h"
#include "pr/search.h"

namespace pr_impl {

namespace {

// The most greedy lines of a paragraph that balance rebreaks (css-text-4/#valdef-text-wrap-style-balance).
constexpr uint32_t kBalanceLines = 10;

// Costs that differ by less than this, in square px, are taken as equal, so that the rounding of the widths does not
// choose between them.
constexpr float kTie = 1;

// The most lines at the end of a paragraph that pretty rebreaks.
constexpr uint32_t kPrettyLines = 4;

// A line is short if it is narrower than its size divided by this.
constexpr float kShortLine = 3;

// Marks a line that no choice reaches.
constexpr float kUnreached = kPrF32Infinity;

// Returns how far the white space that hangs at the end of a line ending at `end` reaches back, measured in `m`. The
// line starts at `start`.
float hangingBefore(const LayoutWrapParagraph& p, const LayoutWrapMeasure& m, uint32_t start, uint32_t end) {
    float hanging = 0;
    constexpr PrTextSpaceFlags kHangs = PrTextSpaceFlag_Collapsible | PrTextSpaceFlag_Hangs;
    for (uint32_t b = end; b > start && (p.spaces[b - 1] & kHangs) != 0; --b)
        hanging += m.advances[b - 1];
    return hanging;
}

// Returns the advance of the hyphen that ends a line that ends at `end`, measured in `m`, or zero if `end` is not a
// hyphenation opportunity.
float hyphenAfter(const LayoutWrapMeasure& m, uint32_t end) {
    const PrTextShapedHyphen* hyphen = prTextShapingHyphenAt(m.shaping, end);
    return hyphen != nullptr ? hyphen->advance : 0;
}

// Returns where a line that ends at `end` and starts at or after `start` ends, measured in `m`: past its text and the
// hyphen that ends it, if any, and before the white space that hangs at its end.
float endOf(const LayoutWrapParagraph& p, const LayoutWrapMeasure& m, uint32_t start, uint32_t end) {
    return m.positions[end] - hangingBefore(p, m, start, end) + hyphenAfter(m, end);
}

// Returns the width of the line from `start` to `end`, measured in `m`, without the white space that hangs at its end.
float widthOf(const LayoutWrapParagraph& p, const LayoutWrapMeasure& m, uint32_t start, uint32_t end) {
    return endOf(p, m, start, end) - m.positions[start];
}

// Returns the first greedy line that `p`'s style rebreaks, or `p.lines` for none. Balance rebreaks every line, and
// pretty the last lines if the last is short.
uint32_t firstRebroken(const LayoutWrapParagraph& p) {
    if (p.lines < 2)
        return p.lines;
    if (p.style == PrLayoutTextWrapStyle_Balance)
        return p.lines <= kBalanceLines ? 0 : p.lines;
    uint32_t last = p.lines - 1;
    if (widthOf(p, p.rest, p.ends[last - 1], p.ends[last]) >= p.sizes[last] / kShortLine)
        return p.lines;
    return p.lines > kPrettyLines ? p.lines - kPrettyLines : 0;
}

// Returns the lines in a row that end in a hyphen, at most 255, after one that ends in a hyphen follows `run`.
uint32_t nextRun(uint32_t run) {
    return run < 255 ? run + 1 : 255;
}

// The candidates of the lines rebroken from line `first`, measured: where a line that starts at each starts and where
// one that ends at each ends, in the measure of the first line rebroken and of the others.
struct Candidates {
    const LayoutWrapParagraph& p;
    LayoutWrapScratch& s;
    uint32_t first;
    float firstStart;
    uint32_t runBefore;             // the lines in a row that end in a hyphen before the first line rebroken

    // Returns true if candidate `j` is a hyphenation opportunity.
    bool hyphen(uint32_t j) const {
        return s.hyphens.data[j];
    }

    // Returns true if the line rebroken `k`th may end in a hyphen after `run` lines in a row that do.
    bool mayHyphenate(uint32_t k, uint32_t run) const {
        return !p.noHyphen[first + k] && (p.hyphenLimit == 255 || run < p.hyphenLimit);
    }

    // Returns true if the hyphenation zone of the line rebroken `k`th keeps it from ending in a hyphen, as it leaves
    // `room` px of its size unfilled at the last other candidate at which it fits.
    bool zoned(uint32_t k, float room) const {
        return p.hyphenZones != nullptr && room <= p.hyphenZones[first + k];
    }

    // Returns true if the hyphenation zone of the line rebroken `k`th, starting at candidate `i` in `size` px, keeps it
    // from ending in a hyphen: if it fits at a candidate that is not a hyphenation opportunity, and the last such
    // leaves no more than the zone unfilled.
    bool zonedFrom(uint32_t k, uint32_t i, float size) const {
        bool fits = false;
        float room = 0;
        for (uint32_t j = i + 1; j < s.candidates.count; ++j) {
            if (hyphen(j))
                continue;
            float w = width(k, i, j);
            if (w > size + kPrTextLineFitTolerance)
                break;
            fits = true;
            room = size - w;
        }
        return fits && zoned(k, room);
    }

    // Returns the width of the line rebroken `k`th that starts at candidate `i` and ends at candidate `j`.
    float width(uint32_t k, uint32_t i, uint32_t j) const {
        if (k == 0)
            return s.firstEnds.data[j] - firstStart;
        return s.ends.data[j] - s.starts.data[i];
    }

    // Returns the size of the line rebroken `k`th.
    float size(uint32_t k) const {
        return p.sizes[first + k];
    }
};

// Breaks the lines greedily, each `narrowed` px narrower than its size: each ends at the last candidate at which it
// fits and may end, as a greedy line ends at a hyphenation opportunity (prTextShapingBreakLine). Sets `chosen` to the
// breaks, and returns the number of lines, or more than `lines` if they take more or a line fits no candidate.
uint32_t greedy(const Candidates& c, uint32_t lines, float narrowed) {
    LayoutWrapScratch& s = c.s;
    uint32_t last = s.candidates.count - 1;
    s.chosen.resize(lines);
    uint32_t run = c.runBefore;
    uint32_t k = 0;
    for (uint32_t i = 0; i != last; ++k) {
        if (k == lines)
            return lines + 1;
        float size = c.size(k) - narrowed;
        float limit = size + kPrTextLineFitTolerance;
        bool hyphens = c.mayHyphenate(k, run);
        // The last candidate that fits, and the last that fits and is not a hyphenation opportunity. A hyphen may keep
        // an opportunity from fitting where a later one without a hyphen does.
        uint32_t fits = i;
        uint32_t plain = i;
        for (uint32_t j = i + 1; j <= last; ++j) {
            float width = c.width(k, i, j);
            if (c.hyphen(j)) {
                if (hyphens && width <= limit)
                    fits = j;
                continue;
            }
            if (width > limit)
                break;
            fits = plain = j;
        }
        if (fits != plain && plain != i && c.zoned(k, size - c.width(k, i, plain)))
            fits = plain;
        if (fits == i)
            return lines + 1;
        s.chosen.data[k] = fits;
        run = c.hyphen(fits) ? nextRun(run) : 0;
        i = fits;
    }
    return k;
}

// Balances the lines: breaks them greedily in the least inline size that keeps their number, each line narrowed by as
// much (css-text-4/#valdef-text-wrap-style-balance), and sets `chosen` to the breaks. A uniform narrowing keeps the
// shape that floats and an indent give the lines. Returns false if the lines do not fit unnarrowed.
bool balance(const Candidates& c, uint32_t lines) {
    // The narrowing is a whole number of layout units, no more than the narrowest line. The lines keep their number up
    // to the most that does, and the least that does not is found by halves.
    float narrowest = c.size(0);
    for (uint32_t k = 1; k < lines; ++k)
        narrowest = prF32Min(narrowest, c.size(k));
    auto narrowed = [](uint32_t units) { return float(units) / float(kPrLayoutUnitsPerPx); };
    uint32_t most = uint32_t(prF32Max(0, narrowest) * float(kPrLayoutUnitsPerPx));
    uint32_t fails = partitionPoint(0, most + 1, [&](uint32_t units) {
        return greedy(c, lines, narrowed(units)) == lines;
    });
    return fails != 0 && greedy(c, lines, narrowed(fails - 1)) == lines;
}

// Chooses the breaks of the lines for pretty, for the least cost, and sets `chosen` to them. A choice costs the sum of
// the costs of its lines: each line before the last the square of the space it leaves, and each short line, the last
// too, the square of its size more, more than the space of any line can cost, so that a choice that leaves a line as
// short as the last one was is no better. A line ends at a hyphenation opportunity only as a greedy line may. Returns
// false if no choice fits.
bool choose(const Candidates& c, uint32_t lines) {
    LayoutWrapScratch& s = c.s;
    uint32_t count = s.candidates.count;
    uint32_t last = count - 1;
    // Under a limit on the lines in a row that end in a hyphen, the choices up to each candidate are kept apart by how
    // many such lines end them, up to the limit, as one with more may not end the next line in a hyphen.
    const LayoutWrapParagraph& p = c.p;
    bool limited = p.hyphenLimit != 255;
    uint32_t runBefore = limited ? (c.runBefore < p.hyphenLimit ? c.runBefore : p.hyphenLimit) : 0;
    uint32_t runs = limited ? (p.hyphenLimit < runBefore + lines ? p.hyphenLimit : runBefore + lines) + 1 : 1;
    auto index = [&](uint32_t k, uint32_t j, uint32_t run) { return (k * count + j) * runs + run; };
    // Returns the run after the line rebroken `k`th, from candidate `i` to candidate `j`, follows `run`, or UINT32_MAX
    // if it may not end at `j`.
    auto runAfter = [&](uint32_t k, uint32_t i, uint32_t j, uint32_t run) -> uint32_t {
        if (!c.hyphen(j))
            return 0;
        if (!c.mayHyphenate(k, run))
            return UINT32_MAX;
        if (p.hyphenZones != nullptr && c.zonedFrom(k, i, c.size(k)))
            return UINT32_MAX;
        return limited ? run + 1 : 0;
    };
    auto lineCost = [&](uint32_t k, float width) {
        float size = c.size(k);
        float room = prF32Max(0, size - width);
        float cost = width < size / kShortLine ? size * size : 0;
        return k + 1 == lines ? cost : cost + room * room;
    };

    // The least cost of the lines up to each one ending at each candidate, line by line. Each line ends at a later
    // candidate than the line before, and only the last line ends at the paragraph's end. Of two starts whose costs
    // differ by less than kTie, the later one is taken, which gives the earlier line more of the text.
    uint32_t cells = lines * count * runs;
    s.scores.resize(cells);
    s.from.resize(cells);
    for (uint32_t i = 0; i < cells; ++i)
        s.scores.data[i] = kUnreached;
    float* scores = s.scores.data;
    uint32_t* from = s.from.data;
    for (uint32_t k = 0; k < lines; ++k) {
        float limit = c.size(k) + kPrTextLineFitTolerance;
        bool lastLine = k + 1 == lines;
        uint32_t jFrom = lastLine ? last : k + 1;
        uint32_t jTo = lastLine ? last : last - 1;
        for (uint32_t j = jFrom; j <= jTo; ++j) {
            if (k == 0) {
                // A hyphen may keep an opportunity from fitting where a later one without a hyphen does.
                float width = c.width(0, 0, j);
                if (width > limit) {
                    if (c.hyphen(j))
                        continue;
                    break;
                }
                uint32_t run = runAfter(0, 0, j, runBefore);
                if (run == UINT32_MAX)
                    continue;
                scores[index(0, j, run)] = lineCost(0, width);
                from[index(0, j, run)] = runBefore;
                continue;
            }
            for (uint32_t i = j; i-- > k;) {
                float width = c.width(k, i, j);
                if (width > limit)
                    break;
                for (uint32_t before = 0; before < runs; ++before) {
                    float above = scores[index(k - 1, i, before)];
                    if (above == kUnreached)
                        continue;
                    uint32_t run = runAfter(k, i, j, before);
                    if (run == UINT32_MAX)
                        continue;
                    float score = above + lineCost(k, width);
                    uint32_t cell = index(k, j, run);
                    if (score < scores[cell] - kTie) {
                        scores[cell] = score;
                        from[cell] = i * runs + before;
                    }
                }
            }
        }
    }
    uint32_t end = 0;
    for (uint32_t run = 1; run < runs; ++run) {
        if (scores[index(lines - 1, last, run)] < scores[index(lines - 1, last, end)])
            end = run;
    }
    if (scores[index(lines - 1, last, end)] == kUnreached)
        return false;
    s.chosen.resize(lines);
    for (uint32_t k = lines, j = last, run = end; k-- > 0;) {
        s.chosen.data[k] = j;
        uint32_t cell = from[index(k, j, run)];
        j = cell / runs;
        run = cell % runs;
    }
    return true;
}

} // namespace

void layoutWrapScratchReset(LayoutWrapScratch& scratch) {
    scratch.candidates.reset();
    scratch.starts.reset();
    scratch.ends.reset();
    scratch.firstEnds.reset();
    scratch.hyphens.reset();
    scratch.scores.reset();
    scratch.from.reset();
    scratch.chosen.reset();
}

uint32_t layoutWrapLineLimit(PrLayoutTextWrapStyle style) {
    switch (style) {
        case PrLayoutTextWrapStyle_Balance: return kBalanceLines;
        case PrLayoutTextWrapStyle_Pretty: return UINT32_MAX;
        default: return 0;
    }
}

void layoutWrapPlan(LayoutWrapScratch& scratch, const LayoutWrapParagraph& paragraph, RawArray<uint32_t>& plan) {
    const LayoutWrapParagraph& p = paragraph;
    plan.clear();
    uint32_t first = firstRebroken(p);
    if (first == p.lines)
        return;
    // The greedy lines must each end at a soft wrap opportunity and fit, so that some choice reaches the end.
    for (uint32_t k = 0; k < p.lines; ++k) {
        uint32_t start = k == 0 ? p.start : p.ends[k - 1];
        uint32_t end = p.ends[k];
        if (end <= start || (k + 1 < p.lines && p.breaks[end] == PrUnicodeLineBreak_Prohibited))
            return;
        if (widthOf(p, k == 0 ? p.first : p.rest, start, end) > p.sizes[k] + kPrTextLineFitTolerance)
            return;
    }

    // The candidates: the start of the first line rebroken, each opportunity after it, and the paragraph's end.
    uint32_t start = first == 0 ? p.start : p.ends[first - 1];
    uint32_t end = p.ends[p.lines - 1];
    const LayoutWrapMeasure& firstMeasure = first == 0 ? p.first : p.rest;
    RawArray<uint32_t>& candidates = scratch.candidates;
    candidates.clear();
    candidates.push(start);
    for (uint32_t b = start + 1; b < end; ++b) {
        if (p.breaks[b] != PrUnicodeLineBreak_Prohibited)
            candidates.push(b);
    }
    candidates.push(end);
    uint32_t count = candidates.count;
    scratch.starts.resize(count);
    scratch.ends.resize(count);
    scratch.firstEnds.resize(count);
    scratch.hyphens.resize(count);
    for (uint32_t j = 0; j < count; ++j) {
        uint32_t at = candidates.data[j];
        scratch.starts.data[j] = p.rest.positions[at];
        scratch.ends.data[j] = endOf(p, p.rest, start, at);
        scratch.firstEnds.data[j] = endOf(p, firstMeasure, start, at);
        scratch.hyphens.data[j] = j + 1 < count && prTextShapingHyphenAt(p.rest.shaping, at) != nullptr;
    }
    // The lines in a row that end in a hyphen up to the first line rebroken, as the greedy lines before it end.
    uint32_t run = p.hyphenated;
    for (uint32_t k = 0; k < first; ++k)
        run = prTextShapingHyphenAt((k == 0 ? p.first : p.rest).shaping, p.ends[k]) != nullptr ? nextRun(run) : 0;
    Candidates c{p, scratch, first, firstMeasure.positions[start], run};
    uint32_t lines = p.lines - first;
    bool chosen = p.style == PrLayoutTextWrapStyle_Balance ? balance(c, lines) : choose(c, lines);
    if (!chosen)
        return;

    // The plan holds the chosen ends if any differs from the greedy end.
    const RawArray<uint32_t>& ends = scratch.chosen;
    bool moved = false;
    for (uint32_t k = 0; k < lines; ++k)
        moved = moved || candidates.data[ends.data[k]] != p.ends[first + k];
    if (!moved)
        return;
    plan.resize(lines + 1);
    plan.data[0] = start;
    for (uint32_t k = 0; k < lines; ++k)
        plan.data[k + 1] = candidates.data[ends.data[k]];
}

} // namespace pr_impl
